#include "Native/DreamFXAssetBatch.h"

#include "Misc/EngineVersionComparison.h"

#if !UE_VERSION_OLDER_THAN(5, 8, 0)
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Native/DreamFXSupport.h"
#include "Native/DreamFXSupportCollection.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::AssetBatch
{
	using namespace Support;

	struct FEntry
	{
		FString Path;
		FString Kind;
		FString Parent;
		int32 ParentIndex = INDEX_NONE;
		TArray<FString> Edges;
		TArray<int32> Dependencies;
		FObject Declaration = MakeShared<FJsonObject>();
		FObject Report = MakeShared<FJsonObject>();
		FObject After = MakeShared<FJsonObject>();
		bool bReady = false;
		FString SavedHash;
		FObject Bound = MakeShared<FJsonObject>();

		void Status(const TCHAR* Value, const FString& Reason = FString()) const
		{
			Report->SetStringField(TEXT("status"), Value);
			if (!Reason.IsEmpty()) { Report->SetStringField(TEXT("error"), Reason); }
		}

		FObject SupportRequest(const TCHAR* Action) const
		{
			const auto Request = MakeShared<FJsonObject>();
			Request->SetStringField(TEXT("action"), Action);
			Request->SetStringField(TEXT("asset"), Path);
			Request->SetObjectField(TEXT("declaration"), Declaration);
			return Request;
		}
	};

	static bool Parse(const FObject& Row, FEntry& Entry, FString& Error)
	{
		if (!Fields(Row, {TEXT("asset"), TEXT("declaration"), TEXT("dependsOn")}, Error)) { return false; }
		if (!String(Row, TEXT("asset"), Entry.Path) || !ValidPath(Entry.Path, true))
		{
			return Fail(Error, TEXT("Expected a new /Game/ package target."));
		}
		Entry.Report->SetStringField(TEXT("asset"), Entry.Path);
		const TSharedPtr<FJsonObject>* Declaration = nullptr;
		if (!Row->TryGetObjectField(TEXT("declaration"), Declaration) ||
			!String(Declaration->ToSharedRef(), TEXT("kind"), Entry.Kind))
		{
			return Fail(Error, TEXT("Missing support declaration or kind."));
		}
		Entry.Declaration = Declaration->ToSharedRef();
		if (Entry.Kind == TEXT("instance") && (!String(Entry.Declaration, TEXT("parent"), Entry.Parent) ||
			!ValidPath(Entry.Parent, false)))
		{
			return Fail(Error, TEXT("Expected an instance parent long package name."));
		}
		if (Row->HasField(TEXT("dependsOn")))
		{
			const FValues* Edges = nullptr;
			if (!Row->TryGetArrayField(TEXT("dependsOn"), Edges)) { return Fail(Error, TEXT("Expected dependsOn array.")); }
			for (const auto& Item : *Edges)
			{
				if (!Item || Item->Type != EJson::String || !ValidPath(Item->AsString(), true) || Entry.Edges.Contains(Item->AsString()))
				{
					return Fail(Error, TEXT("Invalid or duplicate dependsOn path."));
				}
				Entry.Edges.Add(Item->AsString());
			}
		}
		return true;
	}

	// Visiting edges in request order gives a stable plan. Keep the active path separately
	// from completed nodes so a diamond is legal and a cycle includes its closing edge.
	static bool Visit(int32 Index, const TArray<FEntry>& Entries, TArray<int32>& Stack, TArray<int32>& Order, FString& Error)
	{
		if (Order.Contains(Index)) { return true; }
		const int32 Start = Stack.IndexOfByKey(Index);
		if (Start != INDEX_NONE)
		{
			TArray<FString> Chain;
			for (int32 Pos = Start; Pos < Stack.Num(); ++Pos)
			{
				Entries[Stack[Pos]].Status(TEXT("failed"), TEXT("Dependency cycle"));
				Chain.Add(Entries[Stack[Pos]].Path);
			}
			Chain.Add(Entries[Index].Path);
			return Fail(Error, TEXT("Dependency cycle: ") + FString::Join(Chain, TEXT(" -> ")));
		}
		Stack.Add(Index);
		for (int32 Dependency : Entries[Index].Dependencies)
		{
			if (!Visit(Dependency, Entries, Stack, Order, Error)) { return false; }
		}
		Stack.Pop(EAllowShrinking::No);
		Order.Add(Index);
		return true;
	}

	static bool Graph(const FObject& Request, const FObject& Result, TArray<FEntry>& Entries, TArray<int32>& Order, FString& Error)
	{
		const FValues* Rows = nullptr;
		if (!Request->TryGetArrayField(TEXT("assets"), Rows) || Rows->IsEmpty() || Rows->Num() > 256)
		{
			return Fail(Error, TEXT("Expected 1 to 256 assets."));
		}
		Entries.SetNum(Rows->Num());
		FValues Reports;
		for (FEntry& Entry : Entries)
		{
			Entry.Status(TEXT("skipped"));
			Entry.Report->SetBoolField(TEXT("saved"), false);
			Entry.Report->SetBoolField(TEXT("allocated"), false);
			Reports.Add(MakeShared<FJsonValueObject>(Entry.Report));
		}
		Result->SetArrayField(TEXT("packages"), MoveTemp(Reports));
		TMap<FName, int32> Targets;
		for (int32 Index = 0; Index < Entries.Num(); ++Index)
		{
			FEntry& Entry = Entries[Index];
			const auto& Item = (*Rows)[Index];
			const TSharedPtr<FJsonObject>* Row = nullptr;
			if (!Item || !Item->TryGetObject(Row) || !Parse(Row->ToSharedRef(), Entry, Error) || Targets.Contains(FName(*Entry.Path)))
			{
				if (Error.IsEmpty()) { Error = TEXT("Expected a unique target object: ") + Entry.Path; }
				Error = FString::Printf(TEXT("assets[%d]: %s"), Index, *Error);
				Entry.Status(TEXT("failed"), Error);
				return false;
			}
			Targets.Add(FName(*Entry.Path), Index);
		}
		for (FEntry& Entry : Entries)
		{
			if (!Entry.Parent.IsEmpty())
			{
				if (const int32* Parent = Targets.Find(FName(*Entry.Parent)))
				{
					Entry.ParentIndex = *Parent;
					if (!Entry.Parent.Equals(Entries[*Parent].Path, ESearchCase::CaseSensitive))
					{
						Entry.Status(TEXT("failed"), TEXT("Inconsistent parent casing."));
						return Fail(Error, TEXT("Inconsistent parent path casing: ") + Entry.Parent);
					}
					Entry.Edges.AddUnique(Entry.Parent);
				}
			}
			FValues Edges;
			for (const FString& Path : Entry.Edges)
			{
				const int32* Target = Targets.Find(FName(*Path));
				if (!Target || !Path.Equals(Entries[*Target].Path, ESearchCase::CaseSensitive))
				{
					Error = TEXT("Not an exact batch dependency: ") + Entry.Path + TEXT(" -> ") + Path;
					Entry.Status(TEXT("failed"), Error);
					return false;
				}
				Entry.Dependencies.Add(*Target);
				Edges.Add(MakeShared<FJsonValueString>(Path));
			}
			Entry.Report->SetArrayField(TEXT("dependsOn"), MoveTemp(Edges));
		}
		TArray<int32> Stack;
		for (int32 Index = 0; Index < Entries.Num(); ++Index)
		{
			if (!Visit(Index, Entries, Stack, Order, Error)) { return false; }
		}
		FValues Paths;
		for (int32 Index : Order) { Paths.Add(MakeShared<FJsonValueString>(Entries[Index].Path)); }
		Result->SetArrayField(TEXT("order"), MoveTemp(Paths));
		return true;
	}

	// A parent that is itself a creation target has no disk hash yet. Project from the
	// normalized, typed declaration only. Never allocate the target or a temporary package.
	static bool ProjectInstance(FEntry& Entry, const FEntry& Parent, FString& Error)
	{
		if (Parent.Kind != TEXT("collection")) { return Fail(Error, TEXT("Expected a collection at ") + Parent.Path); }
		const auto& Json = Entry.Declaration;
		if (!Fields(Json, {TEXT("kind"), TEXT("parent"), TEXT("overrides")}, Error)) { return false; }
		const FValues* Rows = nullptr;
		if (!Json->TryGetArrayField(TEXT("overrides"), Rows)) { return Fail(Error, TEXT("Expected overrides array.")); }
		TArray<FAssetData> Found;
		FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get().GetAssetsByPackageName(FName(*Entry.Path), Found);
		const FString File = FPackageName::LongPackageNameToFilename(Entry.Path, FPackageName::GetAssetPackageExtension());
		if (!Found.IsEmpty() || FindPackage(nullptr, *Entry.Path) || FPackageName::DoesPackageExist(Entry.Path) ||
			IFileManager::Get().FileExists(*File))
		{
			return Fail(Error, TEXT("Occupied instance target: ") + Entry.Path);
		}
		const auto ParentDeclaration = Parent.After->GetObjectField(TEXT("declaration"));
		Collection::FVariables Values, Overrides;
		if (!Collection::ParseVariables(ParentDeclaration->GetArrayField(TEXT("parameters")), Values, Error) ||
			!Collection::ParseVariables(*Rows, Overrides, Error)) { return false; }

		FValues Explicit, Effective;
		for (auto& Value : Values)
		{
			const auto* Override = Overrides.FindByPredicate([&](const FNiagaraVariable& Var) { return Var.GetName() == Value.GetName(); });
			if (Override)
			{
				if (Override->GetType() != Value.GetType()) { return Fail(Error, TEXT("Incompatible parameter: ") + Value.GetName().ToString()); }
				Value.SetData(Override->GetData());
				Explicit.Add(MakeShared<FJsonValueObject>(Collection::DescribeVariable(Value)));
			}
			const auto Row = Collection::DescribeVariable(Value);
			Row->SetBoolField(TEXT("overridden"), Override != nullptr);
			Effective.Add(MakeShared<FJsonValueObject>(Row));
		}
		if (Explicit.Num() != Overrides.Num())
		{
			for (const auto& Override : Overrides)
			{
				if (!Values.ContainsByPredicate([&](const FNiagaraVariable& Var) { return Var.GetName() == Override.GetName(); }))
				{
					return Fail(Error, TEXT("Missing parameter: ") + Override.GetName().ToString());
				}
			}
			return Fail(Error, TEXT("Ambiguous overrides."));
		}
		const auto Declaration = MakeShared<FJsonObject>();
		Declaration->SetStringField(TEXT("kind"), TEXT("instance"));
		Declaration->SetStringField(TEXT("parent"), Parent.Path);
		Declaration->SetArrayField(TEXT("overrides"), MoveTemp(Explicit));
		const auto Facts = MakeShared<FJsonObject>();
		Facts->SetObjectField(TEXT("declaration"), ParentDeclaration);
		Facts->SetArrayField(TEXT("gaps"), FValues());
		Facts->SetBoolField(TEXT("pending"), true);
		Entry.After->SetObjectField(TEXT("parentFacts"), Facts);
		Entry.After->SetObjectField(TEXT("declaration"), Declaration);
		Entry.After->SetArrayField(TEXT("effective"), MoveTemp(Effective));
		Entry.After->SetArrayField(TEXT("gaps"), FValues());
		return true;
	}

	static bool PreviewOne(const FEntry& Entry, const FObject& Preview, FString& Error)
	{
		if (!RunSupportAction(Entry.SupportRequest(TEXT("previewSupport")), Preview, Error)) { return false; }
		return Preview->GetBoolField(TEXT("canCreate")) || Fail(Error, TEXT("Occupied target: ") + Entry.Path);
	}

	static bool Preflight(TArray<FEntry>& Entries, const TArray<int32>& Order, const FObject& Result, FString& Error)
	{
		TMap<FName, FString> Namespaces;
		TArray<FString> Errors;
		for (int32 Index : Order)
		{
			FEntry& Entry = Entries[Index];
			const auto* Blocked = Entry.Dependencies.FindByPredicate([&](int32 Id) { return !Entries[Id].bReady; });
			if (Blocked)
			{
				Entry.Status(TEXT("blocked"), TEXT("Failed dependency: ") + Entries[*Blocked].Path);
				continue;
			}
			FString Reason;
			if (Entry.ParentIndex != INDEX_NONE)
			{
				Entry.bReady = ProjectInstance(Entry, Entries[Entry.ParentIndex], Reason);
			}
			else
			{
				const auto Preview = MakeShared<FJsonObject>();
				Entry.bReady = PreviewOne(Entry, Preview, Reason);
				if (Entry.bReady) { Entry.After = Preview->GetObjectField(TEXT("after")).ToSharedRef(); }
			}
			if (Entry.bReady && Entry.Kind == TEXT("collection"))
			{
				const FName Name(*Entry.After->GetObjectField(TEXT("declaration"))->GetStringField(TEXT("namespace")));
				if (const auto* Other = Namespaces.Find(Name))
				{
					Entry.bReady = Fail(Reason, TEXT("Duplicate namespace with ") + *Other);
				}
				else { Namespaces.Add(Name, Entry.Path); }
			}
			if (!Entry.bReady)
			{
				Entry.Status(TEXT("failed"), Reason);
				Errors.Add(Entry.Path + TEXT(": ") + Reason);
				continue;
			}
			Entry.Report->SetField(TEXT("before"), MakeShared<FJsonValueNull>());
			Entry.Report->SetObjectField(TEXT("after"), Entry.After);
			Entry.Status(TEXT("ready"));
		}
		Result->SetBoolField(TEXT("preflightPassed"), Errors.IsEmpty());
		return Errors.IsEmpty() || Fail(Error, FString::Join(Errors, TEXT("\n")));
	}

	// Only the new parent package's hash is unknown at review time. Bind it to the
	// exact package just written, keeping the rest of the approved snapshot untouched.
	static FObject BindParent(const FEntry& Entry, const TArray<FEntry>& Entries)
	{
		if (Entry.ParentIndex == INDEX_NONE) { return Entry.After; }
		const auto Parent = Entry.After->GetObjectField(TEXT("parentFacts"));
		const auto Facts = MakeShared<FJsonObject>();
		Facts->SetObjectField(TEXT("declaration"), Parent->GetObjectField(TEXT("declaration")));
		Facts->SetArrayField(TEXT("gaps"), Parent->GetArrayField(TEXT("gaps")));
		Facts->SetBoolField(TEXT("dirty"), false);
		Facts->SetStringField(TEXT("fileHash"), Entries[Entry.ParentIndex].SavedHash);
		const auto Bound = MakeShared<FJsonObject>();
		Bound->SetObjectField(TEXT("parentFacts"), Facts);
		Bound->SetObjectField(TEXT("declaration"), Entry.After->GetObjectField(TEXT("declaration")));
		Bound->SetArrayField(TEXT("effective"), Entry.After->GetArrayField(TEXT("effective")));
		Bound->SetArrayField(TEXT("gaps"), Entry.After->GetArrayField(TEXT("gaps")));
		return Bound;
	}

	static FString FileHash(const FEntry& Entry)
	{
		const FString File = FPackageName::LongPackageNameToFilename(Entry.Path, FPackageName::GetAssetPackageExtension());
		const auto Hash = FMD5Hash::HashFile(*File);
		return Hash.IsValid() ? LexToString(Hash) : FString();
	}

	static bool VerifySaved(const FEntry& Entry, FString& Error)
	{
		if (Entry.SavedHash.IsEmpty() || Entry.SavedHash != FileHash(Entry))
		{
			return Fail(Error, TEXT("Saved file missing or changed: ") + Entry.Path);
		}
		const auto Current = MakeShared<FJsonObject>();
		if (!RunSupportAction(Entry.SupportRequest(TEXT("readSupport")), Current, Error)) { return false; }
		if (Current->GetBoolField(TEXT("dirty"))) { return Fail(Error, TEXT("New unsaved changes in ") + Entry.Path); }
		for (const auto* Key : {TEXT("asset"), TEXT("saved"), TEXT("allocated"), TEXT("dirty")}) { Current->RemoveField(Key); }
		return Canonical(Current).Equals(Canonical(Entry.Bound), ESearchCase::CaseSensitive) ||
			Fail(Error, TEXT("Saved asset differs from review: ") + Entry.Path);
	}

	static bool SaveEntry(FEntry& Entry, const TArray<FEntry>& Entries, int32& SavedCount, FString& Error)
	{
		for (int32 Index : Entry.Dependencies)
		{
			if (!VerifySaved(Entries[Index], Error)) { return false; }
		}
		Entry.Bound = BindParent(Entry, Entries);
		if (Entry.ParentIndex != INDEX_NONE)
		{
			Entry.Report->SetStringField(TEXT("boundParentHash"), Entries[Entry.ParentIndex].SavedHash);
		}
		const auto Preview = MakeShared<FJsonObject>();
		if (!PreviewOne(Entry, Preview, Error)) { return false; }
		const auto Current = Preview->GetObjectField(TEXT("after")).ToSharedRef();
		if (!Canonical(Current).Equals(Canonical(Entry.Bound), ESearchCase::CaseSensitive))
		{
			return Fail(Error, TEXT("Target or dependency changed during the batch."));
		}

		const auto Create = Entry.SupportRequest(TEXT("createSupport"));
		Create->SetStringField(TEXT("reviewId"), Preview->GetStringField(TEXT("reviewId")));
		const auto Outcome = MakeShared<FJsonObject>();
		const bool bOK = RunSupportAction(Create, Outcome, Error);
		Entry.Report->SetBoolField(TEXT("allocated"), Outcome->GetBoolField(TEXT("allocated")));
		const bool bSaved = Outcome->GetBoolField(TEXT("saved"));
		Entry.Report->SetBoolField(TEXT("saved"), bSaved);
		if (bSaved)
		{
			++SavedCount;
			Entry.SavedHash = FileHash(Entry);
			Entry.Report->SetStringField(TEXT("fileHash"), Entry.SavedHash);
		}
		if (!bOK) { return false; }
		if (!bSaved) { return Fail(Error, TEXT("Creation returned without a saved package.")); }
		return VerifySaved(Entry, Error);
	}

	static bool CreateBatch(TArray<FEntry>& Entries, const TArray<int32>& Order, const FObject& Result, FString& Error)
	{
		int32 SavedCount = 0;
		for (int32 Index : Order)
		{
			FEntry& Entry = Entries[Index];
			if (!SaveEntry(Entry, Entries, SavedCount, Error))
			{
				Entry.Status(TEXT("failed"), Error);
				Result->SetNumberField(TEXT("savedCount"), SavedCount);
				Result->SetStringField(TEXT("stoppedAt"), Entry.Path);
				Error = Entry.Path + TEXT(": ") + Error;
				return false;
			}
			Entry.Status(TEXT("saved"));
			Result->SetNumberField(TEXT("savedCount"), SavedCount);
		}
		return true;
	}

	static FString ReviewId(const FObject& Result)
	{
		const auto Manifest = MakeShared<FJsonObject>();
		Manifest->SetStringField(TEXT("project"), FPaths::ConvertRelativePathToFull(FPaths::ProjectDir()));
		Manifest->SetArrayField(TEXT("order"), Result->GetArrayField(TEXT("order")));
		Manifest->SetArrayField(TEXT("packages"), Result->GetArrayField(TEXT("packages")));
		const FString Text = TEXT("asset-batch-v1\n") + Canonical(Manifest);
		const FTCHARToUTF8 Bytes(*Text);
		return FMD5::HashBytes(reinterpret_cast<const uint8*>(Bytes.Get()), Bytes.Length());
	}
}
#endif

