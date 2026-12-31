#include "Native/DreamFXNativeScopes.h"

#include "Misc/PackageName.h"
#include "Native/DreamFXNativeEdit.h"
#include "Native/DreamFXNativeTransaction.h"
#include "NiagaraSystem.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::NativeScopes
{
	static bool ReadIndex(const FObject& Request, const TCHAR* Field, int32 Minimum, int32 Maximum, int32& Value)
	{
		if (!Request->HasField(Field)) { return true; }
		double Number = 0;
		if (!Request->HasTypedField<EJson::Number>(Field) || !Request->TryGetNumberField(Field, Number)
			|| !FMath::IsFinite(Number) || Number < Minimum || Number > Maximum || Number != int32(Number))
		{
			return false;
		}
		Value = int32(Number);
		return true;
	}

	static UNiagaraSystem* ResolveSystem(const FString& Asset)
	{
		if (!FPackageName::IsValidObjectPath(Asset) || Asset.Contains(TEXT(":")) || !Asset.Contains(TEXT("."))) { return nullptr; }
		UNiagaraSystem* System = FindObject<UNiagaraSystem>(nullptr, *Asset);
		if (!System && FPackageName::DoesPackageExist(FPackageName::ObjectPathToPackageName(Asset)))
		{
			System = LoadObject<UNiagaraSystem>(nullptr, *Asset, nullptr, LOAD_NoRedirects | LOAD_NoWarn);
		}
		return IsValid(System) && !System->IsTemplate() && System->GetPathName() == Asset && System->GetOuter() == System->GetOutermost()
			? System : nullptr;
	}

	static const FEntry* ResolveScope(const FSnapshot& Snapshot, const FString& Path, bool bAllowAlias,
		const FObject& Result, FString& Error)
	{
		TArray<const FEntry*> Matches;
		for (const FEntry& Row : Snapshot.Entries)
		{
			if (Row.Path == Path || (bAllowAlias && !Path.Contains(TEXT("/")) && (Row.Name == Path || Row.Alias == Path)))
			{
				Matches.Add(&Row);
			}
		}
		if (Matches.Num() == 1) { return Matches[0]; }
		TArray<TSharedPtr<FJsonValue>> Candidates;
		for (const FEntry* Row : Matches) { Candidates.Add(MakeShared<FJsonValueString>(Row->Path)); }
		Result->SetArrayField(TEXT("candidates"), Candidates);
		Error = (Matches.IsEmpty() ? TEXT("Unknown scope: ") : TEXT("Ambiguous scope: ")) + Path + TEXT(". Read outline again.");
		return nullptr;
	}

	static bool Outline(const FObject& Request, const FObject& Result, const FSnapshot& Snapshot, const FString& Root, FString& Error)
	{
		int32 Budget = 16384, Offset = 0;
		TArray<const FEntry*> Matches;
		for (const FEntry& Entry : Snapshot.Entries)
		{
			if (Entry.Path == Root || Entry.Path.StartsWith(Root + TEXT("/"))) { Matches.Add(&Entry); }
		}
		if (!ReadIndex(Request, TEXT("budgetBytes"), 1024, 1048576, Budget)
			|| !ReadIndex(Request, TEXT("offset"), 0, Matches.Num() - 1, Offset))
		{
			Error = TEXT("Invalid outline budgetBytes (1024..1048576) or offset.");
			return false;
		}
		Result->SetNumberField(TEXT("total"), Matches.Num());
		Result->SetNumberField(TEXT("offset"), Offset);
		int32 Used = FTCHARToUTF8(*Compact(Result)).Length() + 80; // array, nextOffset, truncated and separators
		TArray<TSharedPtr<FJsonValue>> Rows;
		for (int32 Index = Offset; Index < Matches.Num(); ++Index)
		{
			const FEntry& Entry = *Matches[Index];
			const FObject Header = MakeShared<FJsonObject>();
			Header->SetStringField(TEXT("scope"), Entry.Path);
			Header->SetStringField(TEXT("kind"), Entry.Kind);
			Header->SetStringField(TEXT("name"), Entry.Name);
			Header->SetStringField(TEXT("revision"), Snapshot.Revision(Entry.Path));
			Used += FTCHARToUTF8(*Compact(Header)).Length() + 1;
			if (Used > Budget) { break; }
			Rows.Add(MakeShared<FJsonValueObject>(Header));
		}
		if (Rows.IsEmpty())
		{
			Error = TEXT("Increase budgetBytes to fit one complete scope header.");
			return false;
		}
		const int32 Next = Offset + Rows.Num();
		Result->SetArrayField(TEXT("scopes"), Rows);
		Result->SetBoolField(TEXT("truncated"), Next < Matches.Num());
		if (Next < Matches.Num()) { Result->SetNumberField(TEXT("nextOffset"), Next); }
		return true;
	}
}

