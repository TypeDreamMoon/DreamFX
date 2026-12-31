#include "Misc/AutomationTest.h"
#include "Misc/EngineVersionComparison.h"

#if WITH_AUTOMATION_TESTS

#if !UE_VERSION_OLDER_THAN(5, 8, 0)
#include "DreamFXSupportTestPackages.h"
#include "Editor.h"
#include "ScopedTransaction.h"
#include "UObject/ReferenceChainSearch.h"
#endif
#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Decompiler/DreamFXDecompiler.h"
#include "Diff/DreamFXAssetFacts.h"
#include "DreamFXParser.h"
#include "Engine/World.h"
#include "FXSystem.h"
#include "Generation/DreamFXGenerator.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeExit.h"
#include "NiagaraComponent.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraEmitterInstance.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemInstance.h"
#include "NiagaraSystemInstanceController.h"
#include "PreviewScene.h"
#include "UObject/GCObjectScopeGuard.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::EventPairTests
{
	// A CPU VM still needs UNiagaraSystem::IsReadyToRunInternal(), which
	// refuses all systems when CanEverRender() is false, including -NullRHI.
	bool CheckFirstBatch(FAutomationTestBase& Test, UNiagaraSystem& System, int32 Expected)
	{
		if (!FApp::CanEverRender())
		{
			Test.AddError(TEXT("A rendering RHI is required for Niagara simulation, including CPU emitters."));
			return false;
		}
		System.WaitForCompilationComplete(/*bIncludingGPUShaders=*/false, /*bShowProgress=*/false);
		if (!System.IsValid() || !System.IsReadyToRun())
		{
			Test.AddError(TEXT("The compiled Niagara system is not ready for simulation."));
			return false;
		}
		FPreviewScene Scene(FPreviewScene::ConstructionValues().SetTransactional(false));
		UWorld* World = Scene.GetWorld();
		if (!Test.TestTrue(TEXT("S07 has a private preview scene"), World && World->Scene)) { return false; }
		if (!World->FXSystem)
		{
			World->FXSystem = FFXSystemInterface::Create(World->GetFeatureLevel(), World->Scene);
		}
		if (!World->FXSystem) { Test.AddError(TEXT("S07 could not initialize preview FX.")); return false; }

		// Bind the component's override store and owner parameters as normal play does.
		// A bare system instance has neither, and can complete on the very first tick.
		UNiagaraComponent* Component = NewObject<UNiagaraComponent>(World);
		Component->SetAutoActivate(false);
		Component->SetForceSolo(true);
		Component->SetAllowScalability(false);
		Component->SetAsset(&System);
		Scene.AddComponent(Component, FTransform::Identity);
		ON_SCOPE_EXIT
		{
			// The next edit rebuilds this exact asset. Release all bindings before
			// leaving the preview world so it cannot keep a previous simulation live.
			Component->DeactivateImmediate();
			Component->SetAsset(nullptr);
			Scene.RemoveComponent(Component);
		};
		Component->Activate(true);
		if (!Test.TestTrue(TEXT("S07 Niagara component activated"), Component->IsActive())) { return false; }

		FString History;
		for (int32 Frame = 0; Frame < 12; ++Frame)
		{
			Component->AdvanceSimulation(1, 1.f / 60.f);
			const auto Controller = Component->GetSystemInstanceController();
			if (!Controller || !Controller->IsValid() || !Controller->IsSolo())
			{
				Test.AddError(FString::Printf(TEXT("S07 lost its solo controller at frame %d.%s"), Frame, *History));
				return false;
			}
			Controller->WaitForConcurrentTickAndFinalize();
			const FNiagaraSystemInstance* Instance = Controller->IsValid() && Controller->IsSolo()
				? Controller->GetSoloSystemInstance() : nullptr;
			if (!Instance || Instance->GetEmitters().Num() != 2)
			{
				Test.AddError(FString::Printf(TEXT("S07 needs two live emitters at frame %d.%s"), Frame, *History));
				return false;
			}
			History += FString::Printf(TEXT(" age=%.4f"), Instance->GetAge());
			int32 Receiver = INDEX_NONE;
			int32 Source = INDEX_NONE;
			for (const FNiagaraEmitterInstanceRef& Emitter : Instance->GetEmitters())
			{
				const FName Name = Emitter->GetEmitterHandle().GetName();
				History += FString::Printf(TEXT(" [%d %s state=%d n=%d]"), Frame, *Name.ToString(),
					static_cast<int32>(Emitter->GetExecutionState()), Emitter->GetNumParticles());
				if (Name == TEXT("Receiver")) { Receiver = Emitter->GetNumParticles(); }
				if (Name == TEXT("Source")) { Source = Emitter->GetNumParticles(); }
			}
			if (Receiver == INDEX_NONE || Source == INDEX_NONE)
			{
				Test.AddError(TEXT("Missing named receiver or source.") + History);
				return false;
			}
			if (Receiver > 0)
			{
				Test.AddInfo(FString::Printf(TEXT("First event batch at frame %d: source=%d receiver=%d expected=%d"),
					Frame, Source, Receiver, Expected));
				return Test.TestEqual(TEXT("deterministic three-particle source"), Source, 3)
					&& Test.TestEqual(TEXT("first received batch"), Receiver, Expected);
			}
		}
		Test.AddError(TEXT("Receiver did not spawn within 12 fixed ticks.") + History);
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

static bool RunEventPairChecks(FAutomationTestBase& Test, bool bSimulate)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::EventPairTests;
	const auto Plugin = IPluginManager::Get().FindPlugin(TEXT("DreamFX"));
	if (!Test.TestTrue(TEXT("plugin available"), Plugin.IsValid())) { return false; }
	const FString File = Plugin->GetBaseDir() / TEXT("Tests/Corpus/RoundTrip/EventHandlerPair.dfs");
	FString Text;
	if (!Test.TestTrue(TEXT("read S07"), FFileHelper::LoadFileToString(Text, *File))) { return false; }
	Text.ReplaceInline(TEXT("Corpus/NS_EventHandlerPair"),
		*(TEXT("Corpus/NS_PairTest_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	FDocument Document;
	FDiagnosticSink Diagnostics;
	if (!FParser::ParseText(Text, File, Document, Diagnostics))
	{
		Test.AddError(Diagnostics.FormatAll());
		return false;
	}
	if (!Test.TestEqual(TEXT("two emitters"), Document.Emitters.Num(), 2)) { return false; }
	TArray<FStack>& Stacks = Document.Emitters[0].Stacks;
	const int32 First = Stacks.IndexOfByPredicate([](const FStack& Stack) { return Stack.Kind == EStackKind::EventHandler; });
	if (First < 0 || !Stacks.IsValidIndex(First + 1) || Stacks[First + 1].Kind != EStackKind::EventHandler)
	{
		Test.AddError(TEXT("Expected two consecutive OnEvent blocks in Receiver."));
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
	if (!Built.bSucceeded || !Built.System) { Test.AddError(Diagnostics.FormatAll()); return false; }
	UNiagaraSystem* System = Built.System;
	FGCObjectScopeGuard Guard(System);
	const FVersionedNiagaraEmitterData* Data = ReceiverData(System);
	if (!Data || !Test.TestEqual(TEXT("both scripts"), Data->EventHandlerScriptProps.Num(), 2)) { return false; }
	UNiagaraScript* FrontScript = Data->EventHandlerScriptProps[0].Script;
	UNiagaraScript* BackScript = Data->EventHandlerScriptProps[1].Script;
	if (!Test.TestNotNull(TEXT("front"), FrontScript) || !Test.TestNotNull(TEXT("back"), BackScript)) { return false; }
	Test.TestEqual(TEXT("front id"), FrontScript->GetUsageId(), Front);
	Test.TestEqual(TEXT("back id"), BackScript->GetUsageId(), Back);
	if (bSimulate && !CheckFirstBatch(Test, *System, 9)) { return false; }

	TArray<FString> Before;
	DescribeSystemFacts(System, Before);
	Before.Sort();
	const bool bDirty = System->GetOutermost()->IsDirty();
	const FDecompileResult Export = FDecompiler::Decompile(System, TEXT("Plugin.DreamFX"), Diagnostics);
	Test.TestTrue(TEXT("read both event stacks without gaps"), Export.bSucceeded && Export.UnsupportedFeatures.IsEmpty());
	Test.TestTrue(TEXT("both event identifiers exported"), Export.Source.Contains(Front.ToString(EGuidFormats::Digits))
		&& Export.Source.Contains(Back.ToString(EGuidFormats::Digits)));
	Test.TestEqual(TEXT("export leaves original dirty state alone"), System->GetOutermost()->IsDirty(), bDirty);
	Test.TestEqual(TEXT("read preserves first id"), FrontScript->GetUsageId(), Front);
	Test.TestEqual(TEXT("read preserves second id"), BackScript->GetUsageId(), Back);

	// A corrupt duplicate id must be caught before the editor builds stack views.
	BackScript->SetUsageId(Front);
	FDiagnosticSink DuplicateDiagnostics;
	const auto Invalid = FDecompiler::Decompile(System, TEXT("Plugin.DreamFX"), DuplicateDiagnostics);
	BackScript->SetUsageId(Back);
	Test.TestFalse(TEXT("duplicate native id rejected"), Invalid.bSucceeded);
	Test.TestTrue(TEXT("duplicate explains the failure"), DuplicateDiagnostics.FormatAll().Contains(TEXT("DFX5204")));

	Options.bIncremental = true;
	Stacks[First + 1].Handler.Source = TEXT("Missing");
	Built = Build();
	Test.TestFalse(TEXT("dangling emitter rejected"), Built.bSucceeded);
	Test.TestTrue(TEXT("named failure"), Diagnostics.FormatAll().Contains(TEXT("DFX5201")));
	TArray<FString> After;
	DescribeSystemFacts(System, After);
	After.Sort();
	Test.TestTrue(TEXT("bad source left the asset intact"), Before == After);
	Stacks[First + 1].Handler.Source = TEXT("Source");
	Stacks[First + 1].Handler.SpawnNumber = 3;
	auto Rebuild = [&]()
	{
		Built = Build();
		if (!Built.bSucceeded || Built.System != System || !Built.Incremental.bApplied)
		{
			Test.AddError(Built.Incremental.ToString() + TEXT(" ") + Diagnostics.FormatAll());
			return false;
		}
		Data = ReceiverData(System);
		return Test.TestNotNull(TEXT("receiver after incremental edit"), Data);
	};
	if (!Rebuild() || !Test.TestEqual(TEXT("two after recovery"), Data->EventHandlerScriptProps.Num(), 2)) { return false; }
	Test.TestEqual(TEXT("first spawn unchanged"), Data->EventHandlerScriptProps[0].SpawnNumber, 1u);
	Test.TestEqual(TEXT("second spawn changed"), Data->EventHandlerScriptProps[1].SpawnNumber, 3u);
	Test.TestTrue(TEXT("independent facts detect changed count"), [&]()
	{
		TArray<FString> Facts;
		DescribeSystemFacts(System, Facts);
		return Facts.ContainsByPredicate([](const FString& Fact)
		{
			return Fact.Contains(TEXT("Receiver event handler: [1]")) && Fact.Contains(TEXT("spawn=3 max=3 initial=0"));
		});
	}());
	Stacks.Swap(First, First + 1);
	if (!Rebuild() || !Test.TestEqual(TEXT("two after swap"), Data->EventHandlerScriptProps.Num(), 2)) { return false; }
	Test.TestTrue(TEXT("script objects follow reordered identities"), Data->EventHandlerScriptProps[0].Script == BackScript
		&& Data->EventHandlerScriptProps[1].Script == FrontScript);
	if (bSimulate && !CheckFirstBatch(Test, *System, 12)) { return false; }
	Stacks.RemoveAt(First);
	if (!Rebuild() || !Test.TestEqual(TEXT("one after removal"), Data->EventHandlerScriptProps.Num(), 1)) { return false; }
	Test.TestTrue(TEXT("surviving script reused"), Data->EventHandlerScriptProps[0].Script == FrontScript);
	if (bSimulate && !CheckFirstBatch(Test, *System, 3)) { return false; }

	// Simulate an editor-authored identity absent from both the previous plan and
	// current source. A force build must not silently remove it.
	const FStackAddress Address = FStackAddress(System).WithEmitter(TEXT("Receiver"));
	const FGuid Unclaimed = FGuid::NewGuid();
	TArray<FString> Errors;
	if (!Test.TestTrue(TEXT("author a native handler id"),
		FNiagaraAdapter::RekeyEventHandler(Address, Front, Unclaimed, Errors))) { return false; }
	Options.bIncremental = false;
	Built = Build();
	Test.TestFalse(TEXT("forced overwrite of unclaimed native id refused"), Built.bSucceeded);
	Test.TestTrue(TEXT("ownership refusal explained"), Diagnostics.FormatAll().Contains(TEXT("DFX5203")));
	Test.TestEqual(TEXT("native script untouched"), FrontScript->GetUsageId(), Unclaimed);
	Stacks[First].Handler.UsageId = Unclaimed;
	Built = Build();
	if (!Built.bSucceeded) { Test.AddError(Diagnostics.FormatAll()); return false; }
	Data = ReceiverData(System);
	return Data && Test.TestEqual(TEXT("explicit matching source reclaims the group"), Data->EventHandlerScriptProps.Num(), 1)
		&& Test.TestEqual(TEXT("matching native identity retained"), Data->EventHandlerScriptProps[0].Script->GetUsageId(), Unclaimed);
}

#if !UE_VERSION_OLDER_THAN(5, 8, 0)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXPersistEventPair, "DreamFX.Events.PersistedPair",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXPersistEventPair::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::EventPairTests;
	const auto Plugin = IPluginManager::Get().FindPlugin(TEXT("DreamFX"));
	if (!TestTrue(TEXT("plugin available"), Plugin.IsValid())) { return false; }
	const FString File = Plugin->GetBaseDir() / TEXT("Tests/Corpus/RoundTrip/EventHandlerPair.dfs");
	FString Original;
	if (!TestTrue(TEXT("read S07"), FFileHelper::LoadFileToString(Original, *File))) { return false; }
	const FString Directory = TEXT("/Game/DreamFXAutomation/Events_") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT("/");
	const FString Target = Directory + TEXT("NS_Receiver");
	const FString Path = Target + TEXT(".NS_Receiver");
	SupportTests::FCreatedPackages Owned(*this, Directory);
	if (FindPackage(nullptr, *Target) || FPackageName::DoesPackageExist(Target)) { AddError(TEXT("Occupied fixture.")); return false; }
	FString Source = Original.Replace(TEXT("Root=\"Plugin.DreamFX\""), TEXT("Root=\"Game\""));
	Source = Source.Replace(TEXT("Corpus/NS_EventHandlerPair"), *Target.RightChop(6));
	FGenerateOptions Options;
	Options.bForce = Options.bSave = true;
	FDocument Doc;
	FDiagnosticSink Sink;
	if (!FParser::ParseText(Source, File, Doc, Sink)) { AddError(Sink.FormatAll()); return false; }
	if (Doc.Emitters.Num() != 2) { return false; }
	auto& Stacks = Doc.Emitters[0].Stacks;
	const int32 Index = Stacks.IndexOfByPredicate([](const FStack& Item) { return Item.Kind == EStackKind::EventHandler; });
	if (Index < 0 || !Stacks.IsValidIndex(Index + 1)) { return false; }
	const FGuid Front = Stacks[Index].Handler.UsageId, Back = Stacks[Index + 1].Handler.UsageId;
	TArray<FString> PairFacts;
	for (int32 Step = 0; Step < 3; ++Step)
	{
		if (Step == 1)
		{
			Stacks[Index + 1].Handler.SpawnNumber = 3;
			Stacks.Swap(Index, Index + 1);
		}
		if (Step == 2) { Stacks.RemoveAt(Index); }
		Options.bIncremental = Step > 0;
		Doc.SourceHash = HashSourceText(Source + FString::FromInt(Step));
		Sink.Reset();
		// Niagara's external setters open editor transactions. Contain them inside
		// this fixture's own record so cold unload need not reset anyone's history.
		if (!GEditor || GEditor->IsTransactionActive() || GUndo)
		{
			AddError(TEXT("A clean editor transaction boundary is required."));
			return false;
		}
		FScopedTransaction FixtureRecord(FText::FromString(TEXT("DreamFX isolated event reload test")));
		if (!FixtureRecord.IsOutstanding()) { AddError(TEXT("Could not isolate the event test.")); return false; }
		const FGenerateResult Built = FGenerator::Generate(Doc, Options, Sink);
		FixtureRecord.Cancel();
		if (!Built.bSucceeded || !Built.System || Built.System->GetPathName() != Path)
		{
			AddError(Sink.FormatAll() + TEXT(" Intended target: ") + Path);
			return false;
		}
		if (!Owned.Record(Target, Step > 0)) { return false; }
		const auto EventFacts = [](UNiagaraSystem* System)
		{
			TArray<FString> Facts;
			DescribeSystemFacts(System, Facts);
			Facts.RemoveAll([](const FString& Row)
			{
				return !Row.Contains(TEXT("Receiver event handler:")) && !Row.Contains(TEXT("FrontReceive")) && !Row.Contains(TEXT("BackReceive"));
			});
			Facts.Sort();
			return Facts;
		};
		PairFacts = EventFacts(Built.System);
		TWeakObjectPtr<UNiagaraSystem> Old(Built.System);
		if (!Owned.Unload({Target}) || !TestFalse(TEXT("prior system was released"), Old.IsValid()))
		{
			if (Old.IsValid())
			{
				FReferenceChainSearch Held(Old.Get(), EReferenceChainSearchMode::Shortest | EReferenceChainSearchMode::PrintResults);
				AddError(FString::Printf(TEXT("Event fixture retained on pass %d."), Step));
			}
			return false;
		}
		auto* Reloaded = LoadObject<UNiagaraSystem>(nullptr, *Path, nullptr, LOAD_NoRedirects);
		if (!TestNotNull(TEXT("read saved pair"), Reloaded)) { return false; }
		Reloaded->WaitForCompilationComplete(false, false);
		const auto* Data = ReceiverData(Reloaded);
		if (!Data || !TestEqual(TEXT("handler count"), Data->EventHandlerScriptProps.Num(), Step == 2 ? 1 : 2)) { return false; }
		const auto& Handlers = Data->EventHandlerScriptProps;
		const auto* Producer = Reloaded->GetEmitterHandles().FindByPredicate([](const auto& H) { return H.GetName() == TEXT("Source"); });
		if (!TestNotNull(TEXT("source handle"), Producer)) { return false; }
		for (int32 I = 0; I < Handlers.Num(); ++I)
		{
			const auto& Handler = Handlers[I];
			const bool bFront = I == (Step == 1 ? 1 : 0);
			if (!TestNotNull(TEXT("persistent handler script"), Handler.Script.Get())) { return false; }
			TestEqual(TEXT("ordered script identity"), Handler.Script->GetUsageId(), bFront ? Front : Back);
			TestEqual(TEXT("producer identity"), Handler.SourceEmitterID, Producer->GetId());
			TestEqual(TEXT("exact payload count"), Handler.SpawnNumber, bFront ? 1u : (Step == 1 ? 3u : 2u));
		}
		TestTrue(TEXT("independent event facts unchanged on reload"), !PairFacts.IsEmpty() && PairFacts == EventFacts(Reloaded));
		Sink.Reset();
		const FDecompileResult Export = FDecompiler::Decompile(Reloaded, TEXT("Game"), Sink);
		TestTrue(TEXT("re-export has no gaps"), Export.bSucceeded && Export.UnsupportedFeatures.IsEmpty());
		TestTrue(TEXT("survivor exported"), Export.Source.Contains(Front.ToString(EGuidFormats::Digits)));
		TestEqual(TEXT("second identity present until deletion"), Export.Source.Contains(Back.ToString(EGuidFormats::Digits)), Step < 2);
	}
	return true;
}
#endif

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXEventPairTest, "DreamFX.Events.Pair",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXEventPairTest::RunTest(const FString& Parameters)
{
	AddInfo(TEXT("S07 structural and recovery checks. Live particle counts are verified by DreamFX.Events.PairRuntime."));
	return RunEventPairChecks(*this, false);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXEventPairRuntimeTest, "DreamFX.Events.PairRuntime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FDreamFXEventPairRuntimeTest::RunTest(const FString& Parameters)
{
	return RunEventPairChecks(*this, true);
}

#endif
