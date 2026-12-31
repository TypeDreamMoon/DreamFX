#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Dom/JsonObject.h"
#include "DynamicRHI.h"
#include "Generation/DreamFXGenerator.h"
#include "Interfaces/IPluginManager.h"
#include "Materials/Material.h"
#include "Misc/App.h"
#include "Misc/EngineVersionComparison.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraScript.h"
#include "NiagaraShared.h"
#include "NiagaraSystem.h"
#include "UObject/GCObjectScopeGuard.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXGpuValidationTest,
	"DreamFX.Regression.Compile.GpuValidation",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXGpuValidationTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;

	// A refused request must not return diagnostics from a previous successful build.
	{
		FGenerateOptions Invalid;
		Invalid.bStrictGpu = true;
		Invalid.bVerifyOnly = true;
		Invalid.CompileReport = MakeShared<FCompileValidationReport>();
		Invalid.CompileReport->ShaderMap = ECompileCheck::Passed;
		FDiagnosticSink ErrorsBeforeCompile;
		FDocument Input;
		TestFalse(TEXT("strict verify is not a build"), FGenerator::Generate(Input, Invalid, ErrorsBeforeCompile).bSucceeded);
		TestTrue(TEXT("failed preflight still reports strict intent"), Invalid.CompileReport->bStrictGpu);
		TestTrue(TEXT("no stale shader verdict"), Invalid.CompileReport->ShaderMap != ECompileCheck::Passed);
	}

	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("DreamFX"));
	if (!TestTrue(TEXT("DreamFX plugin"), Plugin.IsValid())) { return false; }
	const FString Source = FPaths::ConvertRelativePathToFull(
		Plugin->GetBaseDir() / TEXT("DreamSource/FX/Samples/NS_DreamFXGpuSmoke.dfs"));
	FGenerateOptions Options;
	Options.bTemplatePreview = true;
	Options.bSave = false;
	Options.bForce = true;
	FDiagnosticSink Diagnostics;
	const FGenerateResult Result = FGenerator::GenerateFromFile(Source, Options, Diagnostics);
	if (!TestTrue(TEXT("transient GPU smoke compiled"), Result.bSucceeded && Result.System))
	{
		AddError(Diagnostics.FormatAll());
		return false;
	}

	UNiagaraSystem* System = Result.System;
	FGCObjectScopeGuard Guard(System);
	if (!TestEqual(TEXT("one test emitter"), System->GetEmitterHandles().Num(), 1)) { return false; }
	FNiagaraEmitterHandle& Handle = System->GetEmitterHandle(0);
	FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
	UNiagaraScript* Script = Data ? Data->GetGPUComputeScript() : nullptr;
	if (!TestNotNull(TEXT("real compute script"), Script)) { return false; }

	FCompileStateInfo State;
	TArray<FString> Errors;
	auto Collect = [&](bool bStrict, double Timeout = 120.0)
	{
		Errors.Reset();
		return FNiagaraAdapter::WaitAndCollect(System, true, State, Errors, bStrict, Timeout);
	};
	if (!TestTrue(TEXT("ordinary mode accepts current executable"), Collect(false))
		|| !TestEqual(TEXT("one active GPU script"), State.Validation.GpuScripts.Num(), 1))
	{
		AddError(FString::Join(Errors, TEXT("\n")));
		return false;
	}
	TestTrue(TEXT("system VM passed"), State.Validation.CpuVm == ECompileCheck::Passed);
	TestTrue(TEXT("GPU translation has HLSL"), State.Validation.GpuTranslation == ECompileCheck::Passed
		&& State.Validation.GpuScripts[0].HlslChars > 0);
	TestEqual(TEXT("actual owner"), State.Validation.GpuScripts[0].Emitter, Handle.GetName().ToString());
	TestEqual(TEXT("actual script"), State.Validation.GpuScripts[0].Script, Script->GetPathName());

	TestFalse(TEXT("expired budget rejects a cached result"), Collect(true, 0.0));
	TestTrue(TEXT("explicit timeout"), State.bIsStale && State.Validation.ShaderMap == ECompileCheck::TimedOut
		&& State.Validation.CpuVm == ECompileCheck::TimedOut && !Errors.IsEmpty());
#if UE_VERSION_OLDER_THAN(5, 8, 0)
	const bool bCanCheck = false;
#else
	const bool bCanCheck = FApp::CanEverRender() && !GUsingNullRHI && GDynamicRHI;
#endif
	TestEqual(TEXT("strict mode follows RHI availability"), Collect(true), bCanCheck);
	TestTrue(TEXT("unavailable is separate from failed"), State.Validation.ShaderMap ==
		(bCanCheck ? ECompileCheck::Passed : ECompileCheck::Unavailable));

