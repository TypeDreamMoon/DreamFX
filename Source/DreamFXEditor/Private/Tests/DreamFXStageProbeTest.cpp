#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "DreamFXParser.h"
#include "Generation/DreamFXGenerator.h"
#include "HAL/IConsoleManager.h"
#include "Misc/EngineVersionComparison.h"
#include "NiagaraShared.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSystem.h"
#include "Schema/DreamFXModuleLibrary.h"
#include "UObject/GCObjectScopeGuard.h"

/**
 * The plan-stages V1 risk probe: does the ZERO usage id work as a TIME SLICE for many stages?
 *
 * The event handler proved the zero id makes one off-stack script addressable through the external
 * edit API's existing rails (its references hard-code `FindScriptGroup(Usage, FGuid())`). Stages are
 * many per emitter, each with its own usage id, so the design leases the zero id one stage at a
 * time: Begin parks a stage on it, the rails write the stack, End moves the stage to its durable id
 * (the merge id, the engine's own convention). This test is that lease exercised end to end, plus
 * the risks the plan told it to probe: that a re-idded stage compiles, that regeneration lands on
 * the same identity, that the slice discipline refuses a second Begin, and that removal converges.
 *
 * Probe semantics: the system lives in /Temp and is never saved, same as the event probe.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXSimStageZeroUsageIdProbe,
	"DreamFX.Probe.SimStageZeroUsageId",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXSimStageZeroUsageIdProbe::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;

	TArray<FString> Errors;
	bool bCreated = false;
	UNiagaraSystem* System = FNiagaraAdapter::AcquireSystem(
		TEXT("/Temp/DreamFX"), TEXT("DreamFXStageProbe"), bCreated, Errors);
	if (!TestNotNull(TEXT("probe system"), System))
	{
		return false;
	}
	FGCObjectScopeGuard SystemGuard(System);

	// A re-run in the same session finds the previous copy; start from nothing.
	{
		TArray<FName> Existing;
		TArray<FString> ReadErrors;
		if (FNiagaraAdapter::GetEmitterNames(System, Existing, ReadErrors))
		{
			for (FName Name : Existing)
			{
				TArray<FString> RemoveErrors;
				FNiagaraAdapter::RemoveEmitter(FStackAddress(System).WithEmitter(Name), RemoveErrors);
			}
		}
	}

	const FStackAddress SystemAddress(System);
	Errors.Reset();
	if (!TestTrue(TEXT("add Sim emitter"),
		FNiagaraAdapter::AddEmitter(System, TEXT("Sim"), Errors)))
	{
		AddError(FString::Join(Errors, TEXT(" | ")));
		return false;
	}
	const FStackAddress Emitter = SystemAddress.WithEmitter(TEXT("Sim"));

	// Stages are a GPU feature; on a CPU emitter Niagara refuses them at compile time.
	Errors.Reset();
	if (!TestTrue(TEXT("switch Sim to GPU"),
		FNiagaraAdapter::SetEmitterProperties(Emitter,
			TEXT("{\"SimTarget\":\"GPUComputeSim\",\"bFixedBounds\":true}"), Errors)))
	{
		AddError(FString::Join(Errors, TEXT(" | ")));
		return false;
	}

	FModuleLibrary Modules;
	FString FindError;
	UNiagaraScript* Module = Modules.FindModule(TEXT("ScaleColor"), FindError);
	if (!TestNotNull(TEXT("ScaleColor module"), Module))
	{
		AddError(FindError);
		return false;
	}
	const FStackAddress StageStack = Emitter.WithScript(TEXT("ParticleSimulationStageScript"));

	// --- Slice one: StageA -------------------------------------------------------------------
	UE::DreamFX::FSimulationStageSpec SpecA;
	SpecA.Name = TEXT("StageA");
	Errors.Reset();
	if (!TestTrue(TEXT("Begin StageA"),
		FNiagaraAdapter::BeginSimulationStageEdit(Emitter, SpecA, /*DeclarationIndex=*/0, Errors)))
	{
		AddError(FString::Join(Errors, TEXT(" | ")));
		return false;
	}

	// Slice discipline: a second Begin while StageA holds the zero id must refuse.
	{
		UE::DreamFX::FSimulationStageSpec SpecX;
		SpecX.Name = TEXT("StageX");
		TArray<FString> RefusalErrors;
		TestFalse(TEXT("second Begin refused while the slice is held"),
			FNiagaraAdapter::BeginSimulationStageEdit(Emitter, SpecX, 1, RefusalErrors));
	}

	// The core claim: the zero-id stage stack resolves through the ordinary rails.
	FName AddedName;
	Errors.Reset();
	if (!TestTrue(TEXT("AddModule through the stage stack address"),
		FNiagaraAdapter::AddModule(StageStack, Module, AddedName, Errors)))
	{
		AddError(FString::Join(Errors, TEXT(" | ")));
		return false;
	}
	FScriptStackInfo StackInfo;
	Errors.Reset();
	if (TestTrue(TEXT("GetScriptStackInfo on the stage stack"),
		FNiagaraAdapter::GetScriptStackInfo(StageStack, StackInfo, Errors)))
	{
		TestEqual(TEXT("stage stack module count"), StackInfo.Modules.Num(), 1);
	}

	Errors.Reset();
	if (!TestTrue(TEXT("End StageA"),
		FNiagaraAdapter::EndSimulationStageEdit(Emitter, SpecA, Errors)))
	{
		AddError(FString::Join(Errors, TEXT(" | ")));
		return false;
	}

	// --- Slice two: StageB, DirectSet-free particles iteration with a count ------------------
	UE::DreamFX::FSimulationStageSpec SpecB;
	SpecB.Name = TEXT("StageB");
	SpecB.NumIterations = 4;
	Errors.Reset();
	if (!TestTrue(TEXT("Begin StageB"),
		FNiagaraAdapter::BeginSimulationStageEdit(Emitter, SpecB, 1, Errors)))
	{
		AddError(FString::Join(Errors, TEXT(" | ")));
		return false;
	}
	Errors.Reset();
	if (!TestTrue(TEXT("AddModule into StageB"),
		FNiagaraAdapter::AddModule(StageStack, Module, AddedName, Errors)))
	{
		AddError(FString::Join(Errors, TEXT(" | ")));
		return false;
	}
	Errors.Reset();
	if (!TestTrue(TEXT("End StageB"),
		FNiagaraAdapter::EndSimulationStageEdit(Emitter, SpecB, Errors)))
	{
		AddError(FString::Join(Errors, TEXT(" | ")));
		return false;
	}

	// Both stages durable, in declaration order, nobody on the zero id.
	TArray<FNiagaraAdapter::FSimulationStageSummary> Stages;
	Errors.Reset();
	FNiagaraAdapter::GetEmitterSimulationStages(Emitter, Stages, Errors);
	if (TestEqual(TEXT("stage count after two slices"), Stages.Num(), 2))
	{
		TestEqual(TEXT("stage order [0]"), Stages[0].StageName.ToString(), FString(TEXT("StageA")));
		TestEqual(TEXT("stage order [1]"), Stages[1].StageName.ToString(), FString(TEXT("StageB")));
		TestTrue(TEXT("StageA off the zero id"), Stages[0].ScriptUsageId != FGuid());
		TestTrue(TEXT("StageB off the zero id"), Stages[1].ScriptUsageId != FGuid());
		TestNotEqual(TEXT("distinct durable ids"), Stages[0].ScriptUsageId, Stages[1].ScriptUsageId);
		TestEqual(TEXT("StageB iteration count"), Stages[1].NumIterationsText, FString(TEXT("4")));

		const FGuid FirstId = Stages[0].ScriptUsageId;
		const FGuid SecondId = Stages[1].ScriptUsageId;
		const FName A(*SpecA.Name), B(*SpecB.Name);
		TArray<FString> Refusal;
		TestFalse(TEXT("duplicate stage addresses refused"),
			FNiagaraAdapter::ReorderSimulationStages(Emitter, { A, A }, Refusal));
		TestFalse(TEXT("ambiguous order explained"), Refusal.IsEmpty());
		if (!TestTrue(TEXT("valid reorder after refusal"), FNiagaraAdapter::ReorderSimulationStages(Emitter, { B, A }, Errors))
			|| !TestTrue(TEXT("read reordered stages"), FNiagaraAdapter::GetEmitterSimulationStages(Emitter, Stages, Errors))
			|| !TestEqual(TEXT("still two stages after reorder"), Stages.Num(), 2)) { return false; }
		TestEqual(TEXT("B keeps script id"), Stages[0].ScriptUsageId, SecondId);
		TestEqual(TEXT("B keeps iterations"), Stages[0].NumIterationsText, FString(TEXT("4")));
		TestEqual(TEXT("A keeps script id"), Stages[1].ScriptUsageId, FirstId);
		if (!TestTrue(TEXT("restore stage order"),
			FNiagaraAdapter::ReorderSimulationStages(Emitter, { A, B }, Errors))) { return false; }
	}

	// Risk: a re-idded stage script must survive the compiler (VM half; GPU shaders are an
	// editor-only concern the commandlet's null RHI cannot see either way).
	FCompileStateInfo CompileState;
	Errors.Reset();
	const bool bCompiled = FNiagaraAdapter::CompileAndWait(System, /*bIncludingGpuShaders=*/false,
		CompileState, Errors);
	if (!(bCompiled && !CompileState.bHasErrors))
	{
		for (const FCompileEventInfo& Event : CompileState.Events)
		{
			AddWarning(FString::Printf(TEXT("compile event [%d] %s/%s: %s"), Event.Severity,
				*Event.EmitterName.ToString(), *Event.ScriptName.ToString(), *Event.Message));
		}
	}
	TestTrue(FString::Printf(TEXT("compile clean (status %s%s)"), *CompileState.StatusName,
		Errors.Num() > 0 ? *(TEXT(": ") + FString::Join(Errors, TEXT(" | "))) : TEXT("")),
		bCompiled && !CompileState.bHasErrors);

	// Risk: regeneration lands on the same identity. Re-editing StageA must leave two stages, and
	// its rebuilt stack must hold exactly what the new slice wrote.
	Errors.Reset();
	if (TestTrue(TEXT("Begin StageA again (regeneration)"),
		FNiagaraAdapter::BeginSimulationStageEdit(Emitter, SpecA, 0, Errors)))
	{
		TArray<FString> ClearErrors;
		FNiagaraAdapter::ClearScriptStack(StageStack, ClearErrors);
		Errors.Reset();
		TestTrue(TEXT("AddModule after regeneration"),
			FNiagaraAdapter::AddModule(StageStack, Module, AddedName, Errors));
		Errors.Reset();
		TestTrue(TEXT("End regenerated StageA"),
			FNiagaraAdapter::EndSimulationStageEdit(Emitter, SpecA, Errors));

		Stages.Reset();
		FNiagaraAdapter::GetEmitterSimulationStages(Emitter, Stages, Errors);
		TestEqual(TEXT("still two stages"), Stages.Num(), 2);
	}
	else
	{
		AddError(FString::Join(Errors, TEXT(" | ")));
	}

	// The read half of the slice: focusing one stage exposes exactly its stack to the rails.
	Errors.Reset();
	if (TestTrue(TEXT("FocusSimulationStageForRead(1)"),
		FNiagaraAdapter::FocusSimulationStageForRead(Emitter, 1, Errors)))
	{
		FScriptStackInfo FocusedInfo;
		Errors.Reset();
		if (TestTrue(TEXT("stack info on the focused stage"),
			FNiagaraAdapter::GetScriptStackInfo(StageStack, FocusedInfo, Errors)))
		{
			TestEqual(TEXT("focused stage module count"), FocusedInfo.Modules.Num(), 1);
		}
		// Park everyone back on durable ids so removal sees a clean state.
		Stages.Reset();
		FNiagaraAdapter::GetEmitterSimulationStages(Emitter, Stages, Errors);
		if (Stages.Num() == 2)
		{
			TestTrue(TEXT("focused stage sits on the zero id"), Stages[1].ScriptUsageId == FGuid());
		}
		Errors.Reset();
		TestTrue(TEXT("unfocus by focusing an index then restoring"),
			FNiagaraAdapter::FocusSimulationStageForRead(Emitter, 0, Errors));
		Errors.Reset();
		UE::DreamFX::FSimulationStageSpec Refocus = SpecA;
		TestTrue(TEXT("End the focus-parked StageA"),
			FNiagaraAdapter::EndSimulationStageEdit(Emitter, Refocus, Errors));
	}
	else
	{
		AddError(FString::Join(Errors, TEXT(" | ")));
	}

	// Removal converges: a source that stops declaring StageB actually deletes it.
	int32 Removed = 0;
	Errors.Reset();
	if (TestTrue(TEXT("RemoveUndeclaredSimulationStages"),
		FNiagaraAdapter::RemoveUndeclaredSimulationStages(Emitter,
			{ FName(TEXT("StageA")) }, Removed, Errors)))
	{
		TestEqual(TEXT("one stage removed"), Removed, 1);
		Stages.Reset();
		FNiagaraAdapter::GetEmitterSimulationStages(Emitter, Stages, Errors);
		if (TestEqual(TEXT("one stage left"), Stages.Num(), 1))
		{
			TestEqual(TEXT("the survivor is StageA"),
				Stages[0].StageName.ToString(), FString(TEXT("StageA")));
		}
	}
	else
	{
		AddError(FString::Join(Errors, TEXT(" | ")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXStageRecoveryTest,
	"DreamFX.Reorder.StageRecovery", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXStageRecoveryTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	const FString Name = TEXT("DreamFXAutomation/NS_StageRetry_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	FDiagnosticSink Diagnostics;
	auto Build = [&](const FString& Mode)
	{
		const FString Text = FString::Printf(TEXT(R"(
			System(Name="%s",Root="Game") {
				Emitter Sim {
					Settings={SimTarget=GPU; FixedBounds=box(-50,-50,-50,50,50,50);}
					ParticleSpawn={V2/InitializeParticle();}
					ParticleUpdate={SolveForcesAndVelocity();}
					Stage First={ScaleColor();}
					Stage Second(ExecuteBehavior=%s, NumIterations=3)={ScaleColor();}
				}
			})"), *Name, *Mode);
		FDocument Document;
		Diagnostics.Reset();
		if (!FParser::ParseText(Text, TEXT("StageRetry.dfs"), Document, Diagnostics))
		{
			AddError(Diagnostics.FormatAll());
			return FGenerateResult();
		}
		FGenerateOptions Options;
		Options.bForce = true;
		Options.bSave = false;
		return FGenerator::Generate(Document, Options, Diagnostics);
	};
	const auto Initial = Build(TEXT("Always"));
	if (!Initial.bSucceeded || !Initial.System) { AddError(Diagnostics.FormatAll()); return false; }
	FGCObjectScopeGuard Guard(Initial.System);
	const FStackAddress Emitter = FStackAddress(Initial.System).WithEmitter(TEXT("Sim"));
	TArray<FNiagaraAdapter::FSimulationStageSummary> Stages;
	TArray<FString> Errors;
	if (!FNiagaraAdapter::GetEmitterSimulationStages(Emitter, Stages, Errors)
		|| !TestEqual(TEXT("two stages initially"), Stages.Num(), 2)) { return false; }
	const FGuid First = Stages[0].ScriptUsageId;
	const FGuid Second = Stages[1].ScriptUsageId;
	auto CheckIdentities = [&]()
	{
		Stages.Reset();
		if (!FNiagaraAdapter::GetEmitterSimulationStages(Emitter, Stages, Errors)
			|| !TestEqual(TEXT("two stages remain"), Stages.Num(), 2)
			|| !TestEqual(TEXT("first id"), Stages[0].ScriptUsageId, First)
			|| !TestEqual(TEXT("second id"), Stages[1].ScriptUsageId, Second)) { return false; }
		const auto* Data = Initial.System->GetEmitterHandles()[0].GetEmitterData();
		const auto* Source = Data ? Cast<UNiagaraScriptSource>(Data->GraphSource) : nullptr;
		if (!Source || !Source->NodeGraph) { AddError(TEXT("Missing stage graph.")); return false; }
		TSet<FGuid> Expected = { First, Second };
		for (const UEdGraphNode* Node : Source->NodeGraph->Nodes)
		{
			const auto* Output = Cast<UNiagaraNodeOutput>(Node);
			if (Output && Output->GetUsage() == ENiagaraScriptUsage::ParticleSimulationStageScript)
			{
				if (!TestTrue(TEXT("durable stage output"), Output->GetUsageId().IsValid() && Expected.Remove(Output->GetUsageId()) == 1))
				{
					return false;
				}
			}
		}
		return TestTrue(TEXT("both scripts still have outputs"), Expected.IsEmpty());
	};

	// An early write failure closes the slot without applying configuration.
	FSimulationStageSpec Aborted;
	Aborted.Name = TEXT("Second");
	Aborted.NumIterations = 8;
	FGuid RestoreId;
	if (!TestTrue(TEXT("begin simulated aborted write"),
			FNiagaraAdapter::BeginSimulationStageEdit(Emitter, Aborted, 1, Errors, &RestoreId))
		|| !TestTrue(TEXT("release after aborted write"),
			FNiagaraAdapter::EndSimulationStageEdit(Emitter, Aborted, Errors, RestoreId, false))
		|| !CheckIdentities()) { return false; }
	TestEqual(TEXT("skipped configuration after abort"), Stages[1].NumIterationsText, FString(TEXT("3")));

	// Also fail the real generation path after the second stack's modules have been written.
	const auto Failed = Build(TEXT("InvalidExecuteBehavior"));
	if (!TestFalse(TEXT("invalid second stage refused"), Failed.bSucceeded)
		|| !TestTrue(TEXT("failure reached stage configuration"), Diagnostics.FormatAll().Contains(TEXT("InvalidExecuteBehavior"))
			&& Diagnostics.FormatAll().Contains(TEXT("DFX5032")))
		|| !CheckIdentities()) { return false; }
	const auto Recovered = Build(TEXT("Always"));
	if (!Recovered.bSucceeded || Recovered.bSkipped || Recovered.System != Initial.System)
	{
		AddError(TEXT("Failed to rebuild both stages after fixing the source. ") + Diagnostics.FormatAll());
		return false;
	}
	return CheckIdentities() && TestEqual(TEXT("corrected stage applied"), Stages[1].NumIterationsText, FString(TEXT("3")));
}

#if !UE_VERSION_OLDER_THAN(5, 7, 0)

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXTraversalScopeTest,
	"DreamFX.Reorder.TraversalScope", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXTraversalScopeTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	auto* Variable = IConsoleManager::Get().FindConsoleVariable(TEXT("fx.Niagara.EnableTraversalCache"), false);
	if (!TestNotNull(TEXT("registered Niagara traversal switch"), Variable)) { return false; }
	auto Priority = [Variable]() { return uint32(Variable->GetFlags() & ECVF_SetByMask); };
	auto Check = [&]()
	{
		const int32 Before = Variable->GetInt();
		const uint32 Original = Priority();
		const FString Default = Variable->GetDefaultValue();
		uint32 Active = 0;
		{
			FNiagaraAdapter::FTraversalCacheOffScope Outer;
			Active = Priority();
			TestEqual(TEXT("cache disabled in outer scope"), Variable->GetInt(), 0);
			{
				FNiagaraAdapter::FTraversalCacheOffScope Inner;
				TestEqual(TEXT("Niagara sees the nested override"), GbNiagaraEnableTraversalCache, 0);
			}
			TestEqual(TEXT("inner scope did not release outer override"), Variable->GetInt(), 0);
			TestEqual(TEXT("nested priority"), Priority(), Active);
		}
		AddInfo(FString::Printf(TEXT("Traversal value %d -> 0 -> %d, priority %08x -> %08x -> %08x"),
			Before, Variable->GetInt(), Original, Active, Priority()));
		return TestEqual(TEXT("restored effective value"), Variable->GetInt(), Before)
			&& TestEqual(TEXT("restored Niagara reference"), GbNiagaraEnableTraversalCache, Before)
			&& TestEqual(TEXT("restored original priority"), Priority(), Original)
			&& TestEqual(TEXT("constructor value unchanged"), Variable->GetDefaultValue(), Default);
	};
	if (!Check()) { return false; }
	if (Priority() < uint32(ECVF_SetByPluginHighPriority))
	{
		const int32 Initial = Variable->GetInt();
		const uint32 Original = Priority();
		const FName Other(TEXT("DreamFX.Test.ExistingTraversalSetting"));
		Variable->Set(1, ECVF_SetByPluginHighPriority, Other);
		const bool bRestored = Check();
		Variable->Unset(ECVF_SetByPluginHighPriority, Other);
		if (!bRestored || !TestEqual(TEXT("previous override released independently"), Priority(), Original)
			|| !TestEqual(TEXT("initial setting intact"), Variable->GetInt(), Initial)) { return false; }
	}
	return true;
}

#endif

#endif // WITH_AUTOMATION_TESTS
