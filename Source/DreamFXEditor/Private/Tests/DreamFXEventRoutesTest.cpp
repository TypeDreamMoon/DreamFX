#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Decompiler/DreamFXDecompiler.h"
#include "DreamFXParser.h"
#include "Generation/DreamFXGenerator.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "UObject/GCObjectScopeGuard.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXEventRoutesTest, "DreamFX.Events.Routes",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXEventRoutesTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	const FString Asset = TEXT("DreamFXAutomation/NS_Routes_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Text = FString::Printf(TEXT(R"DFS(
System(Name="%s", Root="Game")
{
    Emitter Receiver
    {
        ParticleSpawn = { V2/InitializeParticle(); }
        OnEvent(Id=First, Source=Origin, Event=LocationEvent, Mode=SpawnedParticles, SpawnNumber=1) = {
            ReceiveLocationEvent();
        }
        OnEvent(Id=Second, Source=Copy, Event=LocationEvent, Mode=SpawnedParticles, SpawnNumber=2) = {
            disabled ReceiveLocationEvent();
        }
    }
    Emitter Origin
    {
        Settings = { RequiresPersistentIDs=true; }
        ParticleSpawn = { V2/InitializeParticle(); }
        ParticleUpdate = { SolveForcesAndVelocity(); GenerateLocationEvent(); }
        OnEvent(Id=First, Source=`<none>`, Event=LocationEvent, Mode=EveryParticle) = { ReceiveLocationEvent(); }
    }
    Emitter Copy
    {
        Settings = { RequiresPersistentIDs=true; }
        ParticleSpawn = { V2/InitializeParticle(); }
        ParticleUpdate = { SolveForcesAndVelocity(); GenerateLocationEvent(); }
    }
}
)DFS"), *Asset);
	auto Build = [&](const FString& Source)
	{
		FDocument Document;
		FDiagnosticSink Diagnostics;
		FGenerateOptions Options;
		Options.bForce = true;
		Options.bSave = false;
		FGenerateResult Result;
		if (FParser::ParseText(Source, TEXT("EventRoutes.dfs"), Document, Diagnostics))
		{
			Result = FGenerator::Generate(Document, Options, Diagnostics);
		}
		if (!Result.bSucceeded) { AddError(Diagnostics.FormatAll()); }
		return Result;
	};
	const FGenerateResult Original = Build(Text);
	if (!Original.bSucceeded || !Original.System) { return false; }
	UNiagaraSystem* System = Original.System;
	FGCObjectScopeGuard Guard(System);
	auto Handle = [System](FName Name)
	{
		return System->GetEmitterHandles().FindByPredicate(
			[Name](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetName() == Name; });
	};
	auto Check = [&](FName Other)
	{
		const auto* A = Handle(TEXT("Origin"));
		const auto* B = Handle(Other);
		const auto* C = Handle(TEXT("Receiver"));
		if (!A || !B || !C || !A->GetEmitterData() || !C->GetEmitterData())
		{
			AddError(TEXT("Missing event source or receiver."));
			return false;
		}
		const auto& Handlers = C->GetEmitterData()->EventHandlerScriptProps;
		const auto& Own = A->GetEmitterData()->EventHandlerScriptProps;
		if (!TestEqual(TEXT("two cross-emitter handlers"), Handlers.Num(), 2)
			|| !TestEqual(TEXT("one self event"), Own.Num(), 1)) { return false; }
		TestEqual(TEXT("first source"), Handlers[0].SourceEmitterID, A->GetId());
		TestEqual(TEXT("second source"), Handlers[1].SourceEmitterID, B->GetId());
		TestFalse(TEXT("self event uses invalid source id"), Own[0].SourceEmitterID.IsValid());
		TestEqual(TEXT("same alias in different emitters is scoped"), Handlers[0].Script->GetUsageId(), Own[0].Script->GetUsageId());
		return true;
	};
	if (!Check(TEXT("Copy"))) { return false; }
	const auto Renamed = Build(Text.Replace(TEXT("Copy"), TEXT("Renamed")));
	if (!Renamed.bSucceeded || Renamed.System != System || !Check(TEXT("Renamed"))) { return false; }
	TestNull(TEXT("old source retired"), Handle(TEXT("Copy")));

	FDiagnosticSink ExportDiagnostics;
	const auto Export = FDecompiler::Decompile(System, TEXT("Game"), ExportDiagnostics);
	if (!TestTrue(TEXT("export named and self routes"), Export.bSucceeded)) { return false; }
	TestTrue(TEXT("updated name in exported binding"), Export.Source.Contains(TEXT("Source = Renamed")));
	TestTrue(TEXT("self token preserved"), Export.Source.Contains(TEXT("`<none>`")));
	FDocument ReadBack;
	if (!FParser::ParseText(Export.Source, TEXT("RoutesReadback.dfs"), ReadBack, ExportDiagnostics))
	{
		AddError(ExportDiagnostics.FormatAll());
		return false;
	}
	const auto* ParsedReceiver = ReadBack.Emitters.FindByPredicate(
		[](const FEmitter& Entry) { return Entry.Name == TEXT("Receiver"); });
	const auto* Disabled = ParsedReceiver ? ParsedReceiver->Stacks.FindByPredicate([](const FStack& Entry)
	{
		return Entry.Kind == EStackKind::EventHandler && Entry.Handler.Source == TEXT("Renamed");
	}) : nullptr;
	TestTrue(TEXT("disabled receiver module remains disabled"),
		Disabled && Disabled->Statements.Num() == 1 && Disabled->Statements[0].bDisabled);
	UNiagaraEmitter* Receiver = FNiagaraAdapter::GetEmitterInstance(FStackAddress(System).WithEmitter(TEXT("Receiver")));
	FDiagnosticSink StandaloneDiagnostics;
	const auto Standalone = FDecompiler::DecompileEmitter(Receiver, TEXT("Game"), StandaloneDiagnostics);
	TestTrue(TEXT("standalone names the context gap"), Standalone.bSucceeded && !Standalone.UnsupportedFeatures.IsEmpty()
		&& StandaloneDiagnostics.FormatAll().Contains(TEXT("DFX8015")));
	TestFalse(TEXT("no dangling sibling in a standalone emitter"), Standalone.Source.Contains(TEXT("OnEvent(")));
	return true;
}

#endif
