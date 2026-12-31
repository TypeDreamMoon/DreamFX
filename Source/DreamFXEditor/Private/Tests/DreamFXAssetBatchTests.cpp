#include "Misc/AutomationTest.h"
#include "Misc/EngineVersionComparison.h"

#if WITH_AUTOMATION_TESTS && !UE_VERSION_OLDER_THAN(5, 8, 0)
#include "Native/DreamFXAssetBatch.h"
#include "Native/DreamFXSupport.h"
#include "DreamFXSupportTestPackages.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "NiagaraParameterCollection.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::AssetBatchTests
{
	using FJson = TSharedRef<FJsonObject>;
	using FRows = TArray<TSharedPtr<FJsonValue>>;

	struct FFixture
	{
		FAutomationTestBase& Test;
		const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString Root = TEXT("/Game/DreamFXAutomation/Batches/") + Id + TEXT("/");
		FJson Result = MakeShared<FJsonObject>();
		SupportTests::FCreatedPackages Created;
		explicit FFixture(FAutomationTestBase& InTest) : Test(InTest), Created(InTest, Root) {}

		bool Approve(const FJson& Req)
		{
			if (!Run(Req, TEXT("previewAssetBatch"))) { return false; }
			Req->SetStringField(TEXT("reviewId"), Result->GetStringField(TEXT("reviewId")));
			return true;
		}

		static FString FileFor(const FString& Path)
		{
			return FPackageName::LongPackageNameToFilename(Path, FPackageName::GetAssetPackageExtension());
		}

		FJson Entry(const TCHAR* Leaf, const FString& Text)
		{
			const auto Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("asset"), Root + Leaf);
			TSharedPtr<FJsonObject> Declaration;
			if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Declaration)) { Test.AddError(TEXT("Invalid batch fixture: ") + Text); }
			else { Row->SetObjectField(TEXT("declaration"), Declaration); }
			return Row;
		}

		FJson Parent(const TCHAR* Leaf = TEXT("NPC_Parent"))
		{
			const auto Row = Entry(Leaf, TEXT(R"({"kind":"collection","parameters":[
				{"name":"Power","type":"float","value":4},{"name":"Enabled","type":"bool","value":true}]})"));
			Row->GetObjectField(TEXT("declaration"))->SetStringField(TEXT("namespace"), TEXT("Storm_") + Id);
			return Row;
		}

		FJson Child(const TCHAR* Leaf = TEXT("NPC_Child"))
		{
			const auto Row = Entry(Leaf, TEXT(R"({"kind":"instance","overrides":[{"name":"Power","type":"float","value":4}]})"));
			Row->GetObjectField(TEXT("declaration"))->SetStringField(TEXT("parent"), Root + TEXT("NPC_Parent"));
			return Row;
		}

		FJson Effect(const TCHAR* Leaf = TEXT("NET_Effect"))
		{
			return Entry(Leaf, TEXT(R"({"kind":"effectType","settings":[{"qualityMask":-1,"maxDistance":800}]})"));
		}

		static void Depends(const FJson& Item, const FJson& Dependency)
		{
			FRows Edges;
			Edges.Add(MakeShared<FJsonValueString>(Dependency->GetStringField(TEXT("asset"))));
			Item->SetArrayField(TEXT("dependsOn"), MoveTemp(Edges));
		}

		static FJson Request(std::initializer_list<FJson> Items)
		{
			const auto Json = MakeShared<FJsonObject>();
			FRows Rows;
			for (const auto& Item : Items) { Rows.Add(MakeShared<FJsonValueObject>(Item)); }
			Json->SetArrayField(TEXT("assets"), MoveTemp(Rows));
			return Json;
		}

		bool Run(const FJson& Req, const TCHAR* Action, const FString& ExpectedError = FString())
		{
			Result = MakeShared<FJsonObject>();
			Req->SetStringField(TEXT("action"), Action);
			FString Error;
			const bool bOK = RunAssetBatchAction(Req, Result, Error);
			const FRows* Reports = nullptr;
			if (Result->TryGetArrayField(TEXT("packages"), Reports))
			{
				for (const auto& Value : *Reports)
				{
					const auto EntryReport = Value->AsObject();
					if (EntryReport->GetBoolField(TEXT("saved")))
					{
						const FString Path = EntryReport->GetStringField(TEXT("asset"));
						if (Test.TestTrue(TEXT("Only allocated fixture targets saved"), EntryReport->GetBoolField(TEXT("allocated"))))
						{
							Created.Record(Path);
						}
					}
				}
			}
			if (!ExpectedError.IsEmpty())
			{
				return Test.TestFalse(TEXT("Invalid batch rejected"), bOK) &&
					Test.TestTrue(FString::Printf(TEXT("Expected '%s' in '%s'"), *ExpectedError, *Error), Error.Contains(ExpectedError));
			}
			if (!bOK) { Test.AddError(FString(Action) + TEXT(" failed: ") + Error); }
			return bOK;
		}

		void NoAllocation(const FJson& Item)
		{
			const FString Asset = Item->GetStringField(TEXT("asset"));
			Test.TestNull(TEXT("No package allocated: ") + Asset, FindPackage(nullptr, *Asset));
			Test.TestFalse(TEXT("No file created: ") + Asset, IFileManager::Get().FileExists(*FileFor(Asset)));
		}

		FJson Report(int32 Index) const
		{
			const auto& Reports = Result->GetArrayField(TEXT("packages"));
			if (!Reports.IsValidIndex(Index))
			{
				Test.AddError(TEXT("Missing per-package status."));
				return MakeShared<FJsonObject>();
			}
			return Reports[Index]->AsObject().ToSharedRef();
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXAssetBatchPreviewTest, "DreamFX.Native.AssetBatch.Preview",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXAssetBatchPreviewTest::RunTest(const FString&)
{
	using namespace UE::DreamFX::Editor::AssetBatchTests;
	FFixture FX(*this);
	const auto Parent = FX.Parent();
	const auto Child = FX.Child();
	const auto Effect = FX.Effect();
	const auto Request = FFixture::Request({Child, Effect, Parent});
	FFixture::Depends(Parent, Effect);
	FFixture::Depends(Child, Effect);
	if (!FX.Run(Request, TEXT("previewAssetBatch"))) { return false; }
	TArray<FString> Order;
	if (!TestTrue(TEXT("Dependency order reported"), FX.Result->TryGetStringArrayField(TEXT("order"), Order)) ||
		!TestEqual(TEXT("One entry per asset"), Order.Num(), 3)) { return false; }
	TestEqual(TEXT("Explicit prerequisite first"), Order[0], Effect->GetStringField(TEXT("asset")));
	TestEqual(TEXT("New parent second"), Order[1], Parent->GetStringField(TEXT("asset")));
	TestEqual(TEXT("Instance last"), Order[2], Child->GetStringField(TEXT("asset")));
	const auto Snapshot = FX.Report(0)->GetObjectField(TEXT("after"));
	TestTrue(TEXT("Projected parent marked as pending"), Snapshot->GetObjectField(TEXT("parentFacts"))->GetBoolField(TEXT("pending")));
	const auto& Effective = Snapshot->GetArrayField(TEXT("effective"));
	if (!TestEqual(TEXT("Complete effective values"), Effective.Num(), 2)) { return false; }
	TestTrue(TEXT("Equal value explicitly overridden"), Effective[0]->AsObject()->GetBoolField(TEXT("overridden")));
	TestFalse(TEXT("Enabled inherited"), Effective[1]->AsObject()->GetBoolField(TEXT("overridden")));
	const FString Review = FX.Result->GetStringField(TEXT("reviewId"));
	if (!FX.Run(Request, TEXT("previewAssetBatch"))) { return false; }
	TestEqual(TEXT("Review stable across previews"), FX.Result->GetStringField(TEXT("reviewId")), Review);
	FFixture::Depends(Effect, Child);
	const FString Cycle = Order[2] + TEXT(" -> ") + Order[0] + TEXT(" -> ") + Order[2];
	FX.Run(Request, TEXT("previewAssetBatch"), Cycle);
	TestFalse(TEXT("No cycle review"), FX.Result->HasField(TEXT("reviewId")));
	Effect->RemoveField(TEXT("dependsOn"));
	Child->RemoveField(TEXT("dependsOn"));
	FFixture::Depends(Effect, Child);
	FX.Run(Request, TEXT("previewAssetBatch"), Order[2] + TEXT(" -> ") + Order[1] + TEXT(" -> ") + Order[0] + TEXT(" -> ") + Order[2]);
	Effect->RemoveField(TEXT("dependsOn"));
	FX.Run(FFixture::Request({Parent, Effect, FX.Effect(TEXT("net_effect"))}), TEXT("previewAssetBatch"), TEXT("unique target"));
	FX.Run(FFixture::Request({Parent, Effect, FX.Parent(TEXT("NPC_Second"))}), TEXT("previewAssetBatch"), TEXT("Duplicate namespace"));
	Child->GetObjectField(TEXT("declaration"))->GetArrayField(TEXT("overrides"))[0]->AsObject()->SetStringField(TEXT("type"), TEXT("int"));
	FX.Run(Request, TEXT("previewAssetBatch"), TEXT("Incompatible parameter"));
	TestEqual(TEXT("Invalid child marked"), FX.Report(0)->GetStringField(TEXT("status")), FString(TEXT("failed")));
	TestEqual(TEXT("Earlier valid package still ready"), FX.Report(2)->GetStringField(TEXT("status")), FString(TEXT("ready")));
	FX.NoAllocation(Effect);
	FX.NoAllocation(Parent);
	FX.NoAllocation(Child);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXAssetBatchCreateTest, "DreamFX.Native.AssetBatch.Create",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXAssetBatchCreateTest::RunTest(const FString&)
{
	using namespace UE::DreamFX::Editor::AssetBatchTests;
	FFixture FX(*this);
	const auto Parent = FX.Parent();
	const auto Child = FX.Child();
	const auto Effect = FX.Effect();
	FFixture::Depends(Effect, Child);
	const auto Request = FFixture::Request({Effect, Child, Parent});
	FX.Run(Request, TEXT("createAssetBatch"), TEXT("reviewId"));
	if (!FX.Approve(Request)) { return false; }
	const auto Limit = Effect->GetObjectField(TEXT("declaration"))->GetArrayField(TEXT("settings"))[0]->AsObject();
	Limit->SetNumberField(TEXT("maxDistance"), 900);
	FX.Run(Request, TEXT("createAssetBatch"), TEXT("stale"));
	const auto Override = Child->GetObjectField(TEXT("declaration"))->GetArrayField(TEXT("overrides"))[0]->AsObject();
	Override->SetStringField(TEXT("type"), TEXT("int"));
	FX.Run(Request, TEXT("createAssetBatch"), TEXT("Incompatible"));
	TestFalse(TEXT("All targets checked before saving"), FX.Result->GetBoolField(TEXT("preflightPassed")));
	FX.NoAllocation(Parent);
	FX.NoAllocation(Child);
	FX.NoAllocation(Effect);
	Override->SetStringField(TEXT("type"), TEXT("float"));
	TArray<FString> Saved;
	const FDelegateHandle Listener = UPackage::PackageSavedWithContextEvent.AddLambda(
		[&](const FString&, UPackage* Package, FObjectPostSaveContext)
		{
			if (Package && Package->GetName().StartsWith(FX.Root)) { Saved.Add(Package->GetName()); }
		});
	ON_SCOPE_EXIT { UPackage::PackageSavedWithContextEvent.Remove(Listener); };
	if (!FX.Approve(Request) || !FX.Run(Request, TEXT("createAssetBatch"))) { return false; }
	TestEqual(TEXT("All three saved"), int32(FX.Result->GetNumberField(TEXT("savedCount"))), 3);
	if (!TestEqual(TEXT("Three native package save events"), Saved.Num(), 3)) { return false; }
	TestEqual(TEXT("Pending dependency bound to exact parent bytes"), FX.Report(1)->GetStringField(TEXT("boundParentHash")),
		FX.Report(2)->GetStringField(TEXT("fileHash")));
	TestEqual(TEXT("Parent saved first"), Saved[0], Parent->GetStringField(TEXT("asset")));
	TestEqual(TEXT("Child saved second"), Saved[1], Child->GetStringField(TEXT("asset")));
	TestEqual(TEXT("Explicit ordering honored"), Saved[2], Effect->GetStringField(TEXT("asset")));
	if (!FX.Created.Unload({Saved[2], Saved[1], Saved[0]})) { return false; }
	// Read the instance first so Niagara resolves the on-disk collection reference itself.
	for (const auto& Path : {Saved[1], Saved[0], Saved[2]})
	{
		const auto Read = MakeShared<FJsonObject>();
		Read->SetStringField(TEXT("action"), TEXT("readSupport"));
		Read->SetStringField(TEXT("asset"), Path);
		const auto Reloaded = MakeShared<FJsonObject>();
		FString Error;
		if (!UE::DreamFX::Editor::RunSupportAction(Read, Reloaded, Error))
		{
			AddError(TEXT("Batch reload failed: ") + Path + TEXT(" / ") + Error);
			return false;
		}
		TestTrue(TEXT("Reloaded batch asset has no gaps"), Reloaded->GetArrayField(TEXT("gaps")).IsEmpty());
	}
	auto* Instance = FindObject<UNiagaraParameterCollectionInstance>(nullptr, *(Saved[1] + TEXT(".NPC_Child")));
	if (!TestNotNull(TEXT("Bound instance"), Instance) || !TestNotNull(TEXT("Real collection"), Instance->GetParent())) { return false; }
	TestEqual(TEXT("Bound parent path"), Instance->GetParent()->GetOutermost()->GetName(), Saved[0]);
	const FNiagaraVariable Power(FNiagaraTypeDefinition::GetFloatDef(), Instance->GetParent()->ParameterNameFromFriendlyString(TEXT("Power")));
	TestTrue(TEXT("Same-value override is explicit"), Instance->OverridesParameter(Power));
	TestTrue(TEXT("Unspecified value inherited"), Instance->GetBoolParameter(TEXT("Enabled")));
	FX.Run(Request, TEXT("createAssetBatch"), TEXT("Occupied"));
	TestEqual(TEXT("No replay of earlier saves"), Saved.Num(), 3);
	TestEqual(TEXT("Zero packages overwritten"), int32(FX.Result->GetNumberField(TEXT("savedCount"))), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXAssetBatchNamespaceTest, "DreamFX.Native.AssetBatch.NamespaceReservations",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXAssetBatchNamespaceTest::RunTest(const FString&)
{
	using namespace UE::DreamFX::Editor::AssetBatchTests;
	FFixture FX(*this);
	const auto Original = FX.Parent();
	const auto Existing = FFixture::Request({Original});
	const auto First = FX.Effect();
	const auto Candidate = FX.Parent(TEXT("NPC_Second"));
	const auto Renamed = FX.Parent(TEXT("NPC_Second"));
	const FString Pending = TEXT("Wind_") + FX.Id;
	Renamed->GetObjectField(TEXT("declaration"))->SetStringField(TEXT("namespace"), Pending);
	const auto OldName = FFixture::Request({First, Candidate});
	const auto NewName = FFixture::Request({First, Renamed});
	if (!FX.Approve(OldName) || !FX.Approve(Existing) || !FX.Run(Existing, TEXT("createAssetBatch")) || !FX.Approve(NewName)) { return false; }

	if (!FX.Created.CheckPendingRename(Original->GetStringField(TEXT("asset")), FName(*Pending), [&]()
	{
		for (const auto& Req : {OldName, NewName})
		{
			FX.Run(Req, TEXT("previewAssetBatch"), TEXT("Namespace already used"));
			TestFalse(TEXT("No batch approval on namespace conflict"), FX.Result->HasField(TEXT("reviewId")));
			FX.Run(Req, TEXT("createAssetBatch"), TEXT("Namespace already used"));
			TestEqual(TEXT("No save before conflict"), int32(FX.Result->GetNumberField(TEXT("savedCount"))), 0);
			TestEqual(TEXT("Conflict belongs to collection"), FX.Report(1)->GetStringField(TEXT("status")), FString(TEXT("failed")));
			FX.NoAllocation(First);
			FX.NoAllocation(Candidate);
		}
	})) { return false; }
	FX.Run(OldName, TEXT("previewAssetBatch"), TEXT("Namespace already used"));
	if (!FX.Approve(NewName) || !FX.Run(NewName, TEXT("createAssetBatch"))) { return false; }
	TestEqual(TEXT("Released namespace can be used after discard"), int32(FX.Result->GetNumberField(TEXT("savedCount"))), 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXAssetBatchStopTest, "DreamFX.Native.AssetBatch.StopAndRecover",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXAssetBatchStopTest::RunTest(const FString&)
{
	using namespace UE::DreamFX::Editor::AssetBatchTests;
	FFixture FX(*this);
	const auto ParentRequest = FFixture::Request({FX.Parent()});
	if (!FX.Approve(ParentRequest) || !FX.Run(ParentRequest, TEXT("createAssetBatch"))) { return false; }
	const FString ParentPath = FX.Root + TEXT("NPC_Parent");
	auto* Parent = FindObject<UNiagaraParameterCollection>(nullptr, *(ParentPath + TEXT(".NPC_Parent")));
	if (!TestNotNull(TEXT("Existing reference-only parent"), Parent)) { return false; }
	const FString File = FFixture::FileFor(ParentPath);
	const auto ParentHash = FMD5Hash::HashFile(*File);
	const auto First = FX.Effect(TEXT("NET_First"));
	const auto Child = FX.Child();
	const auto Last = FX.Effect(TEXT("NET_Last"));
	const auto Request = FFixture::Request({First, Child, Last});
	if (!FX.Approve(Request)) { return false; }
	// Simulate a native in-memory edit that missed its dirty flag. Even an overridden
	// default participates in the review and must block the first save.
	Parent->GetDefaultInstance()->SetFloatParameter(TEXT("Power"), 5.f);
	FX.Run(Request, TEXT("createAssetBatch"), TEXT("stale"));
	FX.NoAllocation(First);
	Parent->GetDefaultInstance()->SetFloatParameter(TEXT("Power"), 4.f);
	if (!FX.Approve(Request)) { return false; }
	{
		// A real save callback introduces an unsaved edit between two package commits.
		const FDelegateHandle Listener = UPackage::PackageSavedWithContextEvent.AddLambda(
			[&](const FString&, UPackage* Package, FObjectPostSaveContext)
			{
				if (Package && Package->GetName() == First->GetStringField(TEXT("asset")))
				{
					Parent->GetDefaultInstance()->SetFloatParameter(TEXT("Power"), 9.f);
					Parent->GetOutermost()->SetDirtyFlag(true);
				}
			});
		ON_SCOPE_EXIT { UPackage::PackageSavedWithContextEvent.Remove(Listener); };
		FX.Run(Request, TEXT("createAssetBatch"), TEXT("unsaved"));
	}
	TestEqual(TEXT("Only first committed"), int32(FX.Result->GetNumberField(TEXT("savedCount"))), 1);
	TestEqual(TEXT("Stopped at instance"), FX.Result->GetStringField(TEXT("stoppedAt")), Child->GetStringField(TEXT("asset")));
	TestEqual(TEXT("First saved"), FX.Report(0)->GetStringField(TEXT("status")), FString(TEXT("saved")));
	TestEqual(TEXT("Child failed"), FX.Report(1)->GetStringField(TEXT("status")), FString(TEXT("failed")));
	TestEqual(TEXT("Unrelated later target skipped"), FX.Report(2)->GetStringField(TEXT("status")), FString(TEXT("skipped")));
	TestTrue(TEXT("Unsaved edit retained"), Parent->GetOutermost()->IsDirty());
	TestEqual(TEXT("No rollback of external edits"), Parent->GetDefaultInstance()->GetFloatParameter(TEXT("Power")), 9.f);
	FX.NoAllocation(Child);
	FX.NoAllocation(Last);
	// Undo only this fixture's injected change, then approve the remaining targets separately.
	Parent->GetDefaultInstance()->SetFloatParameter(TEXT("Power"), 4.f);
	Parent->GetOutermost()->SetDirtyFlag(false);
	const auto Remaining = FFixture::Request({Child, Last});
	if (!FX.Approve(Remaining) || !FX.Run(Remaining, TEXT("createAssetBatch"))) { return false; }
	TestEqual(TEXT("Two remaining packages saved"), int32(FX.Result->GetNumberField(TEXT("savedCount"))), 2);
	TestTrue(TEXT("Existing parent bytes unchanged"), ParentHash.IsValid() && ParentHash == FMD5Hash::HashFile(*File));
	return true;
}
#endif
