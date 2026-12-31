#include "Misc/AutomationTest.h"
#include "Misc/EngineVersionComparison.h"

#if WITH_AUTOMATION_TESTS && !UE_VERSION_OLDER_THAN(5, 8, 0)
#include "Native/DreamFXSupport.h"
#include "Dom/JsonObject.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/SecureHash.h"
#include "NiagaraComponent.h"
#include "NiagaraEffectType.h"
#include "NiagaraSystem.h"
#include "NiagaraWorldManager.h"
#include "PackageTools.h"
#include "PreviewScene.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::SupportTests
{
	using FJson = TSharedRef<FJsonObject>;

	struct FFixture
	{
		FAutomationTestBase& Test;
		const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString Root = TEXT("/Game/DreamFXAutomation/Support/") + Id + TEXT("/");
		TArray<FString> Files;
		FJson Result = MakeShared<FJsonObject>();

		explicit FFixture(FAutomationTestBase& InTest) : Test(InTest) {}

		~FFixture()
		{
			for (const FString& File : Files)
			{
				Test.TestTrue(TEXT("Removed the isolated fixture asset"), IFileManager::Get().Delete(*File, true, false, true));
			}
		}

		static FString FileFor(const FString& Asset)
		{
			return FPackageName::LongPackageNameToFilename(Asset, FPackageName::GetAssetPackageExtension());
		}

		static FString ObjectPath(const FString& Asset)
		{
			return Asset + TEXT(".") + FPackageName::GetLongPackageAssetName(Asset);
		}

		FJson Request(const FString& Path, const FString& Text)
		{
			FJson RequestObject = MakeShared<FJsonObject>();
			RequestObject->SetStringField(TEXT("asset"), Path);
			TSharedPtr<FJsonObject> Declaration;
			if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Declaration))
			{
				Test.AddError(TEXT("Invalid fixture: ") + Text);
			}
			else { RequestObject->SetObjectField(TEXT("declaration"), Declaration); }
			return RequestObject;
		}

		bool Run(const FJson& RequestObject, const TCHAR* Action, const TCHAR* ExpectedError = nullptr)
		{
			RequestObject->SetStringField(TEXT("action"), Action);
			Result = MakeShared<FJsonObject>();
			FString Error;
			const bool bOK = RunSupportAction(RequestObject, Result, Error);
			if (ExpectedError)
			{
				return Test.TestFalse(TEXT("Rejected invalid request"), bOK) &&
					Test.TestTrue(FString::Printf(TEXT("Expected '%s' in '%s'"), ExpectedError, *Error), Error.Contains(ExpectedError));
			}
			if (!bOK) { Test.AddError(FString(Action) + TEXT(" failed: ") + Error); }
			return bOK;
		}

		bool Preview(const FJson& Req)
		{
			if (!Run(Req, TEXT("previewSupport")) || !Test.TestTrue(TEXT("Creation permitted"), Result->GetBoolField(TEXT("canCreate")))) { return false; }
			const FString Asset = Req->GetStringField(TEXT("asset"));
			Req->SetStringField(TEXT("reviewId"), Result->GetStringField(TEXT("reviewId")));
			return Test.TestNull(TEXT("Preview creates no package"), FindPackage(nullptr, *Asset)) &&
				Test.TestFalse(TEXT("Preview writes no file"), IFileManager::Get().FileExists(*FileFor(Asset)));
		}

		bool Create(const FJson& Req)
		{
			if (!Preview(Req) || !Run(Req, TEXT("createSupport"))) { return false; }
			const FString Asset = Req->GetStringField(TEXT("asset"));
			if (!Test.TestTrue(TEXT("Saved a new isolated package"), Asset.StartsWith(Root) && Result->GetBoolField(TEXT("saved")))) { return false; }
			Files.Add(FileFor(Asset));
			return Test.TestTrue(TEXT("Asset persisted"), IFileManager::Get().FileSize(*Files.Last()) > 0);
		}

		bool Unload(std::initializer_list<FString> Assets)
		{
			TArray<UPackage*> Packages;
			for (const FString& Path : Assets)
			{
				UPackage* Package = FindPackage(nullptr, *Path);
				if (!Test.TestNotNull(TEXT("Loaded package"), Package) || !Test.TestFalse(TEXT("No hidden edits"), Package->IsDirty())) { return false; }
				Packages.Add(Package);
			}
			FText Error;
			UPackageTools::UnloadPackages(Packages, Error);
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			for (const FString& Path : Assets)
			{
				if (!Test.TestNull(TEXT("Unloaded asset before reload: ") + Error.ToString(), FindObject<UObject>(nullptr, *ObjectPath(Path)))) { return false; }
			}
			return true;
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXSupportEffectTest, "DreamFX.Native.Support.EffectType",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXSupportEffectTest::RunTest(const FString&)
{
	using namespace UE::DreamFX::Editor::SupportTests;
	FFixture FX(*this);
	const FString Path = FX.Root + TEXT("NET_Test");
	const auto Req = FX.Request(Path, TEXT(R"({"kind":"effectType","frequency":"High","allowLocalPlayers":true,
		"settings":[{"qualityMask":-1,"maxDistance":500,"maxInstances":80,"maxSystemInstances":42,"maxGlobalBudgetUsage":10000}]})"));
	FX.Run(Req, TEXT("createSupport"), TEXT("reviewId"));
	FX.Run(FX.Request(Path, TEXT(R"({"kind":"effectType","settings":[]})")), TEXT("previewSupport"), TEXT("settings"));
	FX.Run(FX.Request(Path, TEXT(R"({"kind":"effectType","settings":[{"qualityMask":1,"maxInstances":1.5}]})")),
		TEXT("previewSupport"), TEXT("maxInstances"));
	FX.Run(FX.Request(Path, TEXT(R"({"kind":"effectType","settings":[{"qualityMask":1,"maxDistance":9,"controller":"x"}]})")),
		TEXT("previewSupport"), TEXT("controller"));
	if (!FX.Preview(Req)) { return false; }
	Req->GetObjectField(TEXT("declaration"))->SetStringField(TEXT("frequency"), TEXT("Low"));
	FX.Run(Req, TEXT("createSupport"), TEXT("stale"));
	Req->GetObjectField(TEXT("declaration"))->SetStringField(TEXT("frequency"), TEXT("High"));
	if (!FX.Create(Req) || !FX.Unload({Path})) { return false; }

	const auto Hash = FMD5Hash::HashFile(*FFixture::FileFor(Path));
	if (!FX.Run(Req, TEXT("readSupport"))) { return false; }
	TestTrue(TEXT("No export gaps"), FX.Result->GetArrayField(TEXT("gaps")).IsEmpty());
	auto* Type = FindObject<UNiagaraEffectType>(nullptr, *FFixture::ObjectPath(Path));
	if (!TestNotNull(TEXT("Reloaded effect type"), Type)) { return false; }
	TestTrue(TEXT("Non-default frequency"), Type->UpdateFrequency == ENiagaraScalabilityUpdateFrequency::High);
	TestTrue(TEXT("Local player policy"), Type->bAllowCullingForLocalPlayers);
	const auto& Active = Type->GetActiveSystemScalabilitySettings();
	TestTrue(TEXT("Instance limits"), Active.bCullMaxInstanceCount && Active.MaxInstances == 80 &&
		Active.bCullPerSystemMaxInstanceCount && Active.MaxSystemInstances == 42);
	TestTrue(TEXT("Budget limit"), Active.BudgetScaling.bCullByGlobalBudget && Active.BudgetScaling.MaxGlobalBudgetUsage == 10000.f);
	FX.Run(Req, TEXT("createSupport"), TEXT("overwrite"));
	Req->GetObjectField(TEXT("declaration"))->SetStringField(TEXT("frequency"), TEXT("Medium"));
	if (!FX.Run(Req, TEXT("previewSupport"))) { return false; }
	TestFalse(TEXT("No review token on an occupied target"), FX.Result->HasField(TEXT("reviewId")));
	TestTrue(TEXT("Occupied target shows the difference"), FX.Result->GetBoolField(TEXT("changed")) && !FX.Result->GetBoolField(TEXT("canCreate")));
	TestFalse(TEXT("Original clean"), Type->GetOutermost()->IsDirty());
	TestTrue(TEXT("Original file unchanged"), Hash.IsValid() && Hash == FMD5Hash::HashFile(*FFixture::FileFor(Path)));

	FPreviewScene Preview(FPreviewScene::ConstructionValues().SetTransactional(false));
	FNiagaraWorldManager* Manager = FNiagaraWorldManager::Get(Preview.GetWorld());
	if (!TestNotNull(TEXT("Niagara preview world"), Manager)) { return false; }
	for (int32 Index = 0; Index < 2; ++Index)
	{
		auto* System = NewObject<UNiagaraSystem>(GetTransientPackage());
		System->SetEffectType(Type);
		auto* Component = NewObject<UNiagaraComponent>(Preview.GetWorld());
		TestTrue(TEXT("Shared type"), System->GetEffectType() == Type);
		TestEqual(TEXT("Resolved distance"), System->GetScalabilitySettings().MaxDistance, 500.f);
		for (float Distance : { 499.f, 500.f, 501.f })
		{
			Component->SetPreviewLODDistance(true, Distance, 500.f);
			TestEqual(FString::Printf(TEXT("System %d at %.0f cm"), Index, Distance), Manager->ShouldPreCull(System, Component), Distance > 500.f);
		}
	}
	return true;
}
#endif