namespace UE::DreamFX::Editor
{
	bool RunNativeScope(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		using namespace NativeScopes;
		Error.Reset();
		if (!IsInGameThread() || IsGarbageCollecting() || UE::IsSavingPackage())
		{
			Error = TEXT("Native scopes require the idle editor game thread.");
			return false;
		}
		static bool bBusy = false;
		if (bBusy) { Error = TEXT("Another native scope operation is active."); return false; }
		TGuardValue<bool> Guard(bBusy, true);
		FString Action, Asset, Path;
		if (!Request->TryGetStringField(TEXT("action"), Action) || !Request->TryGetStringField(TEXT("asset"), Asset))
		{
			Error = TEXT("Provide action and a complete Niagara system object path in asset.");
			return false;
		}
		if (Request->HasField(TEXT("source")) || Request->HasField(TEXT("buffer")) || Request->HasField(TEXT("bufferRevision")))
		{
			Error = TEXT("Do not mix a source or editor buffer with a native asset request.");
			return false;
		}
		const bool bOutline = Action == TEXT("outline");
		const bool bRead = Action == TEXT("readScope");
		if (bOutline && !Request->HasField(TEXT("scope"))) { Path = TEXT("system"); }
		else if (!Request->TryGetStringField(TEXT("scope"), Path) || Path.IsEmpty())
		{
			Error = TEXT("A nonempty scope is required.");
			return false;
		}
		UNiagaraSystem* System = ResolveSystem(Asset);
		if (!System) { Error = TEXT("No exact Niagara system at ") + Asset; return false; }
		FSnapshot Snapshot;
		Snapshot.Capture(*System);
		if (System->GetOutermost()->IsDirty() != Snapshot.bDirty)
		{
			Error = TEXT("Package changed during inspection. Read outline again.");
			return false;
		}
		Result->SetStringField(TEXT("asset"), Asset);
		Result->SetBoolField(TEXT("dirty"), Snapshot.bDirty);
		Result->SetBoolField(TEXT("managed"), Snapshot.bManaged);
		if (Snapshot.bManaged) { Result->SetStringField(TEXT("source"), Snapshot.Source); }
		if (!Snapshot.Blocker.IsEmpty()) { Result->SetStringField(TEXT("readOnlyReason"), Snapshot.Blocker); }
		if (!Snapshot.DiskBlocker.IsEmpty()) { Result->SetStringField(TEXT("diskBlocked"), Snapshot.DiskBlocker); }
		const FEntry* Entry = ResolveScope(Snapshot, Path, bRead || bOutline, Result, Error);
		if (!Entry) { return false; }
		Result->SetStringField(TEXT("scope"), Entry->Path);
		Result->SetStringField(TEXT("revision"), Snapshot.Revision(Entry->Path));
		if (bOutline) { return Outline(Request, Result, Snapshot, Entry->Path, Error); }
		if (bRead)
		{
			Result->SetStringField(TEXT("kind"), Entry->Kind);
			Result->SetObjectField(TEXT("detail"), Entry->Detail);
			Result->SetArrayField(TEXT("dependencies"), Snapshot.Dependencies);
			Result->SetBoolField(TEXT("editable"), Entry->Script && !Snapshot.bManaged && Snapshot.Blocker.IsEmpty());
			return true;
		}
		if (Action == TEXT("saveSelected")) { return SaveSelected(Request, Result, Snapshot, *Entry, Error); }
		if (Action == TEXT("previewEdit") || Action == TEXT("applyEdit"))
		{
			return Edit(Request, Result, Snapshot, *Entry, Error);
		}
		Error = TEXT("Unsupported native scope action: ") + Action;
		return false;
	}
}
