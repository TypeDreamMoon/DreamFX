#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "DreamFXParser.h"
#include "EdGraphSchema_Niagara.h"
#include "Generation/DreamFXGenerator.h"
#include "NiagaraEmitter.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeAssignment.h"
#include "NiagaraNodeInput.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSystem.h"
#include "UObject/GCObjectScopeGuard.h"
#include "ViewModels/Stack/NiagaraStackGraphUtilities.h"

namespace UE::DreamFX::Editor::NativeInheritanceRegression
{
	UNiagaraEmitter* MakeParent(FAutomationTestBase& Test, const FString& Suffix);
	bool HasAssignment(const FVersionedNiagaraEmitterData* Data, FName Target);
	FGenerateResult Build(FAutomationTestBase& Test, const FString& Source);
}

namespace UE::DreamFX::Editor::NativeEventOverrideRegression
{
	bool AddNativeHandler(FAutomationTestBase& Test, UNiagaraEmitter* Parent, const FGuid& SourceId,
		FName Target, TSet<FGuid>& OutEventNodes, FGuid UsageId = FGuid::NewGuid())
	{
		FVersionedNiagaraEmitterData* Data = Parent->GetLatestEmitterData();
		UNiagaraGraph* Graph = CastChecked<UNiagaraScriptSource>(Data->GraphSource)->NodeGraph;
		TSet<FGuid> Before;
		for (const UEdGraphNode* Node : Graph->Nodes) { Before.Add(Node->NodeGuid); }
		FNiagaraEventScriptProperties Event;
		Event.ExecutionMode = EScriptExecutionMode::EveryParticle;
		Event.SourceEmitterID = SourceId;
		Event.SourceEventName = TEXT("LocationEvent");
		Event.Script = NewObject<UNiagaraScript>(Parent, NAME_None, RF_Transactional);
		Event.Script->SetUsage(ENiagaraScriptUsage::ParticleEventScript);
		Event.Script->SetUsageId(UsageId);
		Event.Script->SetLatestSource(Data->GraphSource);
		Parent->AddEventHandler(Event, Data->Version.VersionGuid);

		// Use the engine graph types directly, independently of DreamFX's zero-id writer.
		UNiagaraNodeOutput* Output = NewObject<UNiagaraNodeOutput>(Graph, NAME_None, RF_Transactional);
		Output->SetUsage(ENiagaraScriptUsage::ParticleEventScript);
		Output->SetUsageId(UsageId);
		Output->Outputs.Add(FNiagaraVariable(FNiagaraTypeDefinition::GetParameterMapDef(), TEXT("Out")));
		UNiagaraNodeInput* Input = NewObject<UNiagaraNodeInput>(Graph, NAME_None, RF_Transactional);
		Input->Input = FNiagaraVariable(FNiagaraTypeDefinition::GetParameterMapDef(), TEXT("InputMap"));
		Input->Usage = ENiagaraInputNodeUsage::Parameter;
		for (UNiagaraNode* Node : { static_cast<UNiagaraNode*>(Input), static_cast<UNiagaraNode*>(Output) })
		{
			Graph->AddNode(Node, false, false);
			Node->CreateNewGuid();
			Node->PostPlacedNewNode();
			if (Node->Pins.IsEmpty()) { Node->AllocateDefaultPins(); }
		}
		auto MapPin = [](UNiagaraNode* Node, EEdGraphPinDirection Direction) -> UEdGraphPin*
		{
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (Pin->Direction == Direction && GetDefault<UEdGraphSchema_Niagara>()->PinToTypeDefinition(Pin)
					== FNiagaraTypeDefinition::GetParameterMapDef()) { return Pin; }
			}
			return nullptr;
		};
		UEdGraphPin* InputMap = MapPin(Input, EGPD_Output);
		UEdGraphPin* OutputMap = MapPin(Output, EGPD_Input);
		if (!Test.TestNotNull(TEXT("native event input map"), InputMap)
			|| !Test.TestNotNull(TEXT("native event output map"), OutputMap)) { return false; }
		InputMap->MakeLinkTo(OutputMap);
		if (!Test.TestNotNull(TEXT("native event assignment"), FNiagaraStackGraphUtilities::AddParameterModuleToStack(
			{ FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), Target) }, *Output, INDEX_NONE, { TEXT("3.0") })))
		{
			return false;
		}
		for (const UEdGraphNode* Node : Graph->Nodes)
		{
			if (!Before.Contains(Node->NodeGuid)) { OutEventNodes.Add(Node->NodeGuid); }
		}
		return true;
	}

	const FNiagaraEmitterHandle* ChildHandle(UNiagaraSystem* System)
	{
		return System->GetEmitterHandles().FindByPredicate(
			[](const FNiagaraEmitterHandle& Handle) { return Handle.GetName() == TEXT("Child"); });
	}

	bool ExpectRefusal(FAutomationTestBase& Test, UNiagaraSystem* System, const FString& Text, const FString& File)
	{
		FDiagnosticSink Diagnostics;
		FDocument Parsed;
		if (!FParser::ParseText(Text, File, Parsed, Diagnostics))
		{
			Test.AddError(Diagnostics.FormatAll());
			return false;
		}
		const auto* Handle = ChildHandle(System);
		if (!Handle || !Handle->GetEmitterData()) { Test.AddError(TEXT("Missing test receiver.")); return false; }
		UNiagaraEmitter* Before = Handle->GetInstance().Emitter;
		const auto& Handlers = Handle->GetEmitterData()->EventHandlerScriptProps;
		TArray<FGuid> Ids;
		for (const auto& Existing : Handlers) { Ids.Add(Existing.Script->GetUsageId()); }
		FGenerateOptions Options;
		Options.bSave = false;
		Options.bForce = true;
		const FGenerateResult Refused = FGenerator::Generate(Parsed, Options, Diagnostics);
		if (Refused.bSucceeded || !Diagnostics.FormatAll().Contains(TEXT("DFX5203")))
		{
			Test.AddError(TEXT("Expected event ownership refusal for ") + File + TEXT(": ") + Diagnostics.FormatAll());
			return false;
		}
		Handle = ChildHandle(System);
		if (!Test.TestTrue(TEXT("refusal precedes instance reset"), Handle && Handle->GetInstance().Emitter == Before)
			|| !Test.TestEqual(TEXT("no handler removed"), Handle->GetEmitterData()->EventHandlerScriptProps.Num(), Ids.Num()))
		{
			return false;
		}
		for (int32 Index = 0; Index < Ids.Num(); ++Index)
		{
			Test.TestEqual(TEXT("script identity and order intact"),
				Handle->GetEmitterData()->EventHandlerScriptProps[Index].Script->GetUsageId(), Ids[Index]);
		}
		return true;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXNativeEventGroupOverrideRegression,
	"DreamFX.Regression.Inheritance.NativeEventGroupOverride",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXNativeEventGroupOverrideRegression::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::NativeInheritanceRegression;
	using namespace UE::DreamFX::Editor::NativeEventOverrideRegression;
	const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString AssetName = TEXT("NS_NativeEvents_") + Suffix;
	TArray<FString> Errors;
	bool bCreated = false;
	UNiagaraSystem* System = FNiagaraAdapter::AcquireSystem(TEXT("/Game/DreamFXAutomation"), AssetName, bCreated, Errors);
	if (!TestNotNull(TEXT("native event system"), System)) { return false; }
	FGCObjectScopeGuard SystemGuard(System);
	if (!TestTrue(TEXT("reserve stable event source GUID"), FNiagaraAdapter::AddEmitter(System, TEXT("Source"), Errors)))
	{
		AddError(FString::Join(Errors, TEXT(" | "))); return false;
	}
	const FGuid SourceId = System->GetEmitterHandles()[0].GetId();
	UNiagaraEmitter* Parent = MakeParent(*this, Suffix);
	if (!TestNotNull(TEXT("native event parent"), Parent)) { return false; }
	FGCObjectScopeGuard ParentGuard(Parent);
	TSet<FGuid> ParentEventNodeGuids;
	if (!AddNativeHandler(*this, Parent, SourceId, TEXT("Particles.ParentEventOne"), ParentEventNodeGuids)
		|| !AddNativeHandler(*this, Parent, SourceId, TEXT("Particles.ParentEventTwo"), ParentEventNodeGuids)) { return false; }
	const FGuid ParentVersion = Parent->GetExposedVersion().VersionGuid;
	auto Document = [&AssetName, Parent](const FString& Body)
	{
		return FString::Printf(TEXT(
			"System(Name=\"DreamFXAutomation/%s\",Root=\"Game\") { "
			"Emitter Source { Settings={RequiresPersistentIDs=true;} "
			"ParticleSpawn={V2/InitializeParticle();} "
			"ParticleUpdate={SolveForcesAndVelocity();GenerateLocationEvent();} } "
			"Emitter Child inherits \"%s\" { %s } }"), *AssetName, *Parent->GetPathName(), *Body);
	};
	const FGenerateResult Inherited = Build(*this, Document(FString()));
	if (!TestTrue(TEXT("omitted OnEvent compiles with inherited group"), Inherited.bSucceeded)) { return false; }
	const FNiagaraEmitterHandle* Handle = ChildHandle(System);
	if (!TestNotNull(TEXT("native event child handle"), Handle)) { return false; }
	const FGuid ChildId = Handle->GetId();
	TestEqual(TEXT("omitted OnEvent keeps both parent handlers"), Handle->GetEmitterData()->EventHandlerScriptProps.Num(), 2);
	TestTrue(TEXT("first native event assignment inherited"), HasAssignment(Handle->GetEmitterData(), TEXT("Particles.ParentEventOne")));
	TestTrue(TEXT("second native event assignment inherited"), HasAssignment(Handle->GetEmitterData(), TEXT("Particles.ParentEventTwo")));

	const FString Override = TEXT("OnEvent(Source=Source,Event=\"LocationEvent\",Mode=EveryParticle)={float Particles.ChildEvent=9.0;}");
	const FGenerateResult Replaced = Build(*this, Document(Override));
	if (!TestTrue(TEXT("explicit OnEvent group override compiles"), Replaced.bSucceeded)) { return false; }
	Handle = ChildHandle(System);
	const FVersionedNiagaraEmitterData* Data = Handle->GetEmitterData();
	TestEqual(TEXT("event override keeps child handle GUID"), Handle->GetId(), ChildId);
	TestTrue(TEXT("event override keeps true parent"), Data->GetParent().Emitter == Parent);
	TestEqual(TEXT("event override keeps parent version"), Data->GetParent().Version, ParentVersion);
	if (TestEqual(TEXT("explicit event replaces entire two-handler group"), Data->EventHandlerScriptProps.Num(), 1))
	{
		TestEqual(TEXT("only DSL zero-id handler remains"), Data->EventHandlerScriptProps[0].Script->GetUsageId(), FGuid());
		TestEqual(TEXT("new event uses existing source handle"), Data->EventHandlerScriptProps[0].SourceEmitterID, SourceId);
	}
	TestTrue(TEXT("child event assignment installed"), HasAssignment(Data, TEXT("Particles.ChildEvent")));
	TestFalse(TEXT("first parent event assignment removed"), HasAssignment(Data, TEXT("Particles.ParentEventOne")));
	TestFalse(TEXT("second parent event assignment removed"), HasAssignment(Data, TEXT("Particles.ParentEventTwo")));
	TestTrue(TEXT("unrelated inherited spawn stack remains"), HasAssignment(Data, TEXT("Particles.ParentMarker")));
	const UNiagaraGraph* Graph = CastChecked<UNiagaraScriptSource>(Data->GraphSource)->NodeGraph;
	int32 EventOutputs = 0;
	for (const UEdGraphNode* Node : Graph->Nodes)
	{
		TestFalse(TEXT("parent event graph leaves no exclusive orphan nodes"), ParentEventNodeGuids.Contains(Node->NodeGuid));
		if (const UNiagaraNodeOutput* Output = Cast<UNiagaraNodeOutput>(Node);
			Output != nullptr && Output->GetUsage() == ENiagaraScriptUsage::ParticleEventScript) { ++EventOutputs; }
	}
	TestEqual(TEXT("only one event output remains"), EventOutputs, 1);
	TestEqual(TEXT("parent's own handlers were not modified"), Parent->GetLatestEmitterData()->EventHandlerScriptProps.Num(), 2);

	const FString Pair = TEXT("OnEvent(Id=Left,Source=Source,Event=LocationEvent)={float Particles.Left=1.0;} ")
		TEXT("OnEvent(Id=Right,Source=Source,Event=LocationEvent)={float Particles.Right=2.0;}");
	if (!TestTrue(TEXT("explicit pair replaces the inherited group once"), Build(*this, Document(Pair)).bSucceeded)) { return false; }
	Data = ChildHandle(System)->GetEmitterData();
	if (!TestEqual(TEXT("two child handlers"), Data->EventHandlerScriptProps.Num(), 2)) { return false; }
	TestTrue(TEXT("first stack retained after second"), HasAssignment(Data, TEXT("Particles.Left")));
	TestTrue(TEXT("second stack present"), HasAssignment(Data, TEXT("Particles.Right")));
	TestFalse(TEXT("no parent-only assignment"), HasAssignment(Data, TEXT("Particles.ParentEventOne")));
	TestTrue(TEXT("distinct child scripts"), Data->EventHandlerScriptProps[0].Script->GetUsageId()
		!= Data->EventHandlerScriptProps[1].Script->GetUsageId());
	TestEqual(TEXT("parent still has both handlers"), Parent->GetLatestEmitterData()->EventHandlerScriptProps.Num(), 2);

	const FGenerateResult Restored = Build(*this, Document(FString()));
	if (!TestTrue(TEXT("removing OnEvent override compiles"), Restored.bSucceeded)) { return false; }
	Data = ChildHandle(System)->GetEmitterData();
	TestEqual(TEXT("omitting override restores both native handlers"), Data->EventHandlerScriptProps.Num(), 2);
	TestFalse(TEXT("removed override leaves no child event assignment"), HasAssignment(Data, TEXT("Particles.ChildEvent")));
	TestTrue(TEXT("restored native events retain original behavior"), HasAssignment(Data, TEXT("Particles.ParentEventOne"))
		&& HasAssignment(Data, TEXT("Particles.ParentEventTwo")));

	// A child-only addition is not part of the native group. Neither omitting the
	// override nor declaring a replacement may discard it during parent reset.
	UNiagaraEmitter* Child = ChildHandle(System)->GetInstance().Emitter;
	TSet<FGuid> ChildNodes;
	const FGuid Manual = FGuid::NewGuid();
	if (!AddNativeHandler(*this, Child, SourceId, TEXT("Particles.AddedByArtist"), ChildNodes, Manual)
		|| !ExpectRefusal(*this, System, Document(FString()), TEXT("NativeInheritance.dfs"))
		|| !ExpectRefusal(*this, System, Document(Override), TEXT("NativeInheritance.dfs"))) { return false; }
	TestTrue(TEXT("local assignment survives failed parent reset"),
		HasAssignment(ChildHandle(System)->GetEmitterData(), TEXT("Particles.AddedByArtist")));
	const FString Claimed = Override.Replace(TEXT("OnEvent("),
		*FString::Printf(TEXT("OnEvent(Id=\"%s\","), *Manual.ToString(EGuidFormats::Digits)));
	if (!TestTrue(TEXT("explicitly claiming the local script permits group override"),
		Build(*this, Document(Claimed)).bSucceeded)) { return false; }
	if (!ExpectRefusal(*this, System, Document(FString()), TEXT("AnotherSource.dfs"))
		|| !ExpectRefusal(*this, System, Document(Claimed), TEXT("Other/NativeInheritance.dfs"))) { return false; }
	TestTrue(TEXT("the owning source may remove the override"), Build(*this, Document(FString())).bSucceeded);
	TestEqual(TEXT("native parent remains unchanged"), Parent->GetLatestEmitterData()->EventHandlerScriptProps.Num(), 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXEventOwnershipRegression,
	"DreamFX.Regression.Inheritance.EventOwnership",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXEventOwnershipRegression::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::NativeInheritanceRegression;
	using namespace UE::DreamFX::Editor::NativeEventOverrideRegression;
	const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Name = TEXT("DreamFXAutomation/NS_EventOwnership_") + Suffix;
	auto Document = [&](const FString& Header, const FString& Body)
	{
		return FString::Printf(TEXT(
			"System(Name=\"%s\",Root=\"Game\") { "
			"Emitter Source { Settings={RequiresPersistentIDs=true;} "
			"ParticleSpawn={V2/InitializeParticle();} "
			"ParticleUpdate={SolveForcesAndVelocity();GenerateLocationEvent();} } "
			"Emitter Child %s { %s } }"), *Name, *Header, *Body);
	};
	const FString Plain = Document(FString(), FString());
	const FString Removed = FString::Printf(TEXT("System(Name=\"%s\",Root=\"Game\") {}"), *Name);
	const auto Initial = Build(*this, Plain);
	if (!Initial.bSucceeded || !Initial.System) { return false; }
	UNiagaraSystem* System = Initial.System;
	FGCObjectScopeGuard Guard(System);
	UNiagaraEmitter* Parent = MakeParent(*this, Suffix);
	if (!Parent || !ChildHandle(System)) { return false; }
	FGCObjectScopeGuard ParentGuard(Parent);
	UNiagaraEmitter* Child = ChildHandle(System)->GetInstance().Emitter;
	const FGuid SourceId = System->GetEmitterHandles()[0].GetId();
	const FString Header = FString::Printf(TEXT("inherits \"%s\""), *Parent->GetPathName());
	const FString Inherited = Document(Header, FString());
	const FGuid Unclaimed = FGuid::NewGuid();
	TSet<FGuid> Nodes;
	// Even a matching id on the proposed parent proves nothing about this ordinary emitter.
	if (!AddNativeHandler(*this, Parent, SourceId, TEXT("Particles.ParentOnly"), Nodes, Unclaimed)
		|| !AddNativeHandler(*this, Child, SourceId, TEXT("Particles.Manual"), Nodes, Unclaimed)
		|| !ExpectRefusal(*this, System, Inherited, TEXT("NativeInheritance.dfs"))) { return false; }
	TestTrue(TEXT("plain emitter still has no parent"), !ChildHandle(System)->GetEmitterData()->GetParent().Emitter);

	const FStackAddress Address = FStackAddress(System).WithEmitter(TEXT("Child"));
	TArray<FString> Errors;
	if (!TestTrue(TEXT("inject zero-id native singleton"),
			FNiagaraAdapter::RekeyEventHandler(Address, Unclaimed, FGuid(), Errors))
		|| !ExpectRefusal(*this, System, Plain, TEXT("NativeInheritance.dfs"))
		|| !ExpectRefusal(*this, System, Removed, TEXT("NativeInheritance.dfs"))
		|| !ExpectRefusal(*this, System, Inherited, TEXT("NativeInheritance.dfs"))) { return false; }
	const FString Legacy = TEXT("OnEvent(Source=Source,Event=LocationEvent)={float Particles.Manual=3.0;}");
	const FString Wrong = Legacy.Replace(TEXT("Source=Source"), TEXT("Source=Child"));
	if (!ExpectRefusal(*this, System, Document(FString(), Wrong), TEXT("NativeInheritance.dfs"))) { return false; }

	// The nonzero member is explicitly named. The zero member still needs a
	// matching claim, using the first free id (2, because 1 is already taken).
	const FGuid One(0, 0, 0, 1);
	if (!AddNativeHandler(*this, Child, SourceId, TEXT("Particles.Sibling"), Nodes, One)) { return false; }
	auto Named = [&](FGuid Id, const FString& Body)
	{
		return Body.Replace(TEXT("OnEvent("), *FString::Printf(TEXT("OnEvent(Id=\"%s\","), *Id.ToString(EGuidFormats::Digits)));
	};
	const FString Sibling = Named(One, Legacy.Replace(TEXT("Manual"), TEXT("Sibling")));
	if (!ExpectRefusal(*this, System, Document(FString(), Sibling), TEXT("NativeInheritance.dfs"))) { return false; }
	const FString Pair = Named(FGuid(0, 0, 0, 2), Legacy) + TEXT(" ") + Sibling;
	if (!TestTrue(TEXT("claim the mixed group with exported ids"), Build(*this, Document(FString(), Pair)).bSucceeded)
		|| !TestTrue(TEXT("same source can return to a single unnamed handler"), Build(*this, Document(FString(), Legacy)).bSucceeded)
		|| !TestTrue(TEXT("same source can remove the singleton"), Build(*this, Plain).bSucceeded)
		|| !TestTrue(TEXT("after resolving ownership the parent change can proceed"), Build(*this, Inherited).bSucceeded))
	{
		return false;
	}
	const auto* Data = ChildHandle(System)->GetEmitterData();
	TestTrue(TEXT("parent applied"), Data->GetParent().Emitter == Parent);
	TestTrue(TEXT("native handler retained"), HasAssignment(Data, TEXT("Particles.ParentOnly")));
	return true;
}

#endif
