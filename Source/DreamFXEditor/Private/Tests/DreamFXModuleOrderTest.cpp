#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Diff/DreamFXAssetFacts.h"
#include "DreamFXParser.h"
#include "Generation/DreamFXGenerator.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSystem.h"
#include "UObject/GCObjectScopeGuard.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXModuleOrderTest, "DreamFX.Reorder.AliasedCalls",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXModuleOrderTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	const FString Prefix = FString::Printf(TEXT(
		"System(Name=\"DreamFXAutomation/NS_Order_%s\", Root=\"Game\") { "
		"Emitter Motes { ParticleSpawn={ V2/InitializeParticle(); } ParticleUpdate={ "),
		*FGuid::NewGuid().ToString(EGuidFormats::Digits));
	const FString Gravity = TEXT("GravityForce(CoordinateSpace=Local, Gravity=(0,0,-680)) as Downward; ");
	const FString Drag = TEXT("disabled Drag(Drag=2.2) as Friction; ");
	const FString Solve = TEXT("SolveForcesAndVelocity() as Integrate; } } }");
	auto Build = [&](const FString& Body, bool bIncremental)
	{
		FDocument Document;
		FDiagnosticSink Diagnostics;
		FGenerateOptions Options;
		Options.bForce = true;
		Options.bSave = false;
		Options.bIncremental = bIncremental;
		FGenerateResult Result;
		if (FParser::ParseText(Prefix + Body + Solve, TEXT("Order.dfs"), Document, Diagnostics))
		{
			Result = FGenerator::Generate(Document, Options, Diagnostics);
		}
		if (!Result.bSucceeded) { AddError(Diagnostics.FormatAll()); }
		return Result;
	};
	const FGenerateResult Initial = Build(Gravity + Drag, false);
	if (!Initial.bSucceeded || !Initial.System) { return false; }
	FGCObjectScopeGuard Guard(Initial.System);
	auto Nodes = [](UNiagaraSystem* System)
	{
		TMap<FName, FString> Fingerprints;
		for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
		{
			const auto* Data = Handle.GetEmitterData();
			if (!Data) { continue; }
			const auto* Source = Cast<UNiagaraScriptSource>(Data->GraphSource);
			if (!Source || !Source->NodeGraph) { continue; }
			for (const UEdGraphNode* Node : Source->NodeGraph->Nodes)
			{
				if (const auto* Call = Cast<UNiagaraNodeFunctionCall>(Node))
				{
					FString Identity = Call->NodeGuid.ToString() + Call->SelectedScriptVersion.ToString();
					for (const UEdGraphPin* Pin : Call->Pins)
					{
						if (Pin && Pin->Direction == EGPD_Input)
						{
							Identity += TEXT("|") + Pin->PinName.ToString() + TEXT("=") + Pin->DefaultValue;
						}
					}
					Fingerprints.Add(FName(*Call->GetFunctionName()), Identity);
				}
			}
		}
		return Fingerprints;
	};
	auto Constants = [](UNiagaraSystem* System)
	{
		TArray<FString> Facts;
		DescribeSystemFacts(System, Facts);
		Facts.RemoveAll([](const FString& Fact) { return !Fact.StartsWith(TEXT("ri ")); });
		Facts.Sort();
		return Facts;
	};
	const auto Original = Nodes(Initial.System);
	const auto OriginalValues = Constants(Initial.System);
	TestTrue(TEXT("aliased nodes present"), Original.Contains(TEXT("Friction")) && Original.Contains(TEXT("Downward")));
	const FStackAddress Stack = FStackAddress(Initial.System).WithEmitter(TEXT("Motes"))
		.WithScript(FNiagaraAdapter::ScriptNameForStack(EStackKind::ParticleUpdate));
	TArray<FString> Errors;
	FScriptStackInfo Before;
	if (!FNiagaraAdapter::GetScriptStackInfo(Stack, Before, Errors) || !TestEqual(TEXT("three calls"), Before.Modules.Num(), 3))
	{
		AddError(FString::Join(Errors, TEXT(" | ")));
		return false;
	}
	const FNiagaraAdapter::FModuleMove Duplicate{ Before.Modules[0].ModuleName, Before.Modules[0].Script, FGuid(), true };
	TestFalse(TEXT("reject a duplicate alias"), FNiagaraAdapter::ReorderModules(Stack,
		{ TEXT("Downward"), TEXT("Friction"), TEXT("Integrate") }, { Duplicate, Duplicate, Duplicate }, Errors));
	TestFalse(TEXT("rejection explains fallback"), Errors.IsEmpty());
	TestTrue(TEXT("refusal preserves graph"), Original.OrderIndependentCompareEqual(Nodes(Initial.System)));

	const FGenerateResult Moved = Build(Drag + Gravity, true);
	if (!Moved.bSucceeded || !TestTrue(TEXT("same live system"), Moved.System == Initial.System)
		|| !TestTrue(*Moved.Incremental.ToString(), Moved.Incremental.bApplied)) { return false; }
	TestTrue(TEXT("nodes, versions and static pins unchanged"), Original.OrderIndependentCompareEqual(Nodes(Moved.System)));
	TestTrue(TEXT("rapid values unchanged"), OriginalValues == Constants(Moved.System));
	FScriptStackInfo After;
	Errors.Reset();
	if (!FNiagaraAdapter::GetScriptStackInfo(Stack, After, Errors) || !TestEqual(TEXT("three after"), After.Modules.Num(), 3))
	{
		AddError(FString::Join(Errors, TEXT(" | ")));
		return false;
	}
	TestEqual(TEXT("first moved"), After.Modules[0].ModuleName, FName(TEXT("Friction")));
	TestFalse(TEXT("moved disabled module stays disabled"), After.Modules[0].bEnabled);
	TestEqual(TEXT("second moved"), After.Modules[1].ModuleName, FName(TEXT("Downward")));
	TestEqual(TEXT("solver remains last"), After.Modules[2].ModuleName, FName(TEXT("Integrate")));
	return true;
}

#endif
