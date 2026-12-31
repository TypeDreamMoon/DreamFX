#include "Native/DreamFXScopes.h"

#include "Native/DreamFXScopesInternal.h"
#include "Serialization/JsonSerializer.h"

namespace UE::DreamFX::Editor::SourceScopes
{
	static void Describe(const FSnapshot& State, const FEntry& E, const TSharedRef<FJsonObject>& Item)
	{
		Item->SetStringField(TEXT("scope"), E.Path);
		Item->SetStringField(TEXT("revision"), State.Revision(E.Path));
		Item->SetStringField(TEXT("kind"), E.Kind);
		Item->SetStringField(TEXT("name"), E.Name);
		if (!E.Type.IsEmpty()) { Item->SetStringField(TEXT("type"), E.Type); }
		Item->SetStringField(TEXT("declaration"), E.File);
		Item->SetNumberField(TEXT("line"), E.Location.Line);
		Item->SetNumberField(TEXT("column"), E.Location.Column);
		Item->SetNumberField(TEXT("start"), E.Start);
		Item->SetNumberField(TEXT("end"), E.End);
		Item->SetBoolField(TEXT("ambiguous"), E.bAmbiguous);
		Item->SetBoolField(TEXT("local"), E.File == State.Source.Path);
		Item->SetBoolField(TEXT("literalCandidate"), E.bCandidate);
	}

	const FEntry* FSnapshot::Find(const FString& Path, const TSharedRef<FJsonObject>& Result, FString& Error) const
	{
		const FEntry* E = Entries.FindByPredicate([&](const FEntry& Item) { return Item.Path == Path; });
		if (!E) { Error = TEXT("Unknown scope. Read the outline again: ") + Path; return nullptr; }
		if (!E->bAmbiguous) { return E; }
		TArray<TSharedPtr<FJsonValue>> Candidates;
		for (const FEntry& Other : Entries)
		{
			if (Other.Path.Equals(Path, ESearchCase::IgnoreCase)
				|| (Other.bAmbiguous && Path.StartsWith(Other.Path + TEXT("/"))))
			{
				const auto Row = MakeShared<FJsonObject>();
				Describe(*this, Other, Row);
				Candidates.Add(MakeShared<FJsonValueObject>(Row));
			}
		}
		Result->SetArrayField(TEXT("candidates"), Candidates);
		Error = TEXT("Ambiguous scope. Give declarations distinct names or module aliases: ") + Path;
		return nullptr;
	}

	void DescribeImpact(const FSnapshot& State, const TSharedRef<FJsonObject>& Result)
	{
		auto Strings = [&](const TCHAR* Key, const TArray<FString>& Values)
		{
			TArray<TSharedPtr<FJsonValue>> Items;
			for (const FString& Value : Values) { Items.Add(MakeShared<FJsonValueString>(Value)); }
			Result->SetArrayField(Key, Items);
		};
		Strings(TEXT("dependencies"), State.Dependencies);
		Strings(TEXT("consumers"), State.Consumers);
	}

