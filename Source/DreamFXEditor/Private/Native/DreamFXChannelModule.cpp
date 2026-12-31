#include "Native/DreamFXChannelPair.h"

#if DREAMFX_CHANNEL_API_AVAILABLE
#include "EdGraph/EdGraph.h"
#include "EdGraphSchema_Niagara.h"
#include "Generation/DreamFXGraphSurgeon.h"
#include "NiagaraDataInterface.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeInput.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "UObject/UnrealType.h"

namespace UE::DreamFX::Editor::Channel
{
	// The concrete DI headers are internal to Niagara. Use their reflected public
	// properties and the runtime class's actual signature rather than hardcoding pins.
	static UClass* InterfaceClass(bool bWriter)
	{
		return FindObject<UClass>(nullptr, bWriter
			? TEXT("/Script/Niagara.NiagaraDataInterfaceDataChannelWrite")
			: TEXT("/Script/Niagara.NiagaraDataInterfaceDataChannelRead"));
	}

	static bool CheckChannelBinding(UNiagaraDataInterface* DI, UNiagaraDataChannelAsset* Asset, bool bWriter, bool bInitialize);

	static bool BoundInterface(UNiagaraNodeInput& Node, UNiagaraDataChannelAsset* Asset, bool bWriter, bool bInitialize)
	{
		const auto* Object = FindFProperty<FObjectProperty>(Node.GetClass(), TEXT("DataInterface"));
		auto* DI = Object ? Cast<UNiagaraDataInterface>(Object->GetObjectPropertyValue_InContainer(&Node)) : nullptr;
		return DI && DI->GetOuter() == &Node && !Node.IsExposed() && CheckChannelBinding(DI, Asset, bWriter, bInitialize);
	}

	static bool CheckChannelBinding(UNiagaraDataInterface* DI, UNiagaraDataChannelAsset* Asset, bool bWriter, bool bInitialize)
	{
		if (!DI || DI->GetClass() != InterfaceClass(bWriter)) { return false; }
		auto* Ref = FindFProperty<FObjectProperty>(DI->GetClass(), TEXT("Channel"));
		if (!Ref || Ref->PropertyClass != UNiagaraDataChannelAsset::StaticClass()) { return false; }
		auto Flag = [&](FName Name, bool Expected)
		{
			auto* Property = FindFProperty<FBoolProperty>(DI->GetClass(), Name);
			if (!Property) { return false; }
			if (bInitialize) { Property->SetPropertyValue_InContainer(DI, Expected); }
			return Property->GetPropertyValue_InContainer(DI) == Expected;
		};
		if (bWriter)
		{
			auto* Count = FindFProperty<FUInt32Property>(DI->GetClass(), TEXT("AllocationCount"));
			if (!Count || !Flag(TEXT("bPublishToGame"), true) || !Flag(TEXT("bPublishToCPU"), true)
				|| !Flag(TEXT("bPublishToGPU"), false)) { return false; }
			if (bInitialize) { Count->SetPropertyValue_InContainer(DI, 1); }
			if (Count->GetPropertyValue_InContainer(DI) != 1) { return false; }
		}
		else if (!Flag(TEXT("bAutoLinkToSpawningNDC"), false) || !Flag(TEXT("bReadCurrentFrame"), true)) { return false; }
		if (bInitialize)
		{
			Ref->SetObjectPropertyValue_InContainer(DI, Asset);
			FPropertyChangedEvent Change(Ref, EPropertyChangeType::ValueSet);
			DI->PostEditChangeProperty(Change);
		}
		return Ref->GetObjectPropertyValue_InContainer(DI) == Asset;
	}