#if !UE_VERSION_OLDER_THAN(5, 8, 0)
	// Use one live resource, including the equal-count replacement that a count delta misses.
	// Actual DXC compilation failures are exercised by Tests/Tools/Test-GpuValidation.ps1.
	FNiagaraShaderScript* Resource = Script->GetRenderThreadScript();
	if (!TestNotNull(TEXT("editor shader resource"), Resource)) { return false; }
	const TArray<FString> Original = Resource->GetCompileErrors();
	Resource->SetCompileErrors({ TEXT("err0r: DfxOldSymbol") });
	TestFalse(TEXT("old diagnostic rejects strict mode"), Collect(true));
	const FCompileValidationReport Before = FCompileValidationReport::CaptureShaderErrors(*System);
	Resource->SetCompileErrors({ TEXT("err0r: DfxNewSymbol") });
	Errors.Reset();
	TestFalse(TEXT("replacement rejects strict mode"),
		FNiagaraAdapter::WaitAndCollect(System, true, State, Errors, true, 120.0, &Before));
	if (!TestTrue(TEXT("baseline compared"), State.Validation.AddedShaderErrors.IsSet())) { return false; }
	const TArray<FString>& Added = State.Validation.AddedShaderErrors.GetValue();
	TestTrue(TEXT("same count, new error includes its owner"), Added.Num() == 1
		&& Added[0].Contains(TEXT("DfxNewSymbol")) && Added[0].Contains(Script->GetPathName()));
	const FCompileValidationReport Replaced = State.Validation;
	TestFalse(TEXT("identical error still fails"), Collect(true));
	TestTrue(TEXT("repeated diagnostic is unchanged"), State.Validation.NewShaderErrors(Replaced).IsEmpty());
	Resource->SetCompileErrors({ TEXT("err0r: dfxNewSymbol") });
	TestFalse(TEXT("case-sensitive HLSL identifier fails"), Collect(true));
	TestEqual(TEXT("case-only replacement is new"), State.Validation.NewShaderErrors(Replaced).Num(), 1);
	Resource->SetCompileErrors(Original);
	TestTrue(TEXT("restored resource passes ordinary check"), Collect(false));
	TestEqual(TEXT("strict recovery rechecks the actual backend"), Collect(true), bCanCheck);
#endif

	// A status alone cannot substitute for actual translated code.
	FString Translation = MoveTemp(Script->GetVMExecutableData().LastHlslTranslationGPU);
	TestFalse(TEXT("missing translation rejected in ordinary mode"), Collect(false));
	TestTrue(TEXT("translation failure separate from VM"), State.Validation.CpuVm == ECompileCheck::Passed
		&& State.Validation.GpuTranslation == ECompileCheck::Failed);
	Script->GetVMExecutableData().LastHlslTranslationGPU = MoveTemp(Translation);
	TestTrue(TEXT("restored translation recovers"), Collect(false));

	// Compute validation has no camera or frame. Pending materials must stay visible.
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
	FCompileValidationReport PendingMaterial = State.Validation;
	UMaterial* Uncompiled = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
	PendingMaterial.RecordMaterial(Uncompiled);
	TestTrue(TEXT("uncached material identified"), PendingMaterial.UnreadyMaterials.Contains(Uncompiled->GetPathName()));
	const TSharedRef<FJsonObject> Json = PendingMaterial.ToJson();
	TestEqual(TEXT("material not ready"), Json->GetStringField(TEXT("materials")), FString(TEXT("Pending")));
	TestEqual(TEXT("compilation never claims a frame"), Json->GetStringField(TEXT("frame")), FString(TEXT("NotRun")));
#endif

	TestTrue(TEXT("disable transient emitter"), Handle.SetIsEnabled(false, *System, true));
	TestTrue(TEXT("disabled emitter is not a shader failure"), Collect(false));
	TestTrue(TEXT("no applicable GPU script"), State.Validation.ShaderMap == ECompileCheck::NotApplicable
		&& State.Validation.GpuScripts.IsEmpty() && State.Validation.DisabledGpuEmitters.Contains(Handle.GetName().ToString()));
	// A disabled script can still have old metadata when an edited asset is reloaded.
	Script->GetVMExecutableData().LastCompileStatus = ENiagaraScriptCompileStatus::NCS_Error;
	TestTrue(TEXT("old disabled error is outside the active compile"), Collect(false));
	TestFalse(TEXT("no applicable GPU script cannot prove strict success"), Collect(true));
	FCompileValidationReport PendingShader;
	PendingShader.CpuVm = PendingShader.GpuTranslation = ECompileCheck::Passed;
	PendingShader.ShaderMap = ECompileCheck::Pending;
	TestFalse(TEXT("a requested but unfinished GPU wait cannot pass"), PendingShader.AcceptsCompile());
	return !HasAnyErrors();
}
#endif
