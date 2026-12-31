#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "DynamicRHI.h"
#include "Generation/DreamFXModuleGenerator.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/EngineVersion.h"
#include "Misc/Parse.h"
#include "Native/DreamFXCapabilities.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXCapabilitiesTest, "DreamFX.Native.Capabilities",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXCapabilitiesTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const auto PackageState = []()
	{
		TMap<FName, bool> State;
		for (TObjectIterator<UPackage> It; It; ++It)
		{
			if (!It->HasAnyFlags(RF_Transient))
			{
				State.Add(It->GetFName(), It->IsDirty());
			}
		}
		return State;
	};
	const TMap<FName, bool> Before = PackageState();
	const TSharedRef<FJsonObject> Request = MakeShared<FJsonObject>();
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	FString Error;
	TestFalse(TEXT("Missing action rejected"), RunCapabilityAction(Request, Result, Error));
	Request->SetStringField(TEXT("action"), TEXT("build"));
	TestFalse(TEXT("Another action rejected"), RunCapabilityAction(Request, Result, Error));
	TestFalse(TEXT("Reason provided"), Error.IsEmpty());
	TestTrue(TEXT("No partial result"), Result->Values.IsEmpty());

	Request->SetStringField(TEXT("action"), TEXT("capabilities"));
	if (!TestTrue(TEXT("Valid request recovers"), RunCapabilityAction(Request, Result, Error)))
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("Error cleared"), Error.IsEmpty());
	TestTrue(TEXT("Package names and dirty flags unchanged"), Before.OrderIndependentCompareEqual(PackageState()));
	TestEqual(TEXT("Engine"), Result->GetStringField(TEXT("engineVersion")), FEngineVersion::Current().ToString());
	TestEqual(TEXT("Installation"), Result->GetBoolField(TEXT("installedEngine")), FApp::IsEngineInstalled());
	TestEqual(TEXT("Actual RHI"), Result->GetStringField(TEXT("rhi")), FString(GDynamicRHI ? GDynamicRHI->GetName() : TEXT("None")));
	TestEqual(TEXT("Adapter"), Result->GetStringField(TEXT("gpu")), GRHIAdapterName);
	TestEqual(TEXT("Render prerequisites"), Result->GetBoolField(TEXT("renderContext")),
		GDynamicRHI && !GUsingNullRHI && FApp::CanEverRender() && GIsClient
			&& (!IsRunningCommandlet() || IsAllowCommandletRendering()));
	TestEqual(TEXT("Enabled plugins"), Result->GetArrayField(TEXT("enabledPlugins")).Num(),
		IPluginManager::Get().GetEnabledPlugins().Num());
	TestEqual(TEXT("Content plugins"), Result->GetArrayField(TEXT("contentPlugins")).Num(),
		IPluginManager::Get().GetEnabledPluginsWithContent().Num());

	const TSharedPtr<FJsonObject> Backend = Result->GetObjectField(TEXT("backend"));
	const bool bDirect = DREAMFX_HAS_CUSTOMHLSL_WRITE && !FParse::Param(FCommandLine::Get(), TEXT("DreamFXForceReflectionBackend"));
	const bool bAvailable = FModuleGenerator::IsAvailable();
	TestEqual(TEXT("Graph generation"), Backend->GetStringField(TEXT("graph")),
		FString(!bAvailable ? TEXT("degraded") : bDirect ? TEXT("direct") : TEXT("reflection")));
	if (!bAvailable)
	{
		TestFalse(TEXT("Degraded path diagnosed"), Backend->GetStringField(TEXT("graphReason")).IsEmpty());
	}
	const TSharedPtr<FJsonObject> Calls = Backend->GetObjectField(TEXT("callShapes"));
	for (const TCHAR* Call : {TEXT("AddEmitter"), TEXT("AddModule"), TEXT("GetModuleTopology")})
	{
		TestTrue(Call, Calls->GetBoolField(Call));
	}
	if (DREAMFX_HAS_NIAGARA_FAST_EDIT)
	{
		TestTrue(TEXT("Batch clear"), Calls->GetBoolField(TEXT("ClearScriptStack")));
	}
	const TSharedPtr<FJsonObject> Fields = Result->GetObjectField(TEXT("reflection"));
	for (const TCHAR* Name : {TEXT("effectType"), TEXT("scratchScripts"), TEXT("customHlsl"), TEXT("defaultPins"), TEXT("events")})
	{
		TestEqual(Name, Fields->GetObjectField(Name)->GetStringField(TEXT("status")), FString(TEXT("match")));
	}
	TestEqual(TEXT("Exact hard reference"), Fields->GetObjectField(TEXT("effectType"))->GetStringField(TEXT("actual")),
		FString(TEXT("object:/Script/Niagara.NiagaraEffectType")));
	const TSharedPtr<FJsonObject> Validation = Result->GetObjectField(TEXT("validation"));
	for (const TCHAR* Stage : {TEXT("edit"), TEXT("coldRebuild"), TEXT("compile"), TEXT("gpuShaderMap"),
		TEXT("render"), TEXT("automation"), TEXT("package"), TEXT("targetRuntime")})
	{
		TestEqual(Stage, Validation->GetStringField(Stage), FString(TEXT("notRun")));
	}
	return true;
}

#endif
