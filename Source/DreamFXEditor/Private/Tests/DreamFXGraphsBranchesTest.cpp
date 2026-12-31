#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Native/DreamFXGraphs.h"
#include "EdGraph/EdGraphPin.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeOp.h"
#include "NiagaraNodeInput.h"
#include "NiagaraDataInterfaceCurve.h"
#include "Generation/DreamFXGraphSurgeon.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraSystem.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraScriptVariable.h"
#include "UObject/GCObjectScopeGuard.h"
#include "UObject/UnrealType.h"

namespace UE::DreamFX::Editor::BranchTests
{
	static UNiagaraGraph* Function(UNiagaraScript& Script)
	{
		Script.Usage = ENiagaraScriptUsage::Function;
		Script.CheckVersionDataAvailable();
		UNiagaraScriptSource* Source = NewObject<UNiagaraScriptSource>(&Script, NAME_None, RF_Transactional);
		Source->NodeGraph = NewObject<UNiagaraGraph>(Source, NAME_None, RF_Transactional);
		Script.SetLatestSource(Source);
		return Source->NodeGraph;
	}

	static bool SetId(const UStruct* Struct, void* Address, FName Name)
	{
		const FStructProperty* Field = FindFProperty<FStructProperty>(Struct, Name);
		if (!Field || Field->Struct != TBaseStructure<FGuid>::Get()) { return false; }
		*Field->ContainerPtrToValuePtr<FGuid>(Address) = FGuid::NewGuid();
		return true;
	}

	// Seed the native node's output declaration and ask its real virtual implementation to create
	// the ports. The expected pin topology is independent of the DreamFX restoring backend.
	static UNiagaraNode* Branch(UNiagaraGraph& Graph, const FString& Kind)
	{
		UClass* Class = FindObject<UClass>(nullptr, *(TEXT("/Script/NiagaraEditor.NiagaraNode") + Kind));
		if (!Class || !Class->IsChildOf(UNiagaraNode::StaticClass())) { return nullptr; }
		auto* Node = NewObject<UNiagaraNode>(&Graph, Class, NAME_None, RF_Transactional);
		Graph.AddNode(Node, false, false);
		Node->CreateNewGuid();
		Node->PostPlacedNewNode();
		const auto* Outputs = FindFProperty<FArrayProperty>(Class, TEXT("OutputVars"));
		const auto* Inner = Outputs ? CastField<FStructProperty>(Outputs->Inner) : nullptr;
		if (!Inner || Inner->Struct->GetFName() != TEXT("NiagaraVariable")) { return nullptr; }
		auto& Vars = *Outputs->ContainerPtrToValuePtr<TArray<FNiagaraVariable>>(Node);
		Vars.Reset();
		Vars.Emplace(FNiagaraTypeDefinition::GetFloatDef(), FName(TEXT("BranchValue")));
		if (Kind == TEXT("If"))
		{
			const auto* Paths = FindFProperty<FArrayProperty>(Class, TEXT("PathAssociatedPinGuids"));
			const auto* Entry = Paths ? CastField<FStructProperty>(Paths->Inner) : nullptr;
			if (!Entry || !SetId(Class, Node, TEXT("ConditionPinGuid"))) { return nullptr; }
			FScriptArrayHelper Rows(Paths, Paths->ContainerPtrToValuePtr<void>(Node));
			Rows.Resize(1);
			for (FName Id : { FName(TEXT("InputTruePinGuid")), FName(TEXT("InputFalsePinGuid")), FName(TEXT("OutputPinGuid")) })
			{
				if (!SetId(Entry->Struct, Rows.GetRawPtr(0), Id)) { return nullptr; }
			}
		}
		else
		{
			const auto* Ids = FindFProperty<FArrayProperty>(Class, TEXT("OutputVarGuids"));
			const auto* Entry = Ids ? CastField<FStructProperty>(Ids->Inner) : nullptr;
			if (!Entry || Entry->Struct != TBaseStructure<FGuid>::Get()) { return nullptr; }
			*Ids->ContainerPtrToValuePtr<TArray<FGuid>>(Node) = { FGuid::NewGuid() };
			if (Kind == TEXT("Select"))
			{
				const auto* Selector = FindFProperty<FStructProperty>(Class, TEXT("SelectorPinType"));
				if (!Selector || Selector->Struct->GetFName() != TEXT("NiagaraTypeDefinition")) { return nullptr; }
				*Selector->ContainerPtrToValuePtr<FNiagaraTypeDefinition>(Node) = FNiagaraTypeDefinition::GetBoolDef();
			}
			if (Kind == TEXT("StaticSwitch"))
			{
				const auto* Parameter = FindFProperty<FNameProperty>(Class, TEXT("InputParameterName"));
				if (!Parameter) { return nullptr; }
				Parameter->SetPropertyValue_InContainer(Node, FName(TEXT("UseBranch")));
			}
		}
		Node->AllocateDefaultPins();
		return Node;
	}

