#include "Misc/AutomationTest.h"
#include "Misc/EngineVersionComparison.h"

#if WITH_AUTOMATION_TESTS && !UE_VERSION_OLDER_THAN(5, 8, 0)

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Generation/DreamFXGenerator.h"
#include "Generation/DreamFXPreviewHistory.h"
#include "Interfaces/IPluginManager.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraScript.h"
#include "NiagaraSimulationStageBase.h"
#include "NiagaraSystem.h"
#include "UObject/GCObjectScopeGuard.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXStageGraphicsTest, "DreamFX.Reorder.StageShaderMap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FDreamFXStageGraphicsTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	const auto Plugin = IPluginManager::Get().FindPlugin(TEXT("DreamFX"));
	if (!TestTrue(TEXT("mounted plugin"), Plugin.IsValid())) { return false; }
	const FString Source = FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir() / TEXT("Tests/Corpus/RoundTrip/SimulationStage.dfs"));
	FGenerateOptions Options;
	Options.bTemplatePreview = Options.bForce = Options.bStrictGpu = true;
	Options.bSave = false;
	Options.CompileReport = MakeShared<FCompileValidationReport>();
	FDiagnosticSink Diagnostics;
	const auto Built = FGenerator::GenerateFromFile(Source, Options, Diagnostics);
	UNiagaraSystem* System = Built.System;
	if (!Built.bSucceeded || !System || System->GetOutermost() != GetTransientPackage()
		|| System->GetEmitterHandles().Num() != 1)
	{
		AddError(TEXT("No isolated stage system. ") + Diagnostics.FormatAll());
		return false;
	}
	FGCObjectScopeGuard Guard(System);
	const auto& Handle = System->GetEmitterHandles()[0];
	const auto* Data = Handle.GetEmitterData();
	if (!Data || !Data->GetGPUComputeScript() || Data->GetSimulationStages().Num() != 2)
	{
		AddError(TEXT("Expected a compute script and both authored stages."));
		return false;
	}
	auto* Settle = Data->GetSimulationStages()[0];
	auto* Sharpen = Data->GetSimulationStages()[1];
	if (!Settle || !Sharpen || !Settle->Script || !Sharpen->Script || !Settle->bEnabled || Sharpen->bEnabled
		|| Settle->SimulationStageName != TEXT("Settle") || Sharpen->SimulationStageName != TEXT("Sharpen"))
	{
		AddError(TEXT("Stage name, order or disabled state changed."));
		return false;
	}
	const auto* SettleScript = Settle->Script.Get();
	const auto* SharpenScript = Sharpen->Script.Get();
	const FGuid SettleId = SettleScript->GetUsageId(), SharpenId = SharpenScript->GetUsageId();
	const auto Emitter = FStackAddress(System).WithEmitter(Handle.GetName());
	auto Check = [&](const TCHAR* Phase, const FCompileValidationReport& Report, const TArray<FName>& Expected)
	{
		if (!Report.bStrictGpu || !Report.bSucceeded || Report.ShaderMap != ECompileCheck::Passed
			|| Report.CpuVm != ECompileCheck::Passed || Report.GpuTranslation != ECompileCheck::Passed || Report.GpuScripts.Num() != 1)
		{
			AddError(FString(Phase) + TEXT(" ") + Report.ToString());
			return false;
		}
		const auto& Row = Report.GpuScripts[0];
		const auto* Compute = Data->GetGPUComputeScript();
		TArray<FName> Stages;
		for (const auto& Stage : Compute->GetSimulationStageMetaData())
		{
			if (Stage.SimulationStageName == TEXT("Sharpen"))
			{
				TestEqual(TEXT("compiled Sharpen iterations"), Stage.NumIterations, 4);
			}
			Stages.Add(Stage.SimulationStageName);
		}
		const FString Order = FString::JoinBy(Stages, TEXT(", "), [](FName Name) { return Name.ToString(); });
		AddInfo(FString::Printf(TEXT("S07 %s compiled [%s], %s permutations=%d"), Phase, *Order, *Row.Platform, Row.Permutations));
		// The translator emits one combined particle spawn/update dispatch
		// before every enabled user stage, even when one user stage is disabled.
		TArray<FName> Dispatches = {UNiagaraSimulationStageBase::ParticleSpawnUpdateName};
		Dispatches.Append(Expected);
		return TestTrue(TEXT("stage order in the compiled GPU script"), Stages == Dispatches)
			&& TestTrue(TEXT("same stage scripts and usage IDs"), SettleId.IsValid() && SharpenId.IsValid() && SettleId != SharpenId
				&& Settle->Script == SettleScript && Sharpen->Script == SharpenScript
				&& SettleScript->GetUsageId() == SettleId && SharpenScript->GetUsageId() == SharpenId)
			&& TestTrue(TEXT("current GPU resource belongs to this emitter"), Row.bComplete && Row.bCurrent && Row.bFinished
				&& Row.bValid && Row.Permutations > 0 && Row.Script == Compute->GetPathName() && Row.Platform == Report.Target
				&& Row.Emitter == Handle.GetName().ToString() && Row.Errors.IsEmpty());
	};
	const FName A(TEXT("Settle")), B(TEXT("Sharpen"));
	if (!Check(TEXT("initial"), *Options.CompileReport, {A})) { return false; }
	for (const bool bReverse : {true, false})
	{
		FPreviewHistory History;
		if (!History.Begin()) { AddError(TEXT("Cannot isolate test transaction.")); return false; }
		Sharpen->SetEnabled(bReverse);
		const TArray<FName> Order = bReverse ? TArray<FName>{B, A} : TArray<FName>{A, B};
		TArray<FString> Errors;
		if (!FNiagaraAdapter::ReorderSimulationStages(Emitter, Order, Errors) || !History.Finish()
			|| Data->GetSimulationStages()[bReverse ? 0 : 1] != Sharpen || Data->GetSimulationStages()[bReverse ? 1 : 0] != Settle)
		{
			AddError(TEXT("Stage objects not preserved. ") + FString::Join(Errors, TEXT(" ")));
			return false;
		}
		FNiagaraAdapter::InvalidateCachedCompileIds(System);
		FNiagaraAdapter::RequestCompileAsync(System, true);
		FCompileStateInfo State;
		if (!FNiagaraAdapter::WaitAndCollect(System, true, State, Errors, true))
		{
			AddError(TEXT("Strict stage compile failed. ") + FString::Join(Errors, TEXT(" ")));
			return false;
		}
		if (!Check(bReverse ? TEXT("reordered") : TEXT("restored"), State.Validation,
			bReverse ? Order : TArray<FName>{A})) { return false; }
	}
	return true;
}

#endif