	static bool ResolveSignature(UClass* Class, bool bWriter, FNiagaraFunctionSignature& Out)
	{
		if (!Class || !Class->IsChildOf(UNiagaraDataInterface::StaticClass())) { return false; }
		TArray<FNiagaraFunctionSignature> Signatures;
		Class->GetDefaultObject<UNiagaraDataInterface>()->GetFunctionSignatures(Signatures);
		const FName Wanted = bWriter ? TEXT("Write") : TEXT("Read");
		int32 Matches = 0;
		for (const auto& Signature : Signatures)
		{
			if (Signature.Name == Wanted)
			{
				++Matches;
				Out = Signature;
			}
		}
		return Matches == 1 && Out.bMemberFunction && Out.bRequiresExecPin == bWriter
			&& Out.Inputs.Num() == (bWriter ? 3 : 2) && Out.Outputs.Num() == 1
			&& Out.Inputs[0].GetType().GetClass() == Class && Out.Outputs[0].GetName() == TEXT("Success")
			&& Out.Outputs[0].GetType() == FNiagaraTypeDefinition::GetBoolDef()
			&& Out.Inputs.Last().GetName() == TEXT("Index") && Out.Inputs.Last().GetType() == FNiagaraTypeDefinition::GetIntDef()
			&& (bWriter ? Out.RequiredInputs == 3 && Out.Inputs[1].GetName() == TEXT("Emit")
				&& Out.Inputs[1].GetType() == FNiagaraTypeDefinition::GetBoolDef() : Out.RequiredOutputs == 1);
	}

	static FName ResultName(bool bWriter)
	{
		return bWriter ? TEXT("Particles.DFXSent") : TEXT("Particles.DFXReceived");
	}

	static FName FieldName(const FNiagaraVariable& Field)
	{
		return FName(*(TEXT("Particles.DFX_") + Field.GetName().ToString()));
	}

