#include "Misc/AutomationTest.h"
#include "Misc/EngineVersionComparison.h"

#if WITH_AUTOMATION_TESTS && !UE_VERSION_OLDER_THAN(5, 8, 0)
#include "Native/DreamFXSupport.h"
#include "DreamFXSupportTestPackages.h"
#include "Dom/JsonObject.h"
#include "DeviceProfiles/DeviceProfile.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/SecureHash.h"
#include "NiagaraComponent.h"
#include "NiagaraEffectType.h"
#include "NiagaraFunctionLibrary.h"
#include "NiagaraParameterCollection.h"
#include "NiagaraSystem.h"
#include "NiagaraWorldManager.h"
#include "PreviewScene.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UnrealType.h"

namespace UE::DreamFX::Editor::SupportTests
{
	using FJson = TSharedRef<FJsonObject>;

	struct FFixture
	{
		FAutomationTestBase& Test;
		const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString Root = TEXT("/Game/DreamFXAutomation/Support/") + Id + TEXT("/");
		FCreatedPackages Created;
		FJson Result = MakeShared<FJsonObject>();

		explicit FFixture(FAutomationTestBase& InTest) : Test(InTest), Created(InTest, Root) {}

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
			return Created.Record(Asset);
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
		"settings":[{"qualityMask":0,"maxDistance":500,"maxInstances":80,"maxSystemInstances":42,"maxGlobalBudgetUsage":10000}]})"));
	// No quality level is enabled by the base mask. The device profile must actually
	// activate this row after reload for the far-distance cull assertion to pass.
	const auto* Profile = UDeviceProfileManager::Get().GetActiveProfile();
	if (!TestNotNull(TEXT("Active device profile"), Profile)) { return false; }
	const int32 Quality = FNiagaraPlatformSet::GetQualityLevel();
	if (!TestTrue(TEXT("Active quality index"), Quality >= 0 && Quality < 31)) { return false; }
	const int32 Mask = FNiagaraPlatformSet::CreateQualityLevelMask(Quality);
	const FName ProfileName = Profile->GetFName();
	const auto Entry = MakeShared<FJsonObject>();
	Entry->SetStringField(TEXT("name"), ProfileName.ToString());
	Entry->SetNumberField(TEXT("setMask"), Mask);
	Entry->SetNumberField(TEXT("enabledMask"), Mask);
	TArray<TSharedPtr<FJsonValue>> Profiles;
	Profiles.Add(MakeShared<FJsonValueObject>(Entry));
	Req->GetObjectField(TEXT("declaration"))->GetArrayField(TEXT("settings"))[0]->AsObject()->SetArrayField(TEXT("profiles"), Profiles);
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
	if (!FX.Create(Req) || !FX.Created.Unload({Path})) { return false; }

	const auto Hash = FMD5Hash::HashFile(*FFixture::FileFor(Path));
	if (!FX.Run(Req, TEXT("readSupport"))) { return false; }
	TestTrue(TEXT("No export gaps"), FX.Result->GetArrayField(TEXT("gaps")).IsEmpty());
	auto* Type = FindObject<UNiagaraEffectType>(nullptr, *FFixture::ObjectPath(Path));
	if (!TestNotNull(TEXT("Reloaded effect type"), Type)) { return false; }
	TestTrue(TEXT("Non-default frequency"), Type->UpdateFrequency == ENiagaraScalabilityUpdateFrequency::High);
	TestTrue(TEXT("Local player policy"), Type->bAllowCullingForLocalPlayers);
	const auto& Active = Type->GetActiveSystemScalabilitySettings();
	TestEqual(TEXT("Base mask remains disabled"), Active.Platforms.QualityLevelMask, 0);
	if (!TestEqual(TEXT("One profile override"), Active.Platforms.DeviceProfileStates.Num(), 1)) { return false; }
	const auto& State = Active.Platforms.DeviceProfileStates[0];
	TestTrue(TEXT("Explicit device and quality"), State.ProfileName == ProfileName && State.SetQualityLevelMask == uint32(Mask) &&
		State.QualityLevelMask == uint32(Mask));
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXSupportCollectionTest, "DreamFX.Native.Support.Collection",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXSupportCollectionTest::RunTest(const FString&)
{
	using namespace UE::DreamFX::Editor::SupportTests;
	FFixture FX(*this);
	const FString Path = FX.Root + TEXT("NPC_Test");
	const FString Namespace = TEXT("Weather_") + FX.Id;
	const auto Req = FX.Request(Path, TEXT(R"({"kind":"collection","parameters":[
		{"name":"Wind","type":"vec3","value":[0.25,1,-10]},
		{"name":"Power","type":"float","value":2.5},
		{"name":"Count","type":"int","value":-3},
		{"name":"Enabled","type":"bool","value":true},
		{"name":"Tint","type":"color","value":[1,0.5,0,1]},
		{"name":"Axis","type":"vec2","value":[1,2]},
		{"name":"Weights","type":"vec4","value":[1,2,3,4]},
		{"name":"Rotation","type":"quat","value":[0,0,0,1]}]})"));
	Req->GetObjectField(TEXT("declaration"))->SetStringField(TEXT("namespace"), Namespace);
	FX.Run(FX.Request(Path, TEXT(R"({"kind":"collection","namespace":"FX","parameters":[]})")), TEXT("previewSupport"), TEXT("non-empty"));
	FX.Run(FX.Request(Path, TEXT(R"({"kind":"collection","namespace":"FX","parameters":[
		{"name":"Power","type":"float","value":0},{"name":"power","type":"int","value":1}]})")), TEXT("previewSupport"), TEXT("duplicate"));
	FX.Run(FX.Request(Path, TEXT(R"({"kind":"collection","namespace":"FX","parameters":[
		{"name":"Wind","type":"vec3","value":[0,1]}]})")), TEXT("previewSupport"), TEXT("Invalid vec3"));
	if (!FX.Create(Req)) { return false; }
	Req->SetStringField(TEXT("asset"), FX.Root + TEXT("NPC_Duplicate"));
	FX.Run(Req, TEXT("previewSupport"), TEXT("Namespace already used"));
	Req->SetStringField(TEXT("asset"), Path);
	if (!FX.Created.Unload({Path}) || !FX.Run(Req, TEXT("readSupport"))) { return false; }
	auto* Parent = FindObject<UNiagaraParameterCollection>(nullptr, *FFixture::ObjectPath(Path));
	if (!TestNotNull(TEXT("Reloaded collection"), Parent)) { return false; }
	TestTrue(TEXT("All types read back"), FX.Result->GetArrayField(TEXT("gaps")).IsEmpty());
	TestEqual(TEXT("Native parameter count"), Parent->GetParameters().Num(), 8);
	TestEqual(TEXT("Reloaded prefix"), Parent->GetFullNamespaceName().ToString(), TEXT("NPC.") + Namespace + TEXT("."));
	if (!FX.Run(Req, TEXT("previewSupport"))) { return false; }
	TestFalse(TEXT("Reloaded declaration stable"), FX.Result->GetBoolField(TEXT("changed")));
	FPreviewScene Preview(FPreviewScene::ConstructionValues().SetTransactional(false));
	if (!TestNotNull(TEXT("Niagara manager"), FNiagaraWorldManager::Get(Preview.GetWorld()))) { return false; }
	auto* WorldInstance = UNiagaraFunctionLibrary::GetNiagaraParameterCollection(Preview.GetWorld(), Parent);
	if (!TestNotNull(TEXT("World collection instance"), WorldInstance)) { return false; }
	TestEqual(TEXT("Float value"), WorldInstance->GetFloatParameter(TEXT("Power")), 2.5f);
	TestEqual(TEXT("Int value"), WorldInstance->GetIntParameter(TEXT("Count")), -3);
	TestTrue(TEXT("Bool value"), WorldInstance->GetBoolParameter(TEXT("Enabled")));
	TestTrue(TEXT("World wind"), WorldInstance->GetVectorParameter(TEXT("Wind")).Equals(FVector(0.25, 1, -10)));
	TestTrue(TEXT("World tint"), WorldInstance->GetColorParameter(TEXT("Tint")).Equals(FLinearColor(1, 0.5f, 0, 1)));
	TestTrue(TEXT("World rotation"), WorldInstance->GetQuatParameter(TEXT("Rotation")).Equals(FQuat::Identity));
	TestFalse(TEXT("World reads do not dirty the asset"), Parent->GetOutermost()->IsDirty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXSupportNamespaceTest, "DreamFX.Native.Support.NamespaceReservations",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXSupportNamespaceTest::RunTest(const FString&)
{
	using namespace UE::DreamFX::Editor::SupportTests;
	FFixture FX(*this);
	const FString OriginalPath = FX.Root + TEXT("NPC_Original");
	const FString CandidatePath = FX.Root + TEXT("NPC_Candidate");
	const FString Saved = TEXT("Weather_") + FX.Id;
	const FString Pending = TEXT("Wind_") + FX.Id;
	const auto CollectionRequest = [&](const FString& Path, const FString& Namespace)
	{
		const auto Req = FX.Request(Path, TEXT(R"({"kind":"collection","parameters":[{"name":"Speed","type":"float","value":7}]})"));
		Req->GetObjectField(TEXT("declaration"))->SetStringField(TEXT("namespace"), Namespace);
		return Req;
	};
	const auto OldName = CollectionRequest(CandidatePath, Saved);
	const auto NewName = CollectionRequest(CandidatePath, Pending);
	// Both requests have genuine earlier approvals. Creation must repeat the namespace check.
	if (!FX.Preview(OldName) || !FX.Create(CollectionRequest(OriginalPath, Saved)) || !FX.Preview(NewName)) { return false; }
	if (!FX.Created.CheckPendingRename(OriginalPath, FName(*Pending), [&]()
	{
		for (const auto& Req : {OldName, NewName})
		{
			FX.Run(Req, TEXT("previewSupport"), TEXT("Namespace already used"));
			FX.Run(Req, TEXT("createSupport"), TEXT("Namespace already used"));
		}
		TestNull(TEXT("Rejected rename conflicts allocate nothing"), FindPackage(nullptr, *CandidatePath));
		TestFalse(TEXT("Rejected rename conflicts save nothing"), IFileManager::Get().FileExists(*FFixture::FileFor(CandidatePath)));
	})) { return false; }
	FX.Run(OldName, TEXT("previewSupport"), TEXT("Namespace already used"));
	return FX.Create(NewName);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXSupportInstanceTest, "DreamFX.Native.Support.Instance",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXSupportInstanceTest::RunTest(const FString&)
{
	using namespace UE::DreamFX::Editor::SupportTests;
	FFixture FX(*this);
	const FString ParentPath = FX.Root + TEXT("NPC_Default");
	const FString Path = FX.Root + TEXT("NPC_Override");
	const FString ResetPath = FX.Root + TEXT("NPC_Reset");
	const auto ParentRequest = FX.Request(ParentPath, TEXT(R"({"kind":"collection","parameters":[
		{"name":"Power","type":"float","value":5},{"name":"Flow","type":"float","value":6}]})"));
	ParentRequest->GetObjectField(TEXT("declaration"))->SetStringField(TEXT("namespace"), TEXT("Stream_") + FX.Id);
	const auto Req = FX.Request(Path, TEXT(R"({"kind":"instance","overrides":[{"name":"Power","type":"float","value":5}]})"));
	const auto Declaration = Req->GetObjectField(TEXT("declaration"));
	Declaration->SetStringField(TEXT("parent"), Path);
	FX.Run(Req, TEXT("previewSupport"), TEXT("cycle"));
	Declaration->SetStringField(TEXT("parent"), ParentPath);
	FX.Run(Req, TEXT("previewSupport"), TEXT("Missing"));
	TestNull(TEXT("No empty package on failed dependency"), FindPackage(nullptr, *Path));
	if (!FX.Create(ParentRequest)) { return false; }
	const auto Bad = FX.Request(Path, TEXT(R"({"kind":"instance","overrides":[{"name":"Flow","type":"int","value":11}]})"));
	Bad->GetObjectField(TEXT("declaration"))->SetStringField(TEXT("parent"), ParentPath);
	FX.Run(Bad, TEXT("previewSupport"), TEXT("incompatible"));
	const FString File = FFixture::FileFor(ParentPath);
	const auto ParentHash = FMD5Hash::HashFile(*File);
	if (!FX.Create(Req)) { return false; }
	TestTrue(TEXT("Instance creation preserved parent file"), ParentHash.IsValid() && ParentHash == FMD5Hash::HashFile(*File));
	if (!FX.Created.Unload({Path, ParentPath}) || !FX.Run(Req, TEXT("readSupport"))) { return false; }
	TestTrue(TEXT("Reloaded without gaps"), FX.Result->GetArrayField(TEXT("gaps")).IsEmpty());
	auto* Parent = FindObject<UNiagaraParameterCollection>(nullptr, *FFixture::ObjectPath(ParentPath));
	auto* Instance = FindObject<UNiagaraParameterCollectionInstance>(nullptr, *FFixture::ObjectPath(Path));
	if (!TestNotNull(TEXT("Loaded parent"), Parent) || !TestNotNull(TEXT("Loaded instance"), Instance)) { return false; }
	TestTrue(TEXT("Correct dependency"), Instance->GetParent() == Parent);
	const FNiagaraVariable Power(FNiagaraTypeDefinition::GetFloatDef(), Parent->ParameterNameFromFriendlyString(TEXT("Power")));
	const FNiagaraVariable Flow(FNiagaraTypeDefinition::GetFloatDef(), Parent->ParameterNameFromFriendlyString(TEXT("Flow")));
	TestTrue(TEXT("Equal-value override retained"), Instance->OverridesParameter(Power));
	TestFalse(TEXT("Flow inherits"), Instance->OverridesParameter(Flow));

	const auto Reset = FX.Request(ResetPath, TEXT(R"({"kind":"instance","overrides":[]})"));
	Reset->GetObjectField(TEXT("declaration"))->SetStringField(TEXT("parent"), ParentPath);
	if (!FX.Preview(Reset)) { return false; }
	if (!FX.Created.Unchanged(ParentPath)) { return false; }
	// Simulate an author changing only the isolated fixture parent after review.
	Parent->GetDefaultInstance()->SetFloatParameter(TEXT("Power"), 10.f);
	Parent->GetDefaultInstance()->SetFloatParameter(TEXT("Flow"), 20.f);
	Parent->GetOutermost()->SetDirtyFlag(true);
	FX.Run(Reset, TEXT("createSupport"), TEXT("unsaved"));
	TestTrue(TEXT("Kept author's unsaved edit"), Parent->GetOutermost()->IsDirty());
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	Args.Error = GWarn;
	if (!TestTrue(TEXT("Author saves new defaults"), UPackage::SavePackage(Parent->GetOutermost(), Parent, *File, Args))) { return false; }
	if (!FX.Created.Record(ParentPath, /*bResave=*/true)) { return false; }
	FX.Run(Reset, TEXT("createSupport"), TEXT("stale"));
	TestNull(TEXT("Stale review allocates no package"), FindPackage(nullptr, *ResetPath));
	if (!FX.Create(Reset) || !FX.Created.Unload({Path, ResetPath, ParentPath})) { return false; }
	if (!FX.Run(Req, TEXT("readSupport")) || !FX.Run(Reset, TEXT("readSupport"))) { return false; }
	Instance = FindObject<UNiagaraParameterCollectionInstance>(nullptr, *FFixture::ObjectPath(Path));
	auto* Inherited = FindObject<UNiagaraParameterCollectionInstance>(nullptr, *FFixture::ObjectPath(ResetPath));
	if (!TestNotNull(TEXT("Override reloaded"), Instance) || !TestNotNull(TEXT("Reset reloaded"), Inherited)) { return false; }
	TestTrue(TEXT("Shared reloaded parent"), Instance->GetParent() == Inherited->GetParent());
	TestEqual(TEXT("Explicit value stayed fixed"), Instance->GetFloatParameter(TEXT("Power")), 5.f);
	TestEqual(TEXT("Inherited value followed parent"), Instance->GetFloatParameter(TEXT("Flow")), 20.f);
	TestEqual(TEXT("Reset followed the changed parent"), Inherited->GetFloatParameter(TEXT("Power")), 10.f);
	TestFalse(TEXT("Reset has no override bit"), Inherited->OverridesParameter(Power));

	auto* Component = NewObject<UNiagaraComponent>(GetTransientPackage());
	Component->SetParameterCollectionOverride(Instance);
	Component->SetParameterCollectionOverride(Inherited);
	const auto* Array = FindFProperty<FArrayProperty>(Component->GetClass(), TEXT("ParameterCollectionOverrides"));
	if (!TestNotNull(TEXT("Component override list"), Array)) { return false; }
	const auto* Inner = CastField<FObjectPropertyBase>(Array->Inner);
	FScriptArrayHelper Entries(Array, Array->ContainerPtrToValuePtr<void>(Component));
	if (!TestNotNull(TEXT("Component object entry"), Inner) || !TestEqual(TEXT("One override per parent"), Entries.Num(), 1)) { return false; }
	TestTrue(TEXT("Component consumed reset instance"), Inner->GetObjectPropertyValue(Entries.GetRawPtr(0)) == Inherited);
	Component->ClearParameterCollectionOverrides();
	TestEqual(TEXT("Component can clear overrides"), Entries.Num(), 0);

	FNiagaraParameterStore Consumer;
	Consumer.AddParameter(Power);
	Consumer.AddParameter(Flow);
	Instance->GetParameterStore().Bind(&Consumer);
	Instance->GetParameterStore().Tick();
	TestEqual(TEXT("Bound consumer gets explicit value"), Consumer.GetParameterValue<float>(Power), 5.f);
	TestEqual(TEXT("Bound consumer gets inherited value"), Consumer.GetParameterValue<float>(Flow), 20.f);
	Instance->GetParameterStore().Unbind(&Consumer);
	return true;
}
#endif
