#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Native/DreamFXGraphs.h"
#include "Generation/DreamFXGraphSurgeon.h"
#include "EdGraph/EdGraphPin.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeInput.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraNodeReadDataSet.h"
#include "NiagaraNodeWriteDataSet.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "UObject/GCObjectScopeGuard.h"

namespace UE::DreamFX::Editor::FlowTests
{
	struct FModule
	{
		UNiagaraGraph* Graph;
		UEdGraphPin* Input;
		UEdGraphPin* Output;

		explicit FModule(UNiagaraScript& Script)
		{
			Script.Usage = ENiagaraScriptUsage::Module;
			Script.CheckVersionDataAvailable();
			auto* Source = NewObject<UNiagaraScriptSource>(&Script, NAME_None, RF_Transactional);
			Graph = NewObject<UNiagaraGraph>(Source, NAME_None, RF_Transactional);
			Source->NodeGraph = Graph;
			Script.SetLatestSource(Source);
			FGraphNodeCreator<UNiagaraNodeInput> Start(*Graph);
			auto* SourceMap = Start.CreateNode();
			SourceMap->Usage = ENiagaraInputNodeUsage::Parameter;
			SourceMap->Input = FNiagaraVariable(FNiagaraTypeDefinition::GetParameterMapDef(), TEXT("MapIn"));
			Start.Finalize();
			Input = SourceMap->GetOutputPin(0);
			FGraphNodeCreator<UNiagaraNodeOutput> End(*Graph);
			auto* Sink = End.CreateNode();
			Sink->SetUsage(ENiagaraScriptUsage::Module);
			Sink->Outputs.Emplace(FNiagaraTypeDefinition::GetParameterMapDef(), FName(TEXT("MapOut")));
			End.Finalize();
			Output = Sink->GetInputPin(0);
		}

