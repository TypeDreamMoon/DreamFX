#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Decompiler/DreamFXDecompiler.h"
#include "Diff/DreamFXAssetFacts.h"
#include "DreamFXParser.h"
#include "Generation/DreamFXGenerator.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeExit.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraEmitterInstance.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemInstance.h"
#include "NiagaraWorldManager.h"
#include "PreviewScene.h"
#include "UObject/GCObjectScopeGuard.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::EventPairTests
{
	// Use the CPU VM directly. Components refuse activation in non-rendering commandlets.
	bool CheckFirstBatch(FAutomationTestBase& Test, UNiagaraSystem& System, int32 Expected)
	{
		FPreviewScene Scene(FPreviewScene::ConstructionValues().SetTransactional(false));
		UWorld* World = Scene.GetWorld();
		FNiagaraSystemInstancePtr Instance;
		if (!World || !FNiagaraWorldManager::Get(World)
			|| !FNiagaraSystemInstance::AllocateSystemInstance(Instance, *World, System) || !Instance)
		{
			Test.AddError(TEXT("Could not create a Niagara CPU simulation."));
			return false;
		}
		ON_SCOPE_EXIT
		{
			Instance->Deactivate(true);
			FNiagaraSystemInstance::DeallocateSystemInstance(Instance);
		};
		Instance->Init(/*bInForceSolo=*/true);
		Instance->Activate();
		for (int32 Frame = 0; Frame < 12; ++Frame)
		{
			Instance->AdvanceSimulation(1, 1.f / 60.f);
			Instance->WaitForConcurrentTickAndFinalize();
			int32 Receiver = 0;
			int32 Source = 0;
			for (const FNiagaraEmitterInstanceRef& Emitter : Instance->GetEmitters())
			{
				const FName Name = Emitter->GetEmitterHandle().GetName();
				if (Name == TEXT("Receiver")) { Receiver = Emitter->GetNumParticles(); }
				if (Name == TEXT("Source")) { Source = Emitter->GetNumParticles(); }
			}
			if (Receiver > 0)
			{
				Test.AddInfo(FString::Printf(TEXT("First event batch at frame %d: source=%d receiver=%d expected=%d"),
					Frame, Source, Receiver, Expected));
				return Test.TestEqual(TEXT("deterministic three-particle source"), Source, 3)
					&& Test.TestEqual(TEXT("first received batch"), Receiver, Expected);
			}
		}
		Test.AddError(TEXT("Receiver did not spawn within 12 fixed ticks."));
		return false;
	}

	const FVersionedNiagaraEmitterData* ReceiverData(UNiagaraSystem* System)
	{
		for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
		{
			if (Handle.GetName() == TEXT("Receiver")) { return Handle.GetEmitterData(); }
		}
		return nullptr;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXEventPairTest, "DreamFX.Events.Pair",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXEventPairTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::EventPairTests;
	const auto Plugin = IPluginManager::Get().FindPlugin(TEXT("DreamFX"));
	if (!TestTrue(TEXT("plugin available"), Plugin.IsValid())) { return false; }
	const FString File = Plugin->GetBaseDir() / TEXT("Tests/Corpus/RoundTrip/EventHandlerPair.dfs");
	FString Text;
	if (!TestTrue(TEXT("read S07"), FFileHelper::LoadFileToString(Text, *File))) { return false; }
	Text.ReplaceInline(TEXT("Corpus/NS_EventHandlerPair"),
		*(TEXT("Corpus/NS_PairTest_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	FDocument Document;
	FDiagnosticSink Diagnostics;
	if (!FParser::ParseText(Text, File, Document, Diagnostics))
	{
		AddError(Diagnostics.FormatAll());
		return false;
	}
	if (!TestEqual(TEXT("two emitters"), Document.Emitters.Num(), 2)) { return false; }
	TArray<FStack>& Stacks = Document.Emitters[0].Stacks;
	const int32 First = Stacks.IndexOfByPredicate([](const FStack& Stack) { return Stack.Kind == EStackKind::EventHandler; });
	if (First < 0 || !Stacks.IsValidIndex(First + 1) || Stacks[First + 1].Kind != EStackKind::EventHandler)
	{
		AddError(TEXT("Expected two consecutive OnEvent blocks in Receiver."));
		return false;
	}
	const FGuid Front = Stacks[First].Handler.UsageId;
	const FGuid Back = Stacks[First + 1].Handler.UsageId;
	FGenerateOptions Options;
	Options.bSave = false;
	Options.bForce = true;
	int32 Revision = 0;
	auto Build = [&]()
	{
		Diagnostics.Reset();
		Document.SourceHash = HashSourceText(Text + FString::FromInt(++Revision));
		return FGenerator::Generate(Document, Options, Diagnostics);
	};
	FGenerateResult Built = Build();
	if (!Built.bSucceeded || !Built.System) { AddError(Diagnostics.FormatAll()); return false; }
	UNiagaraSystem* System = Built.System;
	FGCObjectScopeGuard Guard(System);
	const FVersionedNiagaraEmitterData* Data = ReceiverData(System);
	if (!Data || !TestEqual(TEXT("both scripts"), Data->EventHandlerScriptProps.Num(), 2)) { return false; }
	UNiagaraScript* FrontScript = Data->EventHandlerScriptProps[0].Script;
	UNiagaraScript* BackScript = Data->EventHandlerScriptProps[1].Script;
	if (!TestNotNull(TEXT("front"), FrontScript) || !TestNotNull(TEXT("back"), BackScript)) { return false; }
	TestEqual(TEXT("front id"), FrontScript->GetUsageId(), Front);
	TestEqual(TEXT("back id"), BackScript->GetUsageId(), Back);
	if (!CheckFirstBatch(*this, *System, 9)) { return false; }

	TArray<FString> Before;
	DescribeSystemFacts(System, Before);
	Before.Sort();
	const bool bDirty = System->GetOutermost()->IsDirty();
	const FDecompileResult Export = FDecompiler::Decompile(System, TEXT("Plugin.DreamFX"), Diagnostics);
	TestTrue(TEXT("read both event stacks without gaps"), Export.bSucceeded && Export.UnsupportedFeatures.IsEmpty());
	TestTrue(TEXT("both event identifiers exported"), Export.Source.Contains(Front.ToString(EGuidFormats::Digits))
		&& Export.Source.Contains(Back.ToString(EGuidFormats::Digits)));
	TestEqual(TEXT("export leaves original dirty state alone"), System->GetOutermost()->IsDirty(), bDirty);
	TestEqual(TEXT("read preserves first id"), FrontScript->GetUsageId(), Front);
	TestEqual(TEXT("read preserves second id"), BackScript->GetUsageId(), Back);

	// A corrupt duplicate id must be caught before the editor builds stack views.
	BackScript->SetUsageId(Front);
	FDiagnosticSink DuplicateDiagnostics;
	const auto Invalid = FDecompiler::Decompile(System, TEXT("Plugin.DreamFX"), DuplicateDiagnostics);
	BackScript->SetUsageId(Back);
	TestFalse(TEXT("duplicate native id rejected"), Invalid.bSucceeded);
	TestTrue(TEXT("duplicate explains the failure"), DuplicateDiagnostics.FormatAll().Contains(TEXT("DFX5204")));

	Options.bIncremental = true;
	Stacks[First + 1].Handler.Source = TEXT("Missing");
	Built = Build();
	TestFalse(TEXT("dangling emitter rejected"), Built.bSucceeded);
	TestTrue(TEXT("named failure"), Diagnostics.FormatAll().Contains(TEXT("DFX5201")));
	TArray<FString> After;
	DescribeSystemFacts(System, After);
	After.Sort();
	TestTrue(TEXT("bad source left the asset intact"), Before == After);
	Stacks[First + 1].Handler.Source = TEXT("Source");
	Stacks[First + 1].Handler.SpawnNumber = 3;
	auto Rebuild = [&]()
	{
		Built = Build();
		if (!Built.bSucceeded || Built.System != System || !Built.Incremental.bApplied)
		{
			AddError(Built.Incremental.ToString() + TEXT(" ") + Diagnostics.FormatAll());
			return false;
		}
		Data = ReceiverData(System);
		return TestNotNull(TEXT("receiver after incremental edit"), Data);
	};
	if (!Rebuild() || !TestEqual(TEXT("two after recovery"), Data->EventHandlerScriptProps.Num(), 2)) { return false; }
	TestEqual(TEXT("first spawn unchanged"), Data->EventHandlerScriptProps[0].SpawnNumber, 1u);
	TestEqual(TEXT("second spawn changed"), Data->EventHandlerScriptProps[1].SpawnNumber, 3u);
	TestTrue(TEXT("independent facts detect changed count"), [&]()
	{
		TArray<FString> Facts;
		DescribeSystemFacts(System, Facts);
		return Facts.ContainsByPredicate([](const FString& Fact)
		{
			return Fact.Contains(TEXT("Receiver event handler: [1]")) && Fact.Contains(TEXT("spawn=3 max=3 initial=0"));
		});
	}());
	Stacks.Swap(First, First + 1);
	if (!Rebuild() || !TestEqual(TEXT("two after swap"), Data->EventHandlerScriptProps.Num(), 2)) { return false; }
	TestTrue(TEXT("script objects follow reordered identities"), Data->EventHandlerScriptProps[0].Script == BackScript
		&& Data->EventHandlerScriptProps[1].Script == FrontScript);
	if (!CheckFirstBatch(*this, *System, 12)) { return false; }
	Stacks.RemoveAt(First);
	if (!Rebuild() || !TestEqual(TEXT("one after removal"), Data->EventHandlerScriptProps.Num(), 1)) { return false; }
	TestTrue(TEXT("surviving script reused"), Data->EventHandlerScriptProps[0].Script == FrontScript);
	if (!CheckFirstBatch(*this, *System, 3)) { return false; }

	// Simulate an editor-authored identity absent from both the previous plan and
	// current source. A force build must not silently remove it.
	const FStackAddress Address = FStackAddress(System).WithEmitter(TEXT("Receiver"));
	const FGuid Unclaimed = FGuid::NewGuid();
	TArray<FString> Errors;
	if (!TestTrue(TEXT("author a native handler id"),
		FNiagaraAdapter::RekeyEventHandler(Address, Front, Unclaimed, Errors))) { return false; }
	Options.bIncremental = false;
	Built = Build();
	TestFalse(TEXT("forced overwrite of unclaimed native id refused"), Built.bSucceeded);
	TestTrue(TEXT("ownership refusal explained"), Diagnostics.FormatAll().Contains(TEXT("DFX5203")));
	TestEqual(TEXT("native script untouched"), FrontScript->GetUsageId(), Unclaimed);
	Stacks[First].Handler.UsageId = Unclaimed;
	Built = Build();
	if (!Built.bSucceeded) { AddError(Diagnostics.FormatAll()); return false; }
	Data = ReceiverData(System);
	return Data && TestEqual(TEXT("explicit matching source reclaims the group"), Data->EventHandlerScriptProps.Num(), 1)
		&& TestEqual(TEXT("matching native identity retained"), Data->EventHandlerScriptProps[0].Script->GetUsageId(), Unclaimed);
}

#endif
