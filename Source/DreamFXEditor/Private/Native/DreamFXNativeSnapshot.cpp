#include "Native/DreamFXNativeSnapshot.h"

#include "Diff/DreamFXLossReview.h"
#include "EdGraph/EdGraphPin.h"
#include "Generation/DreamFXProvenance.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Native/DreamFXPackageRevision.h"
#include "NiagaraDataInterface.h"
#include "NiagaraEditorDataBase.h"
#include "NiagaraEffectType.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraRendererProperties.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraScriptVariable.h"
#include "NiagaraSimulationStageBase.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"
#include "Compat/DreamFXObjectTraversal.h"

namespace UE::DreamFX::Editor::NativeScopes
{
	FString Compact(const FObject& Value)
	{
		FString Text;
		FJsonSerializer::Serialize(Value, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text));
		return Text;
	}

	FString Digest(const FString& Value)
	{
		FMD5 Hash;
		Hash.Update(reinterpret_cast<const uint8*>(*Value), Value.Len() * sizeof(TCHAR));
		uint8 Bytes[16];
		Hash.Final(Bytes);
		return BytesToHex(Bytes, UE_ARRAY_COUNT(Bytes));
	}

	static FString Segment(const FString& Name)
	{
		return Name.Replace(TEXT("%"), TEXT("%25")).Replace(TEXT("/"), TEXT("%2F"));
	}

	// A save serializes both the package-wide map and per-object maps, including
	// owners not reached by the stack walk. Sort the length-framed records so
	// map insertion order is irrelevant. Do not expose artists' notes in JSON.
	static FString PackageMetadata(const FMetaData& Metadata)
	{
		TArray<FString> Records;
		auto Append = [&](const FString& Owner, const TMap<FName, FString>& Map)
		{
			for (const auto& Pair : Map)
			{
				const FString Key = Pair.Key.ToString();
				Records.Add(FString::FromInt(Owner.Len()) + TEXT(":") + Owner
					+ FString::FromInt(Key.Len()) + TEXT(":") + Key
					+ FString::FromInt(Pair.Value.Len()) + TEXT(":") + Pair.Value);
			}
		};
		Append(TEXT("root"), Metadata.RootMetaDataMap);
		for (const auto& Pair : Metadata.ObjectMetaDataMap)
		{
			Append(TEXT("object:") + Pair.Key.ToString(), Pair.Value);
		}
		Records.Sort([](const FString& A, const FString& B) { return A.Compare(B, ESearchCase::CaseSensitive) < 0; });
		return Digest(FString::Join(Records, TEXT("")));
	}

	// No schema probing, view models, exporting scripts or normalizing node identity.
	// Include the complete value even when only a short heading will be shown.
	static FObject Properties(const void* Address, const UStruct* Type, bool bPersistentEditorState = false)
	{
		FObject Fields = MakeShared<FJsonObject>();
		for (TFieldIterator<FProperty> It(Type); It; ++It)
		{
			if ((!bPersistentEditorState && (!It->HasAnyPropertyFlags(CPF_Edit) || It->HasAnyPropertyFlags(CPF_DuplicateTransient)))
				|| It->HasAnyPropertyFlags(CPF_Transient | CPF_SkipSerialization | CPF_Deprecated))
			{
				continue;
			}
			for (int32 I = 0; I < It->ArrayDim; ++I)
			{
				FString Value;
				// Equal data and delta request a full export. A null delta would
				// silently elide zero, false and null object values from the snapshot.
				It->ExportText_InContainer(I, Value, Address, Address, nullptr, PPF_None);
				Fields->SetStringField(It->ArrayDim == 1 ? It->GetName() :
					FString::Printf(TEXT("%s[%d]"), *It->GetName(), I), Value);
			}
		}
		return Fields;
	}

	static void Parameter(const FObject& Out, const FNiagaraParameterStore& Store, const FNiagaraVariableWithOffset& Var)
	{
		Out->SetStringField(TEXT("parameter"), Var.GetName().ToString());
		Out->SetStringField(TEXT("type"), Var.GetType().GetName());
		const TArray<uint8>& Bytes = Store.GetParameterDataArray();
		if (Var.IsUObject() || Var.IsDataInterface())
		{
			const UObject* Object = Var.IsDataInterface() ? static_cast<UObject*>(Store.GetDataInterface(Var.Offset))
				: Store.GetUObject(Var.Offset).Get();
			Out->SetStringField(TEXT("storage"), TEXT("object"));
			Out->SetStringField(TEXT("object"), GetPathNameSafe(Object));
			return;
		}
		const int32 Size = Var.GetSizeInBytes();
		if (Var.Offset < 0 || Size <= 0 || Var.Offset > Bytes.Num() - Size)
		{
			Out->SetStringField(TEXT("storage"), TEXT("invalid"));
			return;
		}
		const uint8* Data = Bytes.GetData() + Var.Offset;
		Out->SetStringField(TEXT("bytes"), BytesToHex(Data, Size));
		const FNiagaraTypeDefinition& Type = Var.GetType();
		if (Type == FNiagaraTypeDefinition::GetIntDef() || Type == FNiagaraTypeDefinition::GetBoolDef())
		{
			int32 Value;
			FMemory::Memcpy(&Value, Data, sizeof(Value));
			Out->SetStringField(TEXT("value"), Type == FNiagaraTypeDefinition::GetIntDef()
				? FString::FromInt(Value) : FString(Value ? TEXT("true") : TEXT("false")));
		}
		else if (Type == FNiagaraTypeDefinition::GetFloatDef() || Type == FNiagaraTypeDefinition::GetVec2Def()
			|| Type == FNiagaraTypeDefinition::GetVec3Def() || Type == FNiagaraTypeDefinition::GetVec4Def()
			|| Type == FNiagaraTypeDefinition::GetColorDef())
		{
			TArray<FString> Channels;
			for (int32 I = 0; I < Size; I += sizeof(float))
			{
				float Value;
				FMemory::Memcpy(&Value, Data + I, sizeof(Value));
				Channels.Add(FString::Printf(TEXT("%.9g"), double(Value)));
			}
			Out->SetStringField(TEXT("value"), Channels.Num() == 1 ? Channels[0] :
				TEXT("(") + FString::Join(Channels, TEXT(", ")) + TEXT(")"));
		}
	}

	struct FReader
	{
		FSnapshot& Snapshot;
		TSet<const UPackage*> SeenPackages;
		TSet<const UNiagaraGraph*> SeenGraphs;
		FString State;

		explicit FReader(FSnapshot& InSnapshot) : Snapshot(InSnapshot) {}

		void Block(const FString& Reason)
		{
			if (Snapshot.Blocker.IsEmpty()) { Snapshot.Blocker = Reason; }
		}

		FEntry& Add(const FString& Path, const FString& Kind, const FString& Name)
		{
			FEntry& Row = Snapshot.Entries.AddDefaulted_GetRef();
			Row.Path = Path;
			Row.Kind = Kind;
			Row.Name = Name;
			Row.Detail->SetStringField(TEXT("scope"), Path);
			Row.Detail->SetStringField(TEXT("kind"), Kind);
			Row.Detail->SetStringField(TEXT("name"), Name);
			return Row;
		}

		void Observe(const UObject* Object)
		{
			if (!Object) { return; }
			State += Object->GetPathName() + FString::Printf(TEXT("#%u"), GetTypeHash(FWeakObjectPtr(Object)));
			UPackage* Package = Object->GetOutermost();
			if (SeenPackages.Contains(Package)) { return; }
			SeenPackages.Add(Package);
			FString Filename, FileHash;
			if (FPackageName::DoesPackageExist(Package->GetName(), &Filename))
			{
				TArray<FLossReview::FFile> Files;
				if (FLossReview::ReadPackage(Filename, Files))
				{
					for (const FLossReview::FFile& File : Files) { FileHash += File.Extension + File.Sha1; }
				}
			}
			State += Package->GetName() + TEXT(":") + FileHash;
			FString Reason;
			if (!FileHash.IsEmpty() && !HasCurrentSavedPackage(Package, Reason))
			{
				if (Snapshot.DiskBlocker.IsEmpty()) { Snapshot.DiskBlocker = Reason; }
				State += TEXT(":untrusted:") + Reason;
			}
			if (Package == Snapshot.System->GetOutermost())
			{
				Snapshot.Filename = Filename;
				Snapshot.FileDigest = FileHash;
				return;
			}
			State += Package->IsDirty() ? TEXT(":1") : TEXT(":0");
			Snapshot.Dependencies.Add(MakeShared<FJsonValueString>(Package->GetName()));
			if (Package->IsDirty() || FileHash.IsEmpty()) { Block(TEXT("Unsaved or unavailable dependency: ") + Package->GetName()); }
		}

		void Graph(UNiagaraGraph* GraphObject, const FString& Owner)
		{
			if (!GraphObject || SeenGraphs.Contains(GraphObject)) { return; }
			SeenGraphs.Add(GraphObject);
			Observe(GraphObject);
			State += GraphObject->GetChangeID().ToString();
			for (UEdGraphNode* Node : GraphObject->Nodes)
			{
				if (!Node) { Block(TEXT("Missing graph node.")); continue; }
				State += Node->NodeGuid.ToString() + Node->GetClass()->GetName() + Node->NodeComment;
				State += FString::Printf(TEXT(":%g,%g:%d"), double(Node->GetNodePosX()), double(Node->GetNodePosY()),
					int32(Node->GetDesiredEnabledState()));
				State += Compact(Properties(Node, Node->GetClass()));
				if (UNiagaraNode* NiagaraNode = Cast<UNiagaraNode>(Node)) { State += NiagaraNode->GetChangeId().ToString(); }
				if (UNiagaraNodeFunctionCall* Call = Cast<UNiagaraNodeFunctionCall>(Node))
				{
					State += Call->GetFunctionName() + Call->SelectedScriptVersion.ToString();
					Observe(Call->FunctionScript);
					if (Call->FunctionScript)
					{
						FVersionedNiagaraScriptData* Data = Call->FunctionScript->GetScriptData(Call->SelectedScriptVersion);
						if (!Data) { Block(TEXT("Missing script version: ") + Call->GetFunctionName()); }
						else if (const UNiagaraScriptSource* Source = Cast<UNiagaraScriptSource>(Data->GetSource()))
						{
							State += Source->NodeGraph ? Source->NodeGraph->GetChangeID().ToString() : FString();
						}
					}
				}
				if (const FStrProperty* Hlsl = FindFProperty<FStrProperty>(Node->GetClass(), TEXT("CustomHlsl")))
				{
					FEntry& Row = Add(Owner + TEXT("/hlsl/") + Node->NodeGuid.ToString(), TEXT("hlsl"), Node->GetName());
					Row.Detail->SetStringField(TEXT("text"), Hlsl->GetPropertyValue_InContainer(Node));
				}
				for (const UEdGraphPin* Pin : Node->Pins)
				{
					if (!Pin) { Block(TEXT("Missing graph pin.")); continue; }
					State += Pin->PinId.ToString() + Pin->PinName.ToString() + Pin->DefaultValue + Pin->DefaultTextValue.ToString();
					State += GetPathNameSafe(Pin->DefaultObject) + Pin->PinType.PinCategory.ToString();
					State += GetPathNameSafe(Pin->PinType.PinSubCategoryObject.Get());
					for (const UEdGraphPin* Other : Pin->LinkedTo)
					{
						if (Other) { State += Other->PinId.ToString(); }
						else { Block(TEXT("Broken pin link.")); }
					}
				}
			}
		}

		void Module(const FString& StackPath, UNiagaraNodeFunctionCall& Call, UNiagaraScript& Script,
			UNiagaraGraph& GraphObject, const FString& Prefix, bool bAllowLiteral)
		{
			const FString Path = StackPath + TEXT("/module/") + Call.NodeGuid.ToString();
			const FString Name = Call.GetFunctionName();
			FEntry& Row = Add(Path, TEXT("module"), Name);
			Row.Alias = GetNameSafe(Call.FunctionScript.Get());
			Row.Detail->SetStringField(TEXT("script"), GetPathNameSafe(Call.FunctionScript.Get()));
			Row.Detail->SetStringField(TEXT("version"), Call.SelectedScriptVersion.ToString());
			Row.Detail->SetBoolField(TEXT("enabled"), Call.IsNodeEnabled());
			if (!Call.NodeGuid.IsValid()) { Block(TEXT("Invalid module identity.")); }

			const FString InputPrefix = Name + TEXT(".");
			TSet<FName> Overrides;
			int32 CallsWithName = 0;
			for (UEdGraphNode* Node : GraphObject.Nodes)
			{
				if (!Node) { continue; }
				const UNiagaraNodeFunctionCall* Other = Cast<UNiagaraNodeFunctionCall>(Node);
				if (Other && Other->GetFunctionName().Equals(Name, ESearchCase::IgnoreCase)) { ++CallsWithName; }
				if (Node != &Call && Node->GetClass()->GetFName() != TEXT("NiagaraNodeParameterMapSet")) { continue; }
				for (const UEdGraphPin* Pin : Node->Pins)
				{
					if (!Pin || Pin->Direction != EGPD_Input) { continue; }
					FString Input = Pin->PinName.ToString();
					if (Node != &Call && !Input.RemoveFromStart(InputPrefix)) { continue; }
					if (Pin->PinType.PinSubCategoryObject.Get() == FNiagaraTypeDefinition::GetParameterMapDef().GetStruct()) { continue; }
					Overrides.Add(FName(*Input));
					FEntry& Override = Add(Path + TEXT("/pin/") + Pin->PinId.ToString(), TEXT("pin"), Input);
					Override.Detail->SetBoolField(TEXT("linked"), !Pin->LinkedTo.IsEmpty());
					Override.Detail->SetBoolField(TEXT("hidden"), Pin->bHidden || Pin->bOrphanedPin);
					Override.Detail->SetStringField(TEXT("type"), GetPathNameSafe(Pin->PinType.PinSubCategoryObject.Get()));
					Override.Detail->SetStringField(TEXT("value"), Pin->DefaultValue);
				}
			}

			const FString FullPrefix = Prefix + InputPrefix;
			const FNiagaraParameterStore& Store = Script.RapidIterationParameters;
			for (const FNiagaraVariableWithOffset& Var : Store.ReadParameterVariables())
			{
				FString Input = Var.GetName().ToString();
				if (!Input.RemoveFromStart(FullPrefix) || Input.IsEmpty()) { continue; }
				FEntry& Literal = Add(Path + TEXT("/input/") + Segment(Input), TEXT("input"), Input);
				Parameter(Literal.Detail, Store, Var);
				const bool bShadowed = Overrides.Contains(FName(*Input));
				Literal.Detail->SetBoolField(TEXT("shadowed"), bShadowed);
				if (bAllowLiteral && CallsWithName == 1 && Call.IsNodeEnabled() && !bShadowed
					&& Script.GetUsage() == ENiagaraScriptUsage::ParticleUpdateScript
					&& GetPathNameSafe(Call.FunctionScript.Get()) == TEXT("/Niagara/Modules/Update/Forces/GravityForce.GravityForce")
					&& Input == TEXT("Gravity") && Var.GetType() == FNiagaraTypeDefinition::GetVec3Def()
					&& Literal.Detail->HasField(TEXT("value")))
				{
					Literal.Script = &Script;
					Literal.Parameter = Var.GetName();
					Literal.Module = FName(*Name);
				}
			}
		}

		void Stack(const FString& Owner, UNiagaraScript* Script, const FString& Prefix, bool bAllowLiteral,
			const FNiagaraEventScriptProperties* Event = nullptr, const UNiagaraSimulationStageBase* Stage = nullptr)
		{
			if (!Script) { Block(TEXT("Missing script at ") + Owner); return; }
			Observe(Script);
			const FString Usage = StaticEnum<ENiagaraScriptUsage>()->GetNameStringByValue(static_cast<int64>(Script->GetUsage()));
			const FString Path = Owner + TEXT("/stack/") + Usage + TEXT("-") + Script->GetUsageId().ToString();
			const FObject Detail = Add(Path, Event ? TEXT("event") : Stage ? TEXT("stage") : TEXT("stack"),
				Event ? Event->SourceEventName.ToString() : Stage ? Stage->SimulationStageName.ToString() : Usage).Detail;
			Snapshot.Entries.Last().StackScript = Script;
			Detail->SetStringField(TEXT("usage"), Usage);
			Detail->SetStringField(TEXT("usageId"), Script->GetUsageId().ToString());
			if (Event)
			{
				Detail->SetStringField(TEXT("sourceEmitterId"), Event->SourceEmitterID.ToString());
				Detail->SetObjectField(TEXT("settings"), Properties(Event, FNiagaraEventScriptProperties::StaticStruct()));
			}
			if (Stage)
			{
				Detail->SetBoolField(TEXT("enabled"), Stage->bEnabled);
				Detail->SetObjectField(TEXT("settings"), Properties(Stage, Stage->GetClass()));
			}
			const FNiagaraParameterStore& Store = Script->RapidIterationParameters;
			TArray<TSharedPtr<FJsonValue>> Values;
			for (const FNiagaraVariableWithOffset& Var : Store.ReadParameterVariables())
			{
				FObject Value = MakeShared<FJsonObject>();
				Parameter(Value, Store, Var);
				Values.Add(MakeShared<FJsonValueObject>(Value));
			}
			Detail->SetArrayField(TEXT("rapidIteration"), Values);
			const UNiagaraScriptSource* Source = Cast<UNiagaraScriptSource>(Script->GetLatestSource());
			UNiagaraGraph* GraphObject = Source ? Source->NodeGraph.Get() : nullptr;
			Graph(GraphObject, Owner);
			UEdGraphNode* Current = nullptr;
			if (GraphObject)
			{
				for (UEdGraphNode* Node : GraphObject->Nodes)
				{
					const UNiagaraNodeOutput* Output = Cast<UNiagaraNodeOutput>(Node);
					if (!Output || !Script->IsEquivalentUsage(Output->GetUsage()) || Output->GetUsageId() != Script->GetUsageId()) { continue; }
					if (Current)
					{
						Detail->SetStringField(TEXT("gap"), TEXT("Multiple matching graph outputs."));
						Block(TEXT("Ambiguous graph output at ") + Path);
						return;
					}
					Current = Node;
				}
			}
			if (!Current)
			{
				Detail->SetStringField(TEXT("gap"), TEXT("No matching graph output."));
				Block(TEXT("Missing graph output at ") + Path);
				return;
			}
			TArray<UNiagaraNodeFunctionCall*> Calls;
			TSet<UEdGraphNode*> Seen;
			while (Current)
			{
				if (Seen.Contains(Current)) { Block(TEXT("Cyclic parameter map at ") + Path); break; }
				Seen.Add(Current);
				UEdGraphPin* Map = nullptr;
				for (UEdGraphPin* Pin : Current->Pins)
				{
					if (Pin && Pin->Direction == EGPD_Input &&
						Pin->PinType.PinSubCategoryObject.Get() == FNiagaraTypeDefinition::GetParameterMapDef().GetStruct())
					{
						if (Map) { Block(TEXT("Ambiguous parameter map at ") + Path); return; }
						Map = Pin;
					}
				}
				if (!Map) { break; }
				if (Map->LinkedTo.Num() != 1 || !Map->LinkedTo[0]) { Block(TEXT("Broken parameter map at ") + Path); break; }
				Current = Map->LinkedTo[0]->GetOwningNode();
				if (UNiagaraNodeFunctionCall* Call = Cast<UNiagaraNodeFunctionCall>(Current)) { Calls.Add(Call); }
			}
			for (int32 Index = Calls.Num() - 1; Index >= 0; --Index)
			{
				Module(Path, *Calls[Index], *Script, *GraphObject, Prefix, bAllowLiteral);
			}
		}

		void Emitter(const FNiagaraEmitterHandle& Handle)
		{
			const FString Path = TEXT("system/emitter/") + Handle.GetId().ToString();
			const FObject Detail = Add(Path, TEXT("emitter"), Handle.GetName().ToString()).Detail;
			Detail->SetBoolField(TEXT("enabled"), Handle.GetIsEnabled());
			if (!Handle.GetId().IsValid()) { Block(TEXT("Invalid emitter identity.")); }
			if (Handle.GetEmitterMode() != ENiagaraEmitterMode::Standard || !Handle.GetEmitterData())
			{
				Detail->SetStringField(TEXT("gap"), TEXT("Non-standard emitter or missing emitter data."));
				Block(TEXT("Unsupported emitter at ") + Path);
				return;
			}
			const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
			const FVersionedNiagaraEmitter Parent = Data->GetParent();
			Observe(Parent.Emitter);
			Detail->SetStringField(TEXT("parent"), GetPathNameSafe(Parent.Emitter));
			Detail->SetStringField(TEXT("version"), Handle.GetInstance().Version.ToString());
			Detail->SetObjectField(TEXT("settings"), Properties(Data, FVersionedNiagaraEmitterData::StaticStruct()));
			const FString Prefix = TEXT("Constants.") + Handle.GetUniqueInstanceName() + TEXT(".");
			const bool bCanEdit = Handle.GetIsEnabled() && !Parent.Emitter && Data->SimTarget == ENiagaraSimTarget::CPUSim;
			Stack(Path, Data->EmitterSpawnScriptProps.Script, Prefix, false);
			Stack(Path, Data->EmitterUpdateScriptProps.Script, Prefix, false);
			Stack(Path, Data->SpawnScriptProps.Script, Prefix, false);
			Stack(Path, Data->UpdateScriptProps.Script, Prefix, bCanEdit);
			for (const FNiagaraEventScriptProperties& Event : Data->GetEventHandlers())
			{
				Stack(Path, Event.Script, Prefix, false, &Event);
			}
			for (const UNiagaraSimulationStageBase* Stage : Data->GetSimulationStages())
			{
				if (Stage) { Stack(Path, Stage->Script, Prefix, false, nullptr, Stage); }
				else { Block(TEXT("Missing simulation stage at ") + Path); }
			}
			Data->ForEachRenderer([&](UNiagaraRendererProperties* Renderer)
			{
				if (!Renderer) { Block(TEXT("Missing renderer at ") + Path); return; }
				const FObject Row = Add(Path + TEXT("/renderer/") + Renderer->GetMergeId().ToString(),
					TEXT("renderer"), Renderer->GetClass()->GetName()).Detail;
				Row->SetBoolField(TEXT("enabled"), Renderer->GetIsEnabled());
				Row->SetObjectField(TEXT("settings"), Properties(Renderer, Renderer->GetClass()));
			});
		}
	};

	void FSnapshot::Capture(UNiagaraSystem& InSystem)
	{
		*this = FSnapshot();
		System = &InSystem;
		UPackage* Package = System->GetOutermost();
		bDirty = Package->IsDirty();
		FProvenanceStamp Provenance;
		bManaged = FProvenance::Read(System, Provenance);
		if (const TMap<FName, FString>* Metadata = FMetaData::GetMapForObject(System))
		{
			for (const auto& Item : *Metadata) { bManaged |= Item.Key.ToString().StartsWith(TEXT("DreamFX.")); }
		}
		if (bManaged) { Source = FProvenance::DescribeSourceLocation(Provenance); }
		FReader Reader(*this);
		Reader.State += PackageMetadata(Package->GetMetaData());
		Reader.Observe(System);
		Reader.Observe(System->GetEffectType());
		Reader.Add(TEXT("system"), TEXT("system"), System->GetName());
		Reader.Add(TEXT("system/settings"), TEXT("settings"), TEXT("Settings")).Detail->SetObjectField(
			TEXT("settings"), Properties(System, System->GetClass()));
		const FNiagaraParameterStore& Store = System->GetExposedParameters();
		for (const FNiagaraVariableWithOffset& Var : Store.ReadParameterVariables())
		{
			const FString Name = Var.GetName().ToString();
			Parameter(Reader.Add(TEXT("system/user/") + Segment(Name), TEXT("user"), Name).Detail, Store, Var);
		}
		Reader.Stack(TEXT("system"), System->GetSystemSpawnScript(), TEXT("Constants."), false);
		Reader.Stack(TEXT("system"), System->GetSystemUpdateScript(), TEXT("Constants."), false);
		for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles()) { Reader.Emitter(Handle); }
		// Embedded data interfaces (including curve keys) and private graphs can
		// change without changing the path of the reference on a stack node.
		TArray<UObject*> Inner;
		GetObjectsWithOuter(System, Inner, ObjectTraversal::Nested, RF_Transient);
		Inner.Sort([](const UObject& A, const UObject& B) { return A.GetPathName() < B.GetPathName(); });
		for (UObject* Object : Inner)
		{
			// The editor's playback range, folders, stack notes, parameter metadata
			// and overview graph contain saved fields without CPF_Edit.
			if (Object->IsA<UNiagaraEditorDataBase>() || Object->IsA<UNiagaraEditorParametersAdapterBase>()
				|| Object->IsA<UNiagaraScriptVariable>() || Object->GetTypedOuter<UNiagaraEditorDataBase>()
				|| Object->GetTypedOuter<UNiagaraEditorParametersAdapterBase>())
			{
				Reader.State += Digest(Object->GetPathName()) + Digest(Compact(Properties(Object, Object->GetClass(), true)));
			}
			if (const UNiagaraDataInterface* Interface = Cast<UNiagaraDataInterface>(Object))
			{
				Reader.State += Interface->GetPathName() + Compact(Properties(Interface, Interface->GetClass()));
			}
			else if (UNiagaraGraph* Graph = Cast<UNiagaraGraph>(Object))
			{
				const FString Owner = TEXT("system/private/") + Segment(Graph->GetPathName(System));
				Reader.Graph(Graph, Owner);
			}
		}
		Context = Digest(Reader.State);
		Reader.State = Context + (bDirty ? TEXT(":1") : TEXT(":0"));
		TSet<FString> Paths;
		for (const FEntry& Entry : Entries)
		{
			if (Paths.Contains(Entry.Path)) { Reader.Block(TEXT("Ambiguous identity: ") + Entry.Path); }
			Paths.Add(Entry.Path);
			Reader.State += Compact(Entry.Detail);
		}
		static const FString Session = FGuid::NewGuid().ToString() + FPaths::ProjectDir();
		Stamp = Digest(Session + Reader.State + Source + Provenance.SourceHash + Blocker + (bManaged ? TEXT("M") : TEXT("N")));
	}

	FString FSnapshot::Revision(const FString& Path) const
	{
		return Digest(Stamp + Path);
	}
}