	static int32 JsonBytes(const TSharedRef<FJsonObject>& Object)
	{
		FString Json;
		if (!FJsonSerializer::Serialize(Object, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json)))
		{
			return MAX_int32;
		}
		return FTCHARToUTF8(*Json).Length();
	}

	static bool Outline(const FSnapshot& State, const FEntry& Root, const TSharedRef<FJsonObject>& Request,
		const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		int32 Offset = 0, Budget = 16384;
		auto IntField = [&](const TCHAR* Key, int32& Value, int32 Max)
		{
			if (!Request->HasField(Key)) { return true; }
			double N = 0;
			if (!Request->HasTypedField<EJson::Number>(Key) || !Request->TryGetNumberField(Key, N)
				|| !FMath::IsFinite(N) || N < 0 || N > Max || N != FMath::TruncToDouble(N))
			{
				Error = TEXT("Invalid pagination field: ") + FString(Key);
				return false;
			}
			Value = static_cast<int32>(N);
			return true;
		};
		TArray<const FEntry*> Rows;
		for (const FEntry& E : State.Entries)
		{
			if (&Root == &E || Root.Path == TEXT("/") || E.Path.StartsWith(Root.Path + TEXT("/"), ESearchCase::CaseSensitive))
			{
				Rows.Add(&E);
			}
		}
		if (!IntField(TEXT("budgetBytes"), Budget, 1048576) || !IntField(TEXT("offset"), Offset, Rows.Num() - 1))
		{
			return false;
		}
		Result->SetNumberField(TEXT("offset"), Offset);
		Result->SetNumberField(TEXT("total"), Rows.Num());
		Result->SetNumberField(TEXT("nextOffset"), Rows.Num());
		TArray<TSharedPtr<FJsonValue>> Page;
		Result->SetArrayField(TEXT("scopes"), Page);
		int64 Used = JsonBytes(Result);
		for (int32 I = Offset; I < Rows.Num(); ++I)
		{
			const FEntry& E = *Rows[I];
			const auto Row = MakeShared<FJsonObject>();
			Describe(State, E, Row);
			const int32 End = FMath::Min(E.End - E.Start, 72);
			const FString& Text = State.TextFor(E.File);
			const int32 Length = End < E.End - E.Start && StringConv::IsHighSurrogate(Text[E.Start + End - 1]) ? End - 1 : End;
			Row->SetStringField(TEXT("summary"), Text.Mid(E.Start, Length));
			if (Length < E.End - E.Start) { Row->SetNumberField(TEXT("truncatedAt"), E.Start + Length); }
			Used += JsonBytes(Row) + (Page.IsEmpty() ? 0LL : 1LL);
			if (Used > Budget) { break; }
			Page.Add(MakeShared<FJsonValueObject>(Row));
		}
		if (Page.IsEmpty()) { Error = TEXT("budgetBytes cannot hold one scope. Increase it."); return false; }
		const int32 Next = Offset + Page.Num();
		if (Next < Rows.Num()) { Result->SetNumberField(TEXT("nextOffset"), Next); }
		else { Result->RemoveField(TEXT("nextOffset")); }
		Result->SetArrayField(TEXT("scopes"), Page);
		return true;
	}
}

namespace UE::DreamFX::Editor
{
	bool RunSourceScope(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		using namespace SourceScopes;
		Error.Reset();
		if (!IsInGameThread()) { Error = TEXT("Source scopes require the game thread."); return false; }
		FString Action, Path;
		Request->TryGetStringField(TEXT("action"), Action);
		const bool bEditing = Action == TEXT("previewEdit") || Action == TEXT("applyEdit")
			|| Action == TEXT("undoEdit") || Action == TEXT("redoEdit");
		if (!bEditing && Action != TEXT("outline") && Action != TEXT("readScope"))
		{
			Error = TEXT("Unknown source action.");
			return false;
		}
		static bool bEditingSource = false;
		if (bEditing && bEditingSource) { Error = TEXT("Another source edit is in progress."); return false; }
		TGuardValue<bool> Guard(bEditingSource, bEditingSource || bEditing);
		if (Action == TEXT("outline") && !Request->HasField(TEXT("scope"))) { Path = TEXT("/"); }
		else if (!Request->TryGetStringField(TEXT("scope"), Path) || Path.IsEmpty())
		{
			Error = TEXT("An exact scope is required.");
			return false;
		}

		FSnapshot State;
		if (!State.Read(Request, Error)) { return false; }
		const FEntry* Entry = State.Find(Path, Result, Error);
		if (!Entry) { return false; }
		Result->SetStringField(TEXT("source"), State.Source.Path);
		Result->SetStringField(TEXT("scope"), Path);
		Result->SetStringField(TEXT("revision"), State.Revision(Path));
		Result->SetStringField(TEXT("package"), State.Package);
		Result->SetBoolField(TEXT("dirty"), State.bDirty);
		Result->SetBoolField(TEXT("bufferOwned"), State.bBuffer);
		if (!State.ReadOnly.IsEmpty()) { Result->SetStringField(TEXT("diskBlocked"), State.ReadOnly); }
		if (Action == TEXT("outline")) { return Outline(State, *Entry, Request, Result, Error); }

		if (bEditing) { return SourceScopes::Edit(Action, State, *Entry, Request, Result, Error); }
		Describe(State, *Entry, Result);
		DescribeImpact(State, Result);
		const FString& Text = State.TextFor(Entry->File);
		Result->SetStringField(TEXT("text"), Text.Mid(Entry->Start, Entry->End - Entry->Start));
		if (Entry->Value)
		{
			const FValue& V = *Entry->Value;
			Result->SetStringField(TEXT("value"), Text.Mid(V.StartOffset, V.EndOffset - V.StartOffset));
		}
		return true;
	}
}