	static UNiagaraNodeOutput* Output(UNiagaraGraph& Graph)
	{
		FGraphNodeCreator<UNiagaraNodeOutput> Creator(Graph);
		auto* Node = Creator.CreateNode();
		Node->SetUsage(ENiagaraScriptUsage::Function);
		Node->Outputs.Emplace(FNiagaraTypeDefinition::GetFloatDef(), FName(TEXT("Value")));
		Creator.Finalize();
		return Node;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXGraphBranches,
	"DreamFX.Native.Graphs.BranchDefaults",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXGraphBranches::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	for (const FString Kind : { FString(TEXT("If")), FString(TEXT("Select")), FString(TEXT("StaticSwitch")),
		FString(TEXT("SimTargetSelector")), FString(TEXT("UsageSelector")) })
	{
		UNiagaraScript* Script = NewObject<UNiagaraScript>();
		FGCObjectScopeGuard Guard(Script);
		UNiagaraGraph* Graph = BranchTests::Function(*Script);
		UNiagaraNode* Branch = BranchTests::Branch(*Graph, Kind);
		if (!TestNotNull(Kind, Branch) || !Branch->GetOutputPin(0) || !Branch->GetInputPin(1)) { return false; }
		const int32 First = Kind == TEXT("If") ? 1 : 0;
		Branch->GetInputPin(First)->DefaultValue = TEXT("3.25");
		Branch->GetInputPin(First + 1)->DefaultValue = TEXT("7.5");
		if (Kind == TEXT("If") || Kind == TEXT("Select"))
		{
			FGraphNodeCreator<UNiagaraNodeOp> Creator(*Graph);
			auto* Invert = Creator.CreateNode();
			Invert->OpName = TEXT("Boolean::LogicNot");
			Creator.Finalize();
			UEdGraphPin* Selector = Branch->GetInputPin(Kind == TEXT("If") ? 0 : 2);
			if (!Selector || !Invert->GetOutputPin(0)) { AddError(TEXT("Missing selector or NOT op.")); return false; }
			Invert->GetOutputPin(0)->MakeLinkTo(Selector);
		}
		Branch->GetOutputPin(0)->MakeLinkTo(BranchTests::Output(*Graph)->GetInputPin(0));
		Graph->NotifyGraphChanged();
		for (int32 Choice = 0; Choice < (Kind == TEXT("StaticSwitch") ? 2 : 1); ++Choice)
		{
			if (Kind == TEXT("StaticSwitch"))
			{
				UNiagaraScriptVariable* Switch = Graph->GetScriptVariable(FName(TEXT("UseBranch")));
				if (!TestNotNull(TEXT("native switch"), Switch)) { return false; }
				Switch->SetStaticSwitchDefaultValue(Choice);
			}
			FString Error;
			const auto Document = MakeShared<FJsonObject>();
			UNiagaraScript* Target = NewObject<UNiagaraScript>();
			FGCObjectScopeGuard TargetGuard(Target);
			if (!ReadScriptGraph(*Script, TEXT("standalone"), Document, Error) || !RestoreScriptGraph(*Target, Document, Error))
			{
				AddError(Kind + TEXT(": ") + Error);
				return false;
			}
			auto* TargetSource = Cast<UNiagaraScriptSource>(Target->GetLatestSource());
			if (!TargetSource || !TargetSource->NodeGraph) { AddError(TEXT("Missing restored graph.")); return false; }
			bool bFound = false;
			for (UEdGraphNode* Node : TargetSource->NodeGraph->Nodes)
			{
				if (Node->GetClass() != Branch->GetClass()) { continue; }
				const auto* Restored = CastChecked<UNiagaraNode>(Node);
				TestEqual(TEXT("true port"), Restored->GetInputPin(First)->DefaultValue, FString(TEXT("3.25")));
				TestEqual(TEXT("false port"), Restored->GetInputPin(First + 1)->DefaultValue, FString(TEXT("7.5")));
				bFound = true;
			}
			TestTrue(Kind + TEXT(" restored"), bFound);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXGraphPrivateCall,
	"DreamFX.Native.Graphs.PrivateFunction",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXGraphPrivateCall::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	auto* System = NewObject<UNiagaraSystem>();
	FGCObjectScopeGuard Guard(System);
	auto* Caller = NewObject<UNiagaraScript>(System, TEXT("Compute"));
	auto* Callee = NewObject<UNiagaraScript>(System, TEXT("Gain"));
	System->ScratchPadScripts = { Caller, Callee }; // forward reference
	auto* Child = BranchTests::Function(*Callee);
	auto* Switch = BranchTests::Branch(*Child, TEXT("StaticSwitch"));
	if (!TestNotNull(TEXT("native branch"), Switch) || !Switch->GetOutputPin(0)) { return false; }
	Switch->GetInputPin(0)->DefaultValue = TEXT("8.0");
	Switch->GetInputPin(1)->DefaultValue = TEXT("15.0");
	Switch->GetOutputPin(0)->MakeLinkTo(BranchTests::Output(*Child)->GetInputPin(0));
	Child->NotifyGraphChanged();
	auto* Root = BranchTests::Function(*Caller);
	FGraphNodeCreator<UNiagaraNodeFunctionCall> Creator(*Root);
	auto* Call = Creator.CreateNode();
	Call->FunctionScript = Callee;
	Creator.Finalize();
	if (!Call->GetOutputPin(0)) { AddError(TEXT("No function output.")); return false; }
	Call->GetOutputPin(0)->MakeLinkTo(BranchTests::Output(*Root)->GetInputPin(0));
	Root->NotifyGraphChanged();

	FString Error;
	const auto Input = MakeShared<FJsonObject>();
	if (!ReadScratchGraphs(*System, Input, Error)) { AddError(Error); return false; }
	const auto& Entries = Input->GetArrayField(TEXT("graphs"));
	if (!TestEqual(TEXT("two private functions"), Entries.Num(), 2)) { return false; }
	TSharedPtr<FJsonObject> Properties;
	for (const auto& Row : Entries[0]->AsObject()->GetObjectField(TEXT("graph"))->GetArrayField(TEXT("nodes")))
	{
		const auto& Fields = Row->AsObject()->GetObjectField(TEXT("properties"));
		if (Fields->HasField(TEXT("FunctionScript"))) { Properties = Fields; }
	}
	if (!Properties) { AddError(TEXT("Missing function reference.")); return false; }
	const FString PrivatePath = Properties->GetStringField(TEXT("FunctionScript"));
	TestEqual(TEXT("scope in call target"), PrivatePath, FString(TEXT("private:system/Gain")));
	auto Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("action"), TEXT("restoreGraphs"));
	Request->SetObjectField(TEXT("catalog"), Input);
	Properties->SetStringField(TEXT("FunctionScript"), TEXT("private:system/Compute"));
	TestFalse(TEXT("self-cycle rejected"), RunGraphAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("cycle explained"), Error.Contains(TEXT("Cycle")));
	Properties->SetStringField(TEXT("FunctionScript"), TEXT("private:emitter:Other/Gain"));
	TestFalse(TEXT("no global short name fallback"), RunGraphAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("scope explained"), Error.Contains(TEXT("out-of-scope")));
	Properties->SetStringField(TEXT("FunctionScript"), PrivatePath);
	const auto Result = MakeShared<FJsonObject>();
	if (!RunGraphAction(Request, Result, Error)) { AddError(Error); return false; }
	TestTrue(TEXT("private reference and switch pins intact"),
		FJsonValue::CompareEqual(*Input->TryGetField(TEXT("graphs")), *Result->TryGetField(TEXT("graphs"))));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXGraphConvert,
	"DreamFX.Native.Graphs.ConvertComponent",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXGraphConvert::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	FString Error;
	auto Surgeon = FGraphSurgeon::Create(Error);
	if (!Surgeon) { AddError(Error); return false; }
	auto* Script = NewObject<UNiagaraScript>();
	FGCObjectScopeGuard Guard(Script);
	auto* Graph = BranchTests::Function(*Script);
	FGraphNodeCreator<UNiagaraNodeInput> Creator(*Graph);
	auto* Input = Creator.CreateNode();
	Input->Usage = ENiagaraInputNodeUsage::Parameter;
	Input->Input = FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Axis"));
	Creator.Finalize();
	UClass* Class = FindObject<UClass>(nullptr, TEXT("/Script/NiagaraEditor.NiagaraNodeConvert"));
	if (!Class || !Class->IsChildOf(UNiagaraNode::StaticClass())) { AddError(TEXT("Missing Convert.")); return false; }
	auto* Convert = NewObject<UNiagaraNode>(Graph, Class, NAME_None, RF_Transactional);
	Graph->AddNode(Convert, false, false);
	Convert->CreateNewGuid();
	Convert->PostPlacedNewNode();
	Convert->AllocateDefaultPins();
	auto* Vector = Surgeon->AddTypedPin(*Convert, EGPD_Input, FNiagaraTypeDefinition::GetVec3Def(), TEXT("Axis"));
	auto* Scalar = Surgeon->AddTypedPin(*Convert, EGPD_Output, FNiagaraTypeDefinition::GetFloatDef(), TEXT("Y"));
	if (!Vector || !Scalar) { AddError(TEXT("Missing convert ports.")); return false; }
	const auto* Connections = FindFProperty<FArrayProperty>(Class, TEXT("Connections"));
	const auto* Row = Connections ? CastField<FStructProperty>(Connections->Inner) : nullptr;
	if (!Row) { AddError(TEXT("Missing component connection schema.")); return false; }
	FScriptArrayHelper Rows(Connections, Connections->ContainerPtrToValuePtr<void>(Convert));
	Rows.Resize(1);
	const auto Connect = [&](const TCHAR* Side, UEdGraphPin* Pin, FName Part)
	{
		const auto* Id = FindFProperty<FStructProperty>(Row->Struct, FName(*(FString(Side) + TEXT("PinId"))));
		const auto* Path = FindFProperty<FArrayProperty>(Row->Struct, FName(*(FString(Side) + TEXT("Path"))));
		if (!Id || Id->Struct != TBaseStructure<FGuid>::Get() || !Path || !CastField<FNameProperty>(Path->Inner)) { return false; }
		*Id->ContainerPtrToValuePtr<FGuid>(Rows.GetRawPtr(0)) = Pin->PinId;
		*Path->ContainerPtrToValuePtr<TArray<FName>>(Rows.GetRawPtr(0)) = { Part };
		return true;
	};
	if (!Connect(TEXT("Source"), Vector, TEXT("Y")) || !Connect(TEXT("Destination"), Scalar, TEXT("Value")))
	{
		AddError(TEXT("Invalid component path schema."));
		return false;
	}
	Input->GetOutputPin(0)->MakeLinkTo(Vector);
	Scalar->MakeLinkTo(BranchTests::Output(*Graph)->GetInputPin(0));
	Graph->NotifyGraphChanged();
	const auto Good = MakeShared<FJsonObject>();
	if (!ReadScriptGraph(*Script, TEXT("standalone"), Good, Error)) { AddError(Error); return false; }
	if (!Connect(TEXT("Source"), Vector, TEXT("Unknown"))) { return false; }
	const auto Broken = MakeShared<FJsonObject>();
	if (!ReadScriptGraph(*Script, TEXT("standalone"), Broken, Error)) { AddError(Error); return false; }
	TestFalse(TEXT("unknown vector component rejected"), RestoreScriptGraph(*NewObject<UNiagaraScript>(), Broken, Error));
	if (!RestoreScriptGraph(*NewObject<UNiagaraScript>(), Good, Error)) { AddError(Error); return false; }
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXGraphInterfaceFunction,
	"DreamFX.Native.Graphs.CurveFunction",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXGraphInterfaceFunction::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	auto* Script = NewObject<UNiagaraScript>();
	FGCObjectScopeGuard Guard(Script);
	auto* Graph = BranchTests::Function(*Script);
	TArray<FNiagaraFunctionSignature> Library;
	GetDefault<UNiagaraDataInterfaceCurve>()->GetFunctionSignatures(Library);
	const auto* Signature = Library.FindByPredicate([](const FNiagaraFunctionSignature& Candidate)
	{
		return Candidate.Name == TEXT("SampleCurve") && Candidate.Inputs.Num() == 2 && Candidate.Outputs.Num() == 1;
	});
	if (!TestNotNull(TEXT("installed curve signature"), Signature)) { return false; }
	FGraphNodeCreator<UNiagaraNodeInput> InputCreator(*Graph);
	auto* Input = InputCreator.CreateNode();
	Input->Usage = ENiagaraInputNodeUsage::Parameter;
	Input->Input = Signature->Inputs[0];
	InputCreator.Finalize();
	FGraphNodeCreator<UNiagaraNodeFunctionCall> Creator(*Graph);
	auto* Sample = Creator.CreateNode();
	Sample->Signature = *Signature;
	Creator.Finalize();
	if (!Sample->GetInputPin(1) || !Sample->GetOutputPin(0)) { AddError(TEXT("Bad curve pin layout.")); return false; }
	Sample->GetInputPin(1)->DefaultValue = TEXT("0.625");
	Input->GetOutputPin(0)->MakeLinkTo(Sample->GetInputPin(0));
	Sample->GetOutputPin(0)->MakeLinkTo(BranchTests::Output(*Graph)->GetInputPin(0));
	Graph->NotifyGraphChanged();
	FString Error;
	const auto Original = MakeShared<FJsonObject>();
	if (!ReadScriptGraph(*Script, TEXT("standalone"), Original, Error)) { AddError(Error); return false; }
	if (!RestoreScriptGraph(*NewObject<UNiagaraScript>(), Original, Error)) { AddError(Error); return false; }
	Sample->Signature.FunctionVersion++;
	const auto Unsupported = MakeShared<FJsonObject>();
	if (!ReadScriptGraph(*Script, TEXT("standalone"), Unsupported, Error)) { AddError(Error); return false; }
	TestFalse(TEXT("wrong interface function version"), RestoreScriptGraph(*NewObject<UNiagaraScript>(), Unsupported, Error));
	Sample->Signature.FunctionVersion--;
	const auto* Field = FindFProperty<FObjectPropertyBase>(Input->GetClass(), TEXT("DataInterface"));
	UObject* Curve = Field ? Field->GetObjectPropertyValue_InContainer(Input) : nullptr;
	const auto* Flag = Curve ? FindFProperty<FBoolProperty>(Curve->GetClass(), TEXT("bUseLUT")) : nullptr;
	if (!TestNotNull(TEXT("editable curve interface"), Flag)) { return false; }
	Flag->SetPropertyValue_InContainer(Curve, !Flag->GetPropertyValue_InContainer(Curve));
	const auto Edited = MakeShared<FJsonObject>();
	if (!ReadScriptGraph(*Script, TEXT("standalone"), Edited, Error)) { AddError(Error); return false; }
	TestFalse(TEXT("non-default interface is never silently reset"), Edited->GetBoolField(TEXT("canRestore")));
	TestFalse(TEXT("unsupported instance cannot be rebuilt"), RestoreScriptGraph(*NewObject<UNiagaraScript>(), Edited, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXGraphReconnect,
	"DreamFX.Native.Graphs.Reconnect",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXGraphReconnect::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	auto* Script = NewObject<UNiagaraScript>();
	FGCObjectScopeGuard Guard(Script);
	auto* Graph = BranchTests::Function(*Script);
	auto Input = [&](FName Name)
	{
		FGraphNodeCreator<UNiagaraNodeInput> Creator(*Graph);
		auto* Result = Creator.CreateNode();
		Result->Usage = ENiagaraInputNodeUsage::Parameter;
		Result->Input = FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), Name);
		Creator.Finalize();
		return Result->GetOutputPin(0);
	};
	auto* Left = Input(TEXT("Left"));
	auto* Right = Input(TEXT("Right"));
	auto* Branch = BranchTests::Branch(*Graph, TEXT("If"));
	auto* Output = BranchTests::Output(*Graph)->GetInputPin(0);
	if (!Left || !Right || !Output || !Branch) { AddError(TEXT("Missing fixture port.")); return false; }
	auto Connect = [&]()
	{
		Left->MakeLinkTo(Branch->GetInputPin(1));
		Right->MakeLinkTo(Branch->GetInputPin(2));
		Branch->GetOutputPin(0)->MakeLinkTo(Output);
		Graph->NotifyGraphChanged();
	};
	Connect();
	FString Error;
	auto Inspect = [&]()
	{
		const auto Result = MakeShared<FJsonObject>();
		if (!ReadScriptGraph(*Script, TEXT("standalone"), Result, Error)) { AddError(Error); return FString(); }
		return Result->GetStringField(TEXT("revision"));
	};
	const FString Before = Inspect();
	Graph->Nodes.Swap(0, 1);
	Branch->NodePosY += 150;
	TestEqual(TEXT("physical node storage order and layout ignored"), Inspect(), Before);
	Left->BreakLinkTo(Branch->GetInputPin(1));
	Right->BreakLinkTo(Branch->GetInputPin(2));
	Left->MakeLinkTo(Branch->GetInputPin(2));
	Right->MakeLinkTo(Branch->GetInputPin(1));
	TestTrue(TEXT("real port exchange is semantic"), Inspect() != Before);
	if (!Graph->RemoveNode(Branch)) { AddError(TEXT("Cannot remove original branch.")); return false; }
	Branch = BranchTests::Branch(*Graph, TEXT("If"));
	if (!Branch) { AddError(TEXT("Cannot recreate branch.")); return false; }
	Connect();
	TestEqual(TEXT("new IDs with original wiring are equivalent"), Inspect(), Before);
	return true;
}

#endif