	bool FPair::BuildModule(UNiagaraScript& Script, bool bWriter, FString& Error) const
	{
		UClass* Class = InterfaceClass(bWriter);
		FNiagaraFunctionSignature Function;
		if (!ResolveSignature(Class, bWriter, Function))
		{
			Error = TEXT("Missing or incompatible Niagara Data Channel Read/Write signature.");
			return false;
		}
		auto Surgeon = FGraphSurgeon::Create(Error);
		if (!Surgeon) { return false; }
		for (const FNiagaraVariable& Value : Values)
		{
			if (bWriter) { Function.AddInput(Value); }
			else { Function.AddOutput(FNiagaraVariable(Value.GetType(), Value.GetName())); }
		}

		Script.Usage = ENiagaraScriptUsage::Module;
		Script.CheckVersionDataAvailable();
		auto* Data = Script.GetLatestScriptData();
		if (!Data) { Error = TEXT("Cannot initialize script version."); return false; }
		Data->ModuleUsageBitmask = 1 << static_cast<int32>(ENiagaraScriptUsage::ParticleSpawnScript);
		Data->Category = FText::FromString(TEXT("DreamFX Data Channels"));
		auto* Source = NewObject<UNiagaraScriptSource>(&Script, NAME_None, RF_Transactional);
		auto* Graph = NewObject<UNiagaraGraph>(Source, NAME_None, RF_Transactional);
		Source->NodeGraph = Graph;

		FGraphNodeCreator<UNiagaraNodeInput> MapCreator(*Graph);
		auto* Map = MapCreator.CreateNode();
		Map->Input = FNiagaraVariable(FNiagaraTypeDefinition::GetParameterMapDef(), TEXT("MapIn"));
		Map->Usage = ENiagaraInputNodeUsage::Parameter;
		Map->NodePosX = -640;
		MapCreator.Finalize();

		FGraphNodeCreator<UNiagaraNodeInput> DICreator(*Graph);
		auto* Input = DICreator.CreateNode();
		Input->Usage = ENiagaraInputNodeUsage::Parameter;
		Input->ExposureOptions.bExposed = false;
		// An unqualified name is prefixed only by the translator for standalone
		// modules, leaving the compiler's object table unable to find the interface.
		Input->Input = FNiagaraVariable(FNiagaraTypeDefinition(Class), FName(*(TEXT("Emitter.DFX_") + Script.GetName())));
		Input->NodePosX = -640;
		Input->NodePosY = 180;
		DICreator.Finalize();
		if (!BoundInterface(*Input, Channel, bWriter, true))
		{
			Error = TEXT("Niagara did not create a compatible owned channel data interface.");
			return false;
		}

		FGraphNodeCreator<UNiagaraNodeFunctionCall> CallCreator(*Graph);
		auto* Call = CallCreator.CreateNode();
		Call->Signature = Function;
		Call->NodePosX = -300;
		Call->NodePosY = bWriter ? 0 : 180;
		CallCreator.Finalize();

		auto* Set = Surgeon->CreateParameterMapSet(*Graph);
		const auto* Schema = Graph->GetSchema();
		if (!Set || !Schema) { Error = TEXT("Missing channel module map-set node or schema."); return false; }
		Set->NodePosX = 150;

		FGraphNodeCreator<UNiagaraNodeOutput> OutCreator(*Graph);
		auto* Output = OutCreator.CreateNode();
		Output->SetUsage(ENiagaraScriptUsage::Module);
		Output->Outputs.Add(FNiagaraVariable(FNiagaraTypeDefinition::GetParameterMapDef(), TEXT("Output")));
		Output->NodePosX = 520;
		OutCreator.Finalize();

		auto Link = [&](UEdGraphPin* From, UEdGraphPin* To)
		{
			return From && To && Schema->TryCreateConnection(From, To);
		};
		auto* Success = Surgeon->AddTypedPin(*Set, EGPD_Input, FNiagaraTypeDefinition::GetBoolDef(), ResultName(bWriter));
		if (!Link(Input->GetOutputPin(0), Call->GetInputPin(bWriter ? 1 : 0))
			|| (bWriter && !Link(Map->GetOutputPin(0), Call->GetInputPin(0)))
			|| !Link(bWriter ? Call->GetOutputPin(0) : Map->GetOutputPin(0), Set->GetInputPin(0))
			|| !Link(Call->GetOutputPin(bWriter ? 1 : 0), Success)
			|| !Link(Set->GetOutputPin(0), Output->GetInputPin(0)))
		{
			Error = TEXT("Niagara rejected the channel call, success or parameter map wiring.");
			return false;
		}
		if (!bWriter)
		{
			for (const FNiagaraVariable& Value : Values)
			{
				auto* Destination = Surgeon->AddTypedPin(*Set, EGPD_Input, Value.GetType(), FieldName(Value));
				if (!Link(Call->FindPin(Value.GetName(), EGPD_Output), Destination))
				{
					Error = TEXT("Reader could not publish particle attribute ") + Value.GetName().ToString();
					return false;
				}
			}
		}
		if (!Surgeon->FinalizeParameterMapPins(*Graph, Error)) { return false; }
		Graph->NotifyGraphChanged();
		Script.SetLatestSource(Source);
		return CheckModule(Script, bWriter, Error);
	}

	static bool Linked(const UEdGraphPin* From, const UEdGraphPin* To)
	{
		return From && To && From->LinkedTo.Num() == 1 && To->LinkedTo.Num() == 1
			&& From->LinkedTo[0] == To && To->LinkedTo[0] == From;
	}

