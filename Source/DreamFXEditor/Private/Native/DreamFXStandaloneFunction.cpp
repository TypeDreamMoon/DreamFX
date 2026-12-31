#include "Native/DreamFXStandaloneInternal.h"

#include "DreamFXTypes.h"
#include "EdGraph/EdGraphSchema.h"
#include "Native/DreamFXGraphs.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeInput.h"
#include "NiagaraNodeOp.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::Standalone
{
	// Use native numeric ops. Free-form HLSL, DI calls and private script paths are not
	// alternate spellings of this declaration and must never be accepted by accident.
	struct FOperation
	{
		const TCHAR* Name;
		const TCHAR* Native;
	};

	static constexpr FOperation Operations[] = {
		{ TEXT("Add"), TEXT("Numeric::Add") },
		{ TEXT("Subtract"), TEXT("Numeric::Subtract") },
		{ TEXT("Multiply"), TEXT("Numeric::Mul") }
	};

	// The standalone graph form is closed over native types. Reject private tokens and
	// content paths before decoding, including nested node, variable and pin metadata.
	static bool LocalGraph(const TSharedPtr<FJsonValue>& Value, int32 Depth = 0)
	{
		if (!Value || Depth > 64) { return false; }
		if (Value->Type == EJson::Object)
		{
			for (const auto& Pair : Value->AsObject()->Values)
			{
				if (!LocalGraph(Pair.Value, Depth + 1)) { return false; }
			}
		}
		else if (Value->Type == EJson::Array)
		{
			for (const auto& Item : Value->AsArray())
			{
				if (!LocalGraph(Item, Depth + 1)) { return false; }
			}
		}
		else if (Value->Type == EJson::String)
		{
			const FString Text = Value->AsString().TrimStartAndEnd();
			if (Text.StartsWith(TEXT("private:")) || (Text.StartsWith(TEXT("/"))
				&& !Text.StartsWith(TEXT("/Script/")) && !Text.StartsWith(TEXT("//"))
				&& !Text.StartsWith(TEXT("/*")))) { return false; }
		}
		return true;
	}

	static bool BuildGraph(const FJsonObject& Declaration, FBuild& Build, FString& Error)
	{
		if (!CheckKeys(Declaration, {TEXT("scriptGraph")}, Error)) { return false; }
		const TSharedPtr<FJsonObject>* Document = nullptr;
		FString Owner, Usage;
		bool bRestorable = false;
		if (!Declaration.TryGetObjectField(TEXT("scriptGraph"), Document) || !Document || !Document->IsValid()
			|| !(*Document)->TryGetStringField(TEXT("owner"), Owner) || Owner != TEXT("standalone")
			|| !(*Document)->TryGetStringField(TEXT("usage"), Usage) || Usage != TEXT("Function")
			|| !(*Document)->TryGetBoolField(TEXT("canRestore"), bRestorable) || !bRestorable
			|| !LocalGraph((*Document)->TryGetField(TEXT("graph"))))
		{
			Error = TEXT("Expected a complete self-contained standalone Function graph without private or external references.");
			return false;
		}
		UNiagaraScript* Script = NewObject<UNiagaraScript>(GetTransientPackage(), NAME_None, RF_Transactional);
		Build.Candidate.Reset(Script);
		Script->Usage = ENiagaraScriptUsage::Function;
		Script->CheckVersionDataAvailable();
		FVersionedNiagaraScriptData* Data = Script->GetLatestScriptData();
		if (!Data) { Error = TEXT("No native function version."); return false; }
		Data->Version.VersionGuid = Build.Version;
		Script->ExposeVersion(Build.Version);
		if (!RestoreScriptGraph(*Script, Document->ToSharedRef(), Error)) { return false; }

		// Hash what Niagara actually received. A stale or forged revision in a request
		// must never stand in for the restored graph.
		const auto Actual = MakeShared<FJsonObject>();
		if (!ReadScriptGraph(*Script, TEXT("standalone"), Actual, Error)) { return false; }
		Build.SourceDigest = Actual->GetStringField(TEXT("revision"));
		return true;
	}

	bool BuildFunction(const FJsonObject& Declaration, FBuild& Build, FString& Error)
	{
		if (Declaration.HasField(TEXT("scriptGraph"))) { return BuildGraph(Declaration, Build, Error); }
		if (!CheckKeys(Declaration, {TEXT("operation"), TEXT("type")}, Error)) { return false; }
		FString Operation;
		FString Type;
		Declaration.TryGetStringField(TEXT("operation"), Operation);
		Declaration.TryGetStringField(TEXT("type"), Type);
		const FOperation* Op = nullptr;
		for (const FOperation& Entry : Operations)
		{
			if (Operation == Entry.Name) { Op = &Entry; }
		}
		if (!Op || (Type != TEXT("float") && Type != TEXT("Vector")))
		{
			Error = TEXT("Function requires Add, Subtract or Multiply and a float or Vector type.");
			return false;
		}

		UNiagaraScript* Script = NewObject<UNiagaraScript>(GetTransientPackage(), NAME_None, RF_Transactional);
		Build.Candidate.Reset(Script);
		Script->Usage = ENiagaraScriptUsage::Function;
		Script->CheckVersionDataAvailable();
		FVersionedNiagaraScriptData* Data = Script->GetLatestScriptData();
		if (!Data) { Error = TEXT("No native function version."); return false; }
		Data->Version.VersionGuid = Build.Version;
		Script->ExposeVersion(Build.Version);

		UNiagaraScriptSource* Source = NewObject<UNiagaraScriptSource>(Script, NAME_None, RF_Transactional);
		UNiagaraGraph* Graph = NewObject<UNiagaraGraph>(Source, NAME_None, RF_Transactional);
		Source->NodeGraph = Graph;
		const UEdGraphSchema* Schema = Graph->GetSchema();
		if (!Schema) { Error = TEXT("Missing Niagara graph schema."); return false; }

		const FNiagaraTypeDefinition ValueType = Type == TEXT("float")
			? FNiagaraTypeDefinition::GetFloatDef() : FNiagaraTypeDefinition::GetVec3Def();
		FGraphNodeCreator<UNiagaraNodeOp> OpCreator(*Graph);
		UNiagaraNodeOp* Node = OpCreator.CreateNode();
		Node->OpName = FName(Op->Native);
		OpCreator.Finalize();

		for (int32 Index = 0; Index < 2; ++Index)
		{
			FGraphNodeCreator<UNiagaraNodeInput> Creator(*Graph);
			UNiagaraNodeInput* Input = Creator.CreateNode();
			Input->Input = FNiagaraVariable(ValueType, Index == 0 ? TEXT("A") : TEXT("B"));
			Input->Input.AllocateData();
			Input->Usage = ENiagaraInputNodeUsage::Parameter;
			Input->CallSortPriority = Index;
			Input->NodePosX = -300;
			Input->NodePosY = Index * 140;
			Creator.Finalize();
			if (!Node->GetInputPin(Index) || !Input->GetOutputPin(0)
				|| !Schema->TryCreateConnection(Input->GetOutputPin(0), Node->GetInputPin(Index)))
			{
				Error = TEXT("Could not wire function input ") + Input->Input.GetName().ToString();
				return false;
			}
		}
		FGraphNodeCreator<UNiagaraNodeOutput> OutputCreator(*Graph);
		UNiagaraNodeOutput* Output = OutputCreator.CreateNode();
		Output->SetUsage(ENiagaraScriptUsage::Function);
		Output->Outputs.Add(FNiagaraVariable(ValueType, TEXT("Result")));
		Output->NodePosX = 300;
		OutputCreator.Finalize();
		if (!Node->GetOutputPin(0) || !Output->GetInputPin(0)
			|| !Schema->TryCreateConnection(Node->GetOutputPin(0), Output->GetInputPin(0)))
		{
			Error = TEXT("Could not wire function result.");
			return false;
		}

		Graph->NotifyGraphChanged();
		Script->SetLatestSource(Source);
		Script->RequestCompile(Build.Version, true);
		const ENiagaraScriptCompileStatus Status = Script->GetLastCompileStatus();
		if ((Status != ENiagaraScriptCompileStatus::NCS_UpToDate
			&& Status != ENiagaraScriptCompileStatus::NCS_UpToDateWithWarnings)
			|| !Script->AreScriptAndSourceSynchronized(Build.Version))
		{
			Error = FString::Printf(TEXT("Function compilation did not finish successfully (%d). %s"),
				static_cast<int32>(Status), *Script->GetVMExecutableData().ErrorMsg);
			return false;
		}
		Build.SourceDigest = HashSourceText(Operation + TEXT("|") + Type);
		return true;
	}

	bool DescribeFunction(UObject* Object, const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		UNiagaraScript* Script = Cast<UNiagaraScript>(Object);
		if (!Script || Script->GetUsage() != ENiagaraScriptUsage::Function || !Script->GetLatestScriptData())
		{
			Error = TEXT("Expected a standalone Niagara Function with an exposed version.");
			return false;
		}
		const FGuid Version = Script->GetExposedVersion().VersionGuid;
		const UNiagaraScriptSource* Source = Cast<UNiagaraScriptSource>(Script->GetSource(Version));
		if (!Source || !Source->NodeGraph || !Source->NodeGraph->IsIn(Script))
		{
			Error = TEXT("Function has no graph owned by this script.");
			return false;
		}
		Result->SetStringField(TEXT("version"), Version.ToString());
		Result->SetStringField(TEXT("usage"), TEXT("Function"));
		Result->SetNumberField(TEXT("versionCount"), Script->GetAllAvailableVersions().Num());
		Result->SetNumberField(TEXT("nodeCount"), Source->NodeGraph->Nodes.Num());
		TArray<TSharedPtr<FJsonValue>> Ops;
		for (const UEdGraphNode* Node : Source->NodeGraph->Nodes)
		{
			if (const UNiagaraNodeOp* Op = Cast<UNiagaraNodeOp>(Node))
			{
				Ops.Add(MakeShared<FJsonValueString>(Op->OpName.ToString()));
			}
		}
		Result->SetArrayField(TEXT("operations"), Ops);
		const auto Document = MakeShared<FJsonObject>();
		if (!ReadScriptGraph(*Script, TEXT("standalone"), Document, Error)) { return false; }
		Result->SetObjectField(TEXT("scriptGraph"), Document);
		return true;
	}
}
