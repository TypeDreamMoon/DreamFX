#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "DynamicRHI.h"
#include "Native/DreamFXNativeService.h"
#include "NiagaraSystem.h"
#include "UObject/Package.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXNativeCompileTest, "DreamFX.Native.Observe.Isolation",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXNativeCompileTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const FString Path = TEXT("/DreamFX/CheatSheet/NS_CheatSheetSparks.NS_CheatSheetSparks");
	auto* System = LoadObject<UNiagaraSystem>(nullptr, *Path);
	if (!TestNotNull(TEXT("compiled sample"), System)) { return false; }
	const bool bDirty = System->GetOutermost()->IsDirty();
	const bool bDeterministic = System->NeedsDeterminism();
	auto Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("action"), TEXT("compile"));
	Request->SetStringField(TEXT("asset"), Path);
	auto Result = MakeShared<FJsonObject>();
	FString Error;
	TestFalse(TEXT("isolated compile is read only"), IsNativeWrite(Request));
	if (!RunNativeAction(Request, Result, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("current CPU VM"), Result->GetObjectField(TEXT("compileReport"))->GetStringField(TEXT("cpuVm")), FString(TEXT("Passed")));
	TestEqual(TEXT("compile does not imply a frame"), Result->GetObjectField(TEXT("compileReport"))->GetStringField(TEXT("frame")), FString(TEXT("NotRun")));
	Request->SetStringField(TEXT("validation"), TEXT("strictGpu"));
	TestFalse(TEXT("CPU cannot meet a strict GPU request"), RunNativeAction(Request, MakeShared<FJsonObject>(), Error));
	Request->RemoveField(TEXT("validation"));
	Request->SetStringField(TEXT("action"), TEXT("preview"));
	TestFalse(TEXT("default preview read only"), IsNativeWrite(Request));
	if (GUsingNullRHI || !GDynamicRHI || !FApp::CanEverRender())
	{
		TestFalse(TEXT("no NullRHI render fallback"), RunNativeAction(Request, MakeShared<FJsonObject>(), Error));
		TestTrue(TEXT("RHI limitation returned"), Error.Contains(TEXT("RHI")));
	}
	Request->SetBoolField(TEXT("saveFrames"), true);
	TestTrue(TEXT("capture requires write authorization"), IsNativeWrite(Request));
	Request->SetStringField(TEXT("saveFrames"), TEXT("true"));
	TestFalse(TEXT("non-boolean cannot authorize a save"), RunNativeAction(Request, MakeShared<FJsonObject>(), Error));
	Request->RemoveField(TEXT("saveFrames"));
	Request->SetStringField(TEXT("out"), TEXT("caller-path"));
	TestFalse(TEXT("cannot redirect captures"), RunNativeAction(Request, MakeShared<FJsonObject>(), Error));
	TestEqual(TEXT("dirty state unchanged"), System->GetOutermost()->IsDirty(), bDirty);
	TestEqual(TEXT("original determinism unchanged"), System->NeedsDeterminism(), bDeterministic);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXNativeObserveFramesTest, "DreamFX.Native.Observe.Frames",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FDreamFXNativeObserveFramesTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const FString Asset = TEXT("/DreamFX/CheatSheet/NS_CheatSheetSparks.NS_CheatSheetSparks");
	UNiagaraSystem* Original = LoadObject<UNiagaraSystem>(nullptr, *Asset);
	if (!TestNotNull(TEXT("original"), Original)) { return false; }
	const bool bDirty = Original->GetOutermost()->IsDirty();
	const auto Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("action"), TEXT("visualDiff"));
	Request->SetStringField(TEXT("asset"), Asset);
	Request->SetStringField(TEXT("reference"), Asset);
	const auto Result = MakeShared<FJsonObject>();
	FString Error;
	if (!RunNativeAction(Request, Result, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("stable reference replay"), Result->GetStringField(TEXT("verdict")), FString(TEXT("exact")));
	TestTrue(TEXT("self control exact"), Result->GetObjectField(TEXT("baselineReplay"))->GetBoolField(TEXT("exact")));
	TestEqual(TEXT("compared every frame"), Result->GetObjectField(TEXT("comparison"))->GetArrayField(TEXT("frames")).Num(), 12);
	for (const TCHAR* Role : {TEXT("candidate"), TEXT("reference"), TEXT("control")})
	{
		const auto& Report = Result->GetObjectField(TEXT("captures"))->GetObjectField(Role);
		TestTrue(TEXT("visible and changing"), Report->GetBoolField(TEXT("visible")) && Report->GetBoolField(TEXT("changing")));
		TestFalse(TEXT("memory frames only"), Report->GetArrayField(TEXT("frames"))[0]->AsObject()->HasField(TEXT("file")));
	}
	TestFalse(TEXT("no directory by default"), Result->HasField(TEXT("directory")));
	TestEqual(TEXT("live provider stays unchanged"), Original->GetOutermost()->IsDirty(), bDirty);
	return true;
}
#endif