	bool FPair::CheckModule(UNiagaraScript& Script, bool bWriter, FString& Error) const
	{
		const auto* Source = Cast<UNiagaraScriptSource>(Script.GetLatestSource());
		const auto* Graph = Source ? Source->NodeGraph.Get() : nullptr;
		if (!Graph || Graph->Nodes.Num() != 5 || Script.GetUsage() != ENiagaraScriptUsage::Module)
		{
			Error = TEXT("Consumer is not the expected five-node Niagara module.");
			return false;
		}
		UNiagaraNodeFunctionCall* Call = nullptr;
		UNiagaraNodeInput* Input = nullptr;
		UNiagaraNodeInput* Map = nullptr;
		UNiagaraNode* Set = nullptr;
		UNiagaraNodeOutput* Output = nullptr;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (auto* Parameter = Cast<UNiagaraNodeInput>(Node))
			{
				if (Parameter->Input.GetType().IsDataInterface()) { Input = Parameter; }
				else if (Parameter->Input.GetType() == FNiagaraTypeDefinition::GetParameterMapDef()) { Map = Parameter; }
			}
			else if (auto* Function = Cast<UNiagaraNodeFunctionCall>(Node)) { Call = Function; }
			else if (auto* End = Cast<UNiagaraNodeOutput>(Node)) { Output = End; }
			else if (Node && Node->GetClass()->GetFName() == TEXT("NiagaraNodeParameterMapSet")) { Set = Cast<UNiagaraNode>(Node); }
		}
		FNiagaraFunctionSignature Base;
		if (!Call || !Input || !Map || !Set || !Output || !BoundInterface(*Input, Channel, bWriter, false)
			|| !ResolveSignature(InterfaceClass(bWriter), bWriter, Base) || Call->FunctionScript || Call->Signature.Name != Base.Name
			|| Call->Signature.bRequiresExecPin != bWriter || Call->Signature.RequiredInputs != Base.RequiredInputs
			|| Call->Signature.RequiredOutputs != Base.RequiredOutputs
			|| Call->Signature.Inputs.Num() != Base.Inputs.Num() + (bWriter ? Values.Num() : 0)
			|| Call->Signature.Outputs.Num() != Base.Outputs.Num() + (bWriter ? 0 : Values.Num())
			|| !Linked(Input->GetOutputPin(0), Call->GetInputPin(bWriter ? 1 : 0))
			|| (bWriter && !Linked(Map->GetOutputPin(0), Call->GetInputPin(0)))
			|| !Linked(bWriter ? Call->GetOutputPin(0) : Map->GetOutputPin(0), Set->GetInputPin(0))
			|| !Linked(Call->FindPin(TEXT("Success"), EGPD_Output), Set->FindPin(ResultName(bWriter), EGPD_Input))
			|| !Linked(Set->GetOutputPin(0), Output->GetInputPin(0)))
		{
			Error = TEXT("Consumer lost its owned channel reference, call signature, or map links.");
			return false;
		}
		for (int32 Index = 0; Index < Values.Num(); ++Index)
		{
			const FNiagaraVariable& Value = Values[Index];
			const auto* Pin = Call->FindPin(Value.GetName(), bWriter ? EGPD_Input : EGPD_Output);
			const FNiagaraVariableBase& Argument = bWriter
				? static_cast<const FNiagaraVariableBase&>(Call->Signature.Inputs[Base.Inputs.Num() + Index])
				: Call->Signature.Outputs[Base.Outputs.Num() + Index];
			if (!Pin || Argument.GetName() != Value.GetName() || Argument.GetType() != Value.GetType()
				|| UEdGraphSchema_Niagara::PinToTypeDefinition(Pin) != Value.GetType()
				|| (bWriter && (!Pin->LinkedTo.IsEmpty() || Pin->DefaultValue.IsEmpty()
					|| !UEdGraphSchema_Niagara::PinToNiagaraVariable(Pin).HoldsSameData(Value)))
				|| (!bWriter && !Linked(Pin, Set->FindPin(FieldName(Value), EGPD_Input))))
			{
				Error = TEXT("Cannot preserve exact simulation pin type, literal or link for ") + Value.GetName().ToString();
				return false;
			}
		}
		Script.RequestCompile(FGuid(), true);
		const auto Status = Script.GetLastCompileStatus();
		if (Status != ENiagaraScriptCompileStatus::NCS_UpToDate && Status != ENiagaraScriptCompileStatus::NCS_UpToDateWithWarnings)
		{
			Error = FString::Printf(TEXT("Consumer compile status %d: %s"), int32(Status), *Script.GetVMExecutableData().ErrorMsg);
			return false;
		}
		const auto& Defaults = Script.GetCachedDefaultDataInterfaces();
		if (Defaults.Num() != 1 || !CheckChannelBinding(Defaults[0].DataInterface.Get(), Channel, bWriter, false))
		{
			Error = FString::Printf(TEXT("Compiled %s did not retain its channel binding (%d defaults)."),
				*Script.GetName(), Defaults.Num());
			return false;
		}
		return true;
	}
}
#endif