namespace UE::DreamFX::Editor
{
	bool RunAssetBatchAction(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		Error.Reset();
#if UE_VERSION_OLDER_THAN(5, 8, 0)
		Error = TEXT("Native asset batches require Niagara 5.8 or later.");
		return false;
#else
		Result->SetBoolField(TEXT("preflightPassed"), false);
		Result->SetNumberField(TEXT("savedCount"), 0);
		for (const auto* Key : {TEXT("reviewId"), TEXT("stoppedAt"), TEXT("packages"), TEXT("order")}) { Result->RemoveField(Key); }
		if (!IsInGameThread()) { return Support::Fail(Error, TEXT("Asset batches require the editor game thread.")); }
		FString Action;
		if (!Support::String(Request, TEXT("action"), Action) || (Action != TEXT("previewAssetBatch") && Action != TEXT("createAssetBatch")))
		{
			return Support::Fail(Error, TEXT("Unknown asset batch action."));
		}
		TArray<AssetBatch::FEntry> Entries;
		TArray<int32> Order;
		if (!AssetBatch::Graph(Request, Result, Entries, Order, Error) ||
			!AssetBatch::Preflight(Entries, Order, Result, Error)) { return false; }
		const FString Review = AssetBatch::ReviewId(Result);
		if (Action == TEXT("previewAssetBatch"))
		{
			Result->SetStringField(TEXT("reviewId"), Review);
			return true;
		}
		for (const auto& Entry : Entries) { Entry.Status(TEXT("skipped")); }
		FString Approved;
		if (!Support::String(Request, TEXT("reviewId"), Approved) || !Approved.Equals(Review, ESearchCase::CaseSensitive))
		{
			return Support::Fail(Error, TEXT("Missing or stale batch reviewId. Run previewAssetBatch again."));
		}
		return AssetBatch::CreateBatch(Entries, Order, Result, Error);
#endif
	}
}
