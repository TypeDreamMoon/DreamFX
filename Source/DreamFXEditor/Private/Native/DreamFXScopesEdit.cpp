#include "Native/DreamFXScopesInternal.h"

#include "Misc/Paths.h"
#include "Workspace/DreamFXOwnWriteLedger.h"
#include "Workspace/DreamFXSourceWatcher.h"

namespace UE::DreamFX::Editor::SourceScopes
{
	// Only the editor can issue a review or a restore point. No caller-supplied path is ever restored.
	struct FReview
	{
		FString Id, Action, File, Path, Revision;
		FString ProposedHash;
		FString Backup, BackupHash;
	};

	static TArray<FReview>& Reviews()
	{
		static TArray<FReview> Active;
		return Active;
	}

	static void Issue(FReview Review, const TSharedRef<FJsonObject>& Result)
	{
		Review.Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		Result->SetStringField(TEXT("reviewId"), Review.Id);
		Result->SetStringField(TEXT("nextAction"), Review.Action);
		if (Reviews().Num() >= 128) { Reviews().RemoveAt(0); }
		Reviews().Add(MoveTemp(Review));
	}

	static FString BackupPath(const FString& Original)
	{
		return FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("DreamFX/SourceEdits")
			/ (FPaths::GetCleanFilename(Original) + TEXT(".") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".bak")));
	}

	static int32 Encoding(const TArray<uint8>& Bytes)
	{
		if (Bytes.Num() >= 2 && Bytes[0] == 0xff && Bytes[1] == 0xfe) { return 1; }
		if (Bytes.Num() >= 2 && Bytes[0] == 0xfe && Bytes[1] == 0xff) { return 2; }
		if (Bytes.Num() >= 3 && Bytes[0] == 0xef && Bytes[1] == 0xbb && Bytes[2] == 0xbf) { return 3; }
		return 0;
	}

	static bool Publish(const FString& Action, const FSnapshot& State, const FEntry& Entry, const FString& Text,
		const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		const FString& File = State.Source.Path;
		const FString Backup = BackupPath(File);
		Result->SetBoolField(TEXT("sourceWritten"), false);
		if (!State.Source.Save(Text, Backup, Error)) { return false; }
		Result->SetStringField(TEXT("backup"), Backup);
		// Invalidate other approvals even when undo will bring the old bytes back (ABA).
		Reviews().RemoveAll([&](const FReview& Item) { return Item.File == File; });

		FReviewedSource Written;
		if (!Written.Load(File, Error) || !Written.Text.Equals(Text, ESearchCase::CaseSensitive)
			|| Encoding(Written.Bytes) != Encoding(State.Source.Bytes))
		{
			Result->SetStringField(TEXT("recovery"), TEXT("manual"));
			Error = TEXT("The published source cannot be verified. No automatic restore. Inspect ") + Backup + TEXT(". ") + Error;
			return false;
		}
		// Leave building and asset saves to the normal, separately authorized safety gate.
		FSourceWatcher::IgnoreOwnWrite(File, FOwnWriteLedger::HashBytes(Written.Bytes));
		FSnapshot After;
		if (!After.Read(Request, Error) || After.Context != State.Context || After.Source.Bytes != Written.Bytes)
		{
			// Save checks exact bytes again immediately before replacing. Preserve any concurrent work.
			const FString RecoveryBackup = BackupPath(File);
			FString RecoveryError;
			const bool bRestored = Written.Save(State.Source.Text, RecoveryBackup, RecoveryError) && State.Source.IsCurrent();
			if (bRestored)
			{
				FSourceWatcher::IgnoreOwnWrite(File, FOwnWriteLedger::HashBytes(State.Source.Bytes));
				Result->SetStringField(TEXT("recoveryBackup"), RecoveryBackup);
			}
			Result->SetStringField(TEXT("recovery"), bRestored ? TEXT("restored") : TEXT("manual"));
			Error = TEXT("Context changed during publication. ") + Error
				+ (bRestored ? TEXT(" Original source restored.") : TEXT(" Inspect backup ") + Backup + TEXT(". ") + RecoveryError);
			return false;
		}
		FReview Next;
		Next.Action = Action == TEXT("undoEdit") ? TEXT("redoEdit") : TEXT("undoEdit");
		Next.File = File;
		Next.Path = Entry.Path;
		Next.Revision = After.Revision(Entry.Path);
		Next.Backup = Backup;
		Next.BackupHash = FOwnWriteLedger::HashBytes(State.Source.Bytes);
		Result->SetStringField(TEXT("revision"), Next.Revision);
		Result->SetBoolField(TEXT("sourceWritten"), true);
		Result->SetBoolField(TEXT("assetSaved"), false);
		Result->SetBoolField(TEXT("needsBuild"), Action != TEXT("undoEdit"));
		Issue(MoveTemp(Next), Result);
		return true;
	}

	bool Edit(const FString& Action, const FSnapshot& State, const FEntry& Entry,
		const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		const FString Revision = State.Revision(Entry.Path);
		FString Expected;
		if (!Request->TryGetStringField(TEXT("revision"), Expected) || Expected != Revision)
		{
			Result->SetStringField(TEXT("conflict"), Entry.Path);
			Error = TEXT("Source, asset, buffer, dependency or session changed. Read and review again: ") + Entry.Path;
			return false;
		}
		if (Action == TEXT("previewEdit"))
		{
			FProposal Proposal;
			if (!Preview(State, Entry, Request, Result, Proposal, Error)) { return false; }
			if (!State.bBuffer)
			{
				FReview Review;
				Review.File = State.Source.Path;
				Review.Path = Entry.Path;
				Review.Revision = Revision;
				Review.Action = TEXT("applyEdit");
				Review.ProposedHash = Digest(Proposal.Text);
				Issue(MoveTemp(Review), Result);
			}
			return true;
		}

		if (State.bBuffer || !State.ReadOnly.IsEmpty()) { Error = State.ReadOnly; return false; }
		const TArray<TSharedPtr<FJsonValue>>* Selection = nullptr;
		if (!Request->TryGetArrayField(TEXT("selected"), Selection) || !Selection || Selection->Num() != 1
			|| !(*Selection)[0] || (*Selection)[0]->Type != EJson::String || (*Selection)[0]->AsString() != Entry.Path)
		{
			Error = TEXT("Select exactly the one reviewed scope.");
			return false;
		}
		FString Id;
		Request->TryGetStringField(TEXT("reviewId"), Id);
		const FReview* Match = Reviews().FindByPredicate([&](const FReview& Candidate)
		{
			return Candidate.Id == Id && Candidate.Action == Action && Candidate.File == State.Source.Path
				&& Candidate.Path == Entry.Path && Candidate.Revision == Revision;
		});
		if (!Match)
		{
			Error = TEXT("Unknown, consumed, expired or mismatched review. Read and review again.");
			return false;
		}
		const FReview Review = *Match;
		if (Action == TEXT("applyEdit"))
		{
			FProposal Proposal;
			if (!Preview(State, Entry, Request, Result, Proposal, Error)) { return false; }
			if (Review.ProposedHash != Digest(Proposal.Text))
			{
				Error = TEXT("The proposed change differs from the approved preview.");
				return false;
			}
			return Publish(Action, State, Entry, Proposal.Text, Request, Result, Error);
		}

		if (Request->HasField(TEXT("value")) || Request->HasField(TEXT("backup")))
		{
			Error = TEXT("Restores use the recorded backup only. Omit value and backup.");
			return false;
		}
		FReviewedSource Restore;
		if (!Restore.Load(Review.Backup, Error) || Review.BackupHash != FOwnWriteLedger::HashBytes(Restore.Bytes))
		{
			Error = TEXT("The recorded backup is missing or has been changed. ") + Error;
			return false;
		}
		return Publish(Action, State, Entry, Restore.Text, Request, Result, Error);
	}
}