		UNiagaraNode* Add(const FString& Name)
		{
			UClass* Class = FindObject<UClass>(nullptr, *(TEXT("/Script/NiagaraEditor.NiagaraNode") + Name));
			if (!Class || !Class->IsChildOf(UNiagaraNode::StaticClass())) { return nullptr; }
			auto* Node = NewObject<UNiagaraNode>(Graph, Class, NAME_None, RF_Transactional);
			Graph->AddNode(Node, false, false);
			Node->CreateNewGuid();
			Node->PostPlacedNewNode();
			Node->AllocateDefaultPins();
			return Node;
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXGraphLoops,
	"DreamFX.Native.Graphs.MapLoops",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXGraphLoops::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	FString Error;
	auto Surgeon = FGraphSurgeon::Create(Error);
	if (!Surgeon) { AddError(Error); return false; }
	auto* Script = NewObject<UNiagaraScript>();
	FGCObjectScopeGuard Guard(Script);
	FlowTests::FModule Fixture(*Script);
	auto* Loop = Fixture.Add(TEXT("ParameterMapFor"));
	auto* ContinueLoop = Fixture.Add(TEXT("ParameterMapForWithContinue"));
	auto* Index = Fixture.Add(TEXT("ParameterMapForIndex"));
	auto* Tag = Fixture.Add(TEXT("OutputTag"));
	if (!Loop || !ContinueLoop || !Index || !Tag) { AddError(TEXT("Missing native loop/tag classes.")); return false; }
	if (!Loop->GetInputPin(1) || !ContinueLoop->GetInputPin(2) || !Tag->GetOutputPin(0) || !Index->GetOutputPin(0))
	{
		AddError(TEXT("Invalid native loop/tag ports."));
		return false;
	}
	Loop->GetInputPin(1)->DefaultValue = TEXT("3");
	ContinueLoop->GetInputPin(1)->DefaultValue = TEXT("4");
	ContinueLoop->GetInputPin(2)->DefaultValue = TEXT("true");
	Fixture.Input->MakeLinkTo(Loop->GetInputPin(0));
	Loop->GetOutputPin(0)->MakeLinkTo(ContinueLoop->GetInputPin(0));
	ContinueLoop->GetOutputPin(0)->MakeLinkTo(Tag->GetInputPin(0));
	Tag->GetOutputPin(0)->MakeLinkTo(Fixture.Output);
	const FNiagaraVariable Iteration(FNiagaraTypeDefinition::GetIntDef(), TEXT("Particles.MeshIndex"));
	auto* Attribute = Surgeon->AddTypedPin(*ContinueLoop, EGPD_Input, Iteration.GetType(), Iteration.GetName());
	auto* TagValue = Surgeon->AddTypedPin(*Tag, EGPD_Input, FNiagaraTypeDefinition::GetIntDef(), TEXT("IterationBudget"));
	if (!Attribute || !TagValue || !Surgeon->AddParameter(*Fixture.Graph, Iteration, FNiagaraVariableMetaData()))
	{
		AddError(TEXT("Failed to add map attribute or tag."));
		return false;
	}
	TagValue->DefaultValue = TEXT("4");
	Attribute->PinType.PinSubCategory = TEXT("ParameterPin");
	Index->GetOutputPin(0)->MakeLinkTo(Attribute);
	Fixture.Graph->NotifyGraphChanged();
	const auto Good = MakeShared<FJsonObject>();
	if (!ReadScriptGraph(*Script, TEXT("system"), Good, Error)) { AddError(Error); return false; }
	Index->GetOutputPin(0)->BreakLinkTo(Attribute);
	const auto Detached = MakeShared<FJsonObject>();
	if (!ReadScriptGraph(*Script, TEXT("system"), Detached, Error)) { AddError(Error); return false; }
	TestFalse(TEXT("orphaned index rejected"), RestoreScriptGraph(*NewObject<UNiagaraScript>(), Detached, Error));
	TestTrue(TEXT("loop diagnostic"), Error.Contains(TEXT("exactly one loop")));
	if (!RestoreScriptGraph(*NewObject<UNiagaraScript>(), Good, Error)) { AddError(Error); return false; }
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXGraphEventPayload,
	"DreamFX.Native.Graphs.EventPayload",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXGraphEventPayload::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	auto* Script = NewObject<UNiagaraScript>();
	FGCObjectScopeGuard Guard(Script);
	FlowTests::FModule Fixture(*Script);
	auto Configure = [](UNiagaraNodeDataSetBase& Node)
	{
		Node.ExternalStructAsset = FNiagaraTypeDefinition::GetFloatDef().GetScriptStruct();
		Node.DataSet = FNiagaraDataSetID(Node.ExternalStructAsset->GetFName(), ENiagaraDataSetType::Event);
		Node.Variables.Emplace(FNiagaraTypeDefinition::GetFloatDef(), FName(TEXT("Value")));
		Node.VariableFriendlyNames.Add(TEXT("Value"));
	};
	FGraphNodeCreator<UNiagaraNodeReadDataSet> Read(*Fixture.Graph);
	auto* Reader = Read.CreateNode();
	Configure(*Reader);
	Read.Finalize();
	FGraphNodeCreator<UNiagaraNodeWriteDataSet> Write(*Fixture.Graph);
	auto* Writer = Write.CreateNode();
	Configure(*Writer);
	Writer->EventName = TEXT("Pulse");
	Write.Finalize();
	if (!Reader->GetOutputPin(1) || !Writer->GetInputPin(2)) { AddError(TEXT("Missing event payload pins.")); return false; }
	Fixture.Input->MakeLinkTo(Reader->GetInputPin(0));
	Reader->GetOutputPin(0)->MakeLinkTo(Writer->GetInputPin(0));
	Reader->GetOutputPin(1)->MakeLinkTo(Writer->GetInputPin(2));
	Writer->GetOutputPin(0)->MakeLinkTo(Fixture.Output);
	Fixture.Graph->NotifyGraphChanged();
	FString Error;
	const auto Good = MakeShared<FJsonObject>();
	if (!ReadScriptGraph(*Script, TEXT("system"), Good, Error)) { AddError(Error); return false; }
	Writer->Variables[0].SetName(TEXT("WrongPayload"));
	const auto Mismatch = MakeShared<FJsonObject>();
	if (!ReadScriptGraph(*Script, TEXT("system"), Mismatch, Error)) { AddError(Error); return false; }
	TestFalse(TEXT("event payload mismatch"), RestoreScriptGraph(*NewObject<UNiagaraScript>(), Mismatch, Error));
	TestTrue(TEXT("payload node identified"), Error.Contains(TEXT("NiagaraNodeWriteDataSet")));
	if (!RestoreScriptGraph(*NewObject<UNiagaraScript>(), Good, Error)) { AddError(Error); return false; }
	return true;
}

#endif
