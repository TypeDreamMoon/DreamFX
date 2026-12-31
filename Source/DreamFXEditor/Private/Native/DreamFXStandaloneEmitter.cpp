#include "Native/DreamFXStandaloneInternal.h"

#include "DreamFXParser.h"
#include "Generation/DreamFXGenerator.h"
#include "Misc/PackageName.h"
#include "Misc/SecureHash.h"
#include "Native/DreamFXGraphs.h"
#include "Native/DreamFXPackageRevision.h"
#include "NiagaraEmitter.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraRendererProperties.h"
#include "NiagaraScratchPadContainer.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSystem.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::Standalone
{
	static bool FingerprintDependency(UObject& Object, FString& Digest, FString& Error)
	{
		const UPackage* Package = Object.GetOutermost();
		FString File;
		if (!Object.IsAsset() || !Object.HasAnyFlags(RF_Public) || Package->IsDirty()
			|| !FPackageName::DoesPackageExist(Package->GetName(), &File) || File.IsEmpty())
		{
			Error = TEXT("Standalone dependencies must be public, saved and clean: ") + Object.GetPathName();
			return false;
		}
		if (!HasCurrentSavedPackage(Package, Error)) { return false; }
		const FMD5Hash Hash = FMD5Hash::HashFile(*File);
		if (!Hash.IsValid()) { Error = TEXT("Could not fingerprint ") + Object.GetPathName(); return false; }
		Digest = LexToString(Hash);
		return true;
	}

	static bool RecordDependency(UObject& Object, const FGuid& Version, FBuild& Build, FString& Error)
	{
		const FString Key = Object.GetPathName() + TEXT("@") + Version.ToString();
		if (const auto* Previous = Build.DependencyObjects.Find(Key))
		{
			if (Previous->Get() == &Object) { return true; }
			Error = TEXT("Standalone dependency was replaced: ") + Key;
			return false;
		}
		FString Digest;
		if (!FingerprintDependency(Object, Digest, Error)) { return false; }
		Build.Dependencies.Add(Key, Digest);
		Build.DependencyObjects.Add(Key, &Object);
		return true;
	}

	bool RecheckDependencies(const FBuild& Build, FString& Error)
	{
		// Resolving the parent precedes transient generation, which can pump editor work.
		for (const auto& Item : Build.Dependencies)
		{
			UObject* Object = Build.DependencyObjects.FindRef(Item.Key).Get();
			FString Digest;
			if (!Object || !Item.Key.StartsWith(Object->GetPathName() + TEXT("@"), ESearchCase::CaseSensitive))
			{
				Error = TEXT("Standalone dependency disappeared or moved: ") + Item.Key;
				return false;
			}
			if (!FingerprintDependency(*Object, Digest, Error)) { return false; }
			if (Digest != Item.Value)
			{
				Error = TEXT("Standalone dependency changed during generation: ") + Item.Key;
				return false;
			}
		}
		return true;
	}

	static bool SupportsStandalone(const FVersionedNiagaraEmitterData& Data, FString& Error)
	{
		if (!Data.GetEventHandlers().IsEmpty() || !Data.GetSimulationStages().IsEmpty()
			|| (Data.ScratchPads && !Data.ScratchPads->Scripts.IsEmpty())
			|| (Data.ParentScratchPads && !Data.ParentScratchPads->Scripts.IsEmpty()))
		{
			Error = TEXT("Keep events, stages and private Scratch Pads in their original system. Standalone creation cannot rebind their owners.");
			return false;
		}
		return true;
	}

	static bool ResolveParent(const FJsonObject& Declaration, FEmitter& Emitter, FBuild& Build, FString& Error)
	{
		if (!Declaration.HasField(TEXT("parent")) && !Declaration.HasField(TEXT("parentVersion"))) { return true; }
		FGuid Version;
		FString Path, Pin;
		if (!Declaration.TryGetStringField(TEXT("parent"), Path)
			|| !Declaration.TryGetStringField(TEXT("parentVersion"), Pin)
			|| !FGuid::Parse(Pin, Version) || !Version.IsValid()
			|| !FPackageName::IsValidObjectPath(Path) || Path.Contains(TEXT(":"))
			|| !Path.Contains(TEXT(".")))
		{
			Error = TEXT("Declare a top-level native parent object path and its exact parentVersion GUID.");
			return false;
		}
		const FString Package = FPackageName::ObjectPathToPackageName(Path);
		if (Package.Equals(Build.Package, ESearchCase::IgnoreCase) || !FPackageName::DoesPackageExist(Package))
		{
			Error = Build.Package + TEXT(" -> ") + Path + TEXT(" is a self-reference or missing parent.");
			return false;
		}
		UNiagaraEmitter* Parent = LoadObject<UNiagaraEmitter>(nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_NoRedirects);
		if (!Parent || Parent->GetPathName() != Path || !Parent->bIsInheritable)
		{
			Error = TEXT("Expected an inheritable emitter at ") + Path;
			return false;
		}

		FVersionedNiagaraEmitter Current(Parent, Version);
		TSet<const UNiagaraEmitter*> Seen;
		TArray<FString> Chain { Build.Package };
		while (Current.Emitter)
		{
			Chain.Add(Current.Emitter->GetPathName() + TEXT("@") + Current.Version.ToString());
			if (Seen.Contains(Current.Emitter.Get()) || !Current.Emitter->FindVersionData(Current.Version)
				|| !Current.GetEmitterData())
			{
				Error = TEXT("Cyclic parent chain or missing version: ") + FString::Join(Chain, TEXT(" -> "));
				return false;
			}
			Seen.Add(Current.Emitter.Get());
			if (!RecordDependency(*Current.Emitter, Current.Version, Build, Error)
				|| !SupportsStandalone(*Current.GetEmitterData(), Error)) { return false; }
			Current = Current.GetEmitterData()->GetParent();
		}

		Emitter.NativeParentPath = Path;
		Emitter.NativeParentVersion = Version.ToString();
		Emitter.NativeParentLocation = Emitter.Location;
		return true;
	}

	static bool ResolveCalls(const FJsonObject& Declaration, UNiagaraEmitter& Emitter,
		const UNiagaraGraph& Graph, FBuild& Build, FString& Error)
	{
		// Short names in source may be rebound by another content plugin. Pin the exact
		// external scripts independently of the resolver before accepting the new package.
		TSet<FString> Unused;
		if (Declaration.HasField(TEXT("scripts")))
		{
			const TArray<TSharedPtr<FJsonValue>>* Scripts = nullptr;
			if (!Declaration.TryGetArrayField(TEXT("scripts"), Scripts))
			{
				Error = TEXT("scripts must be an array of script object paths.");
				return false;
			}
			for (const TSharedPtr<FJsonValue>& Value : *Scripts)
			{
				FString Path;
				if (!Value || !Value->TryGetString(Path) || !FPackageName::IsValidObjectPath(Path)
					|| Path.Contains(TEXT(":")) || Unused.Contains(Path))
				{
					Error = TEXT("Invalid or repeated standalone script declaration: ") + Path;
					return false;
				}
				Unused.Add(Path);
			}
		}
		const TSet<FString> Declared = Unused;
		for (const UEdGraphNode* Node : Graph.Nodes)
		{
			const UNiagaraNodeFunctionCall* Call = Cast<UNiagaraNodeFunctionCall>(Node);
			UNiagaraScript* Script = Call ? Call->FunctionScript.Get() : nullptr;
			// Native signatures have no script. Assignment nodes own their generated script.
			if (!Script || Script->IsIn(&Emitter)) { continue; }
			const FString Path = Script->GetPathName();
			if (!Declared.Contains(Path))
			{
				Error = TEXT("Missing declaration.scripts entry for ") + Path;
				return false;
			}
			Unused.Remove(Path);
			const FGuid Version = Call->SelectedScriptVersion.IsValid()
				? Call->SelectedScriptVersion : Script->GetExposedVersion().VersionGuid;
			if (!Script->FindVersionData(Version))
			{
				Error = TEXT("Missing version for script ") + Path;
				return false;
			}
			if (!RecordDependency(*Script, Version, Build, Error)) { return false; }
		}
		if (!Unused.IsEmpty())
		{
			Error = TEXT("Declared scripts absent from the resolved graph: ") + FString::Join(Unused.Array(), TEXT(", "));
			return false;
		}
		return true;
	}

	bool BuildEmitter(const FJsonObject& Declaration, FBuild& Build, FString& Error)
	{
		if (!CheckKeys(Declaration, {TEXT("dfe"), TEXT("parent"), TEXT("parentVersion"), TEXT("scripts")}, Error))
		{
			return false;
		}
		FString Text;
		FDocument Source;
		FDiagnosticSink Diagnostics;
		if (!Declaration.TryGetStringField(TEXT("dfe"), Text)
			|| !FParser::ParseText(Text, TEXT("Standalone.dfe"), Source, Diagnostics)
			|| Source.Kind != EDocumentKind::Emitter)
		{
			Error = TEXT("Expected one inline .dfe emitter declaration. ") + Diagnostics.FormatAll();
			return false;
		}
		FEmitter& Emitter = Source.EmitterDefinition;
		if (Emitter.Settings.ContainsByPredicate([](const FPropertyEntry& Entry)
			{ return Entry.Name.Equals(TEXT("Enabled"), ESearchCase::IgnoreCase); })
			|| Emitter.Stacks.ContainsByPredicate([](const FStack& Stack)
			{ return Stack.Kind == EStackKind::EventHandler || Stack.Kind == EStackKind::SimulationStage; }))
		{
			Error = TEXT("Standalone .dfe cannot rely on system User parameters, handle Enabled, events or stages.");
			return false;
		}
		// Examine parsed values instead of scanning comments for User. or package names.
		TFunction<bool(const FValuePtr&)> Validate = [&](const FValuePtr& Value)
		{
			if (!Value) { return true; }
			if ((Value->Kind == EValueKind::Name && Value->Text.StartsWith(TEXT("User.")))
				|| (Value->Kind == EValueKind::Hlsl && Value->Text.Contains(TEXT("User."))))
			{
				Error = TEXT("A standalone emitter cannot bind undeclared User parameters.");
				return false;
			}
			if (Value->Kind == EValueKind::String)
			{
				Error = TEXT("Quoted asset and object properties need a typed dependency declaration. Keep this emitter in its system.");
				return false;
			}
			for (const FValuePtr& Item : Value->Elements) { if (!Validate(Item)) { return false; } }
			for (const FNamedArgument& Argument : Value->Arguments) { if (!Validate(Argument.Value)) { return false; } }
			return Validate(Value->Left) && Validate(Value->Right);
		};
		for (const FPropertyEntry& Entry : Emitter.Settings) { if (!Validate(Entry.Value)) { return false; } }
		for (const FStatement& Statement : Emitter.Defaults) { if (!Validate(Statement.Value)) { return false; } }
		for (const FStack& Stack : Emitter.Stacks)
		{
			for (const FStatement& Statement : Stack.Statements)
			{
				if (!Validate(Statement.Value)) { return false; }
				for (const FNamedArgument& Argument : Statement.Arguments) { if (!Validate(Argument.Value)) { return false; } }
			}
		}
		for (const FRenderer& Renderer : Emitter.Renderers)
		{
			for (const FPropertyEntry& Entry : Renderer.Properties) { if (!Validate(Entry.Value)) { return false; } }
			for (const FRendererBinding& Binding : Renderer.Bindings)
			{
				if (Binding.Target.StartsWith(TEXT("User.")))
				{
					Error = TEXT("Standalone renderer cannot bind ") + Binding.Target;
					return false;
				}
			}
		}
		if (!ResolveParent(Declaration, Emitter, Build, Error)) { return false; }

		// Compile in an empty system, exactly as a source consumer would. No from lookup,
		// asset acquisition, incremental skip, provenance, package or external script output.
		FDocument Preview;
		Preview.Root = Source.Root;
		Preview.Name = TEXT("DreamFXStandalone/NS_Transient");
		Preview.SourceFilePath = TEXT("Standalone.dfs");
		Preview.HeaderLocation = Source.HeaderLocation;
		Preview.SourceHash = Source.SourceHash;
		Emitter.Name = FPackageName::GetShortName(Build.Package);
		Preview.Emitters.Add(Emitter);
		FGenerateOptions Options;
		Options.bTemplatePreview = true;
		Options.bSave = false;
		Options.bForce = true;
		const FGenerateResult Generated = FGenerator::Generate(Preview, Options, Diagnostics);
		if (!Generated.bSucceeded || !Generated.System || !Generated.System->HasAnyFlags(RF_Transient)
			|| Generated.System->GetEmitterHandles().Num() != 1 || Generated.System->GetExposedParameters().Num() != 0)
		{
			Error = TEXT("Could not compile a self-contained emitter. ") + Diagnostics.FormatAll();
			return false;
		}

		TStrongObjectPtr<UNiagaraSystem> Held(Generated.System);
		UNiagaraEmitter* Instance = Held->GetEmitterHandles()[0].GetInstance().Emitter.Get();
		FVersionedNiagaraEmitterData* Data = Instance ? Instance->GetLatestEmitterData() : nullptr;
		auto* SourceGraph = Data ? Cast<UNiagaraScriptSource>(Data->GraphSource) : nullptr;
		if (!SourceGraph || !SourceGraph->NodeGraph || !SourceGraph->NodeGraph->IsIn(Instance)
			|| !Instance->IsIn(Held.Get()) || Instance->GetAllAvailableVersions().Num() != 1)
		{
			Error = TEXT("Expected one freshly generated emitter owning its graph.");
			return false;
		}
		if (!SupportsStandalone(*Data, Error)
			|| !ResolveCalls(Declaration, *Instance, *SourceGraph->NodeGraph, Build, Error)) { return false; }
		const FVersionedNiagaraEmitter Parent = Data->GetParent();
		if (Parent.Emitter ? (Parent.Emitter->GetPathName() != Emitter.NativeParentPath
			|| Parent.Version.ToString() != Emitter.NativeParentVersion) : !Emitter.NativeParentPath.IsEmpty())
		{
			Error = TEXT("Native parent or parent version changed during generation.");
			return false;
		}
		Build.Candidate.Reset(Instance);
		Build.SourceDigest = Source.SourceHash;
		return true;
	}

	bool PrepareEmitter(UObject* Object, const FBuild& Build, FString& Error)
	{
		// Keep the transient preview handle valid until collection. Change the version only
		// on the new asset, never on the parent or on its snapshot at last merge.
		UNiagaraEmitter* Instance = Cast<UNiagaraEmitter>(Object);
		FVersionedNiagaraEmitterData* Data = Instance ? Instance->GetLatestEmitterData() : nullptr;
		if (!Data) { Error = TEXT("Missing duplicated emitter version."); return false; }
		Instance->bIsInheritable = true;
		Data->Version.VersionGuid = Build.Version;
		Instance->ExposeVersion(Build.Version);
		for (UNiagaraRendererProperties* Renderer : Data->GetRenderers())
		{
			if (!Renderer || !Renderer->IsIn(Instance))
			{
				Error = TEXT("Renderer is missing or has a different owner.");
				return false;
			}
			Renderer->OuterEmitterVersion = Build.Version;
		}
		TArray<UNiagaraScript*> Scripts;
		Data->GetScripts(Scripts, false);
		for (const UNiagaraScript* Script : Scripts)
		{
			if (!Script || !Script->IsIn(Instance))
			{
				Error = TEXT("Duplicated emitter retains a foreign or missing stack script.");
				return false;
			}
		}
		const FVersionedNiagaraEmitter Parent = Data->GetParent();
		const FVersionedNiagaraEmitter Expected = CastChecked<UNiagaraEmitter>(Build.Candidate.Get())->GetLatestEmitterData()->GetParent();
		if (Parent.Emitter != Expected.Emitter || (Parent.Emitter && Parent.Version != Expected.Version))
		{
			Error = TEXT("Unexpected parent after moving the emitter into the new package.");
			return false;
		}
		return true;
	}

	bool DescribeEmitter(UObject* Object, const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		UNiagaraEmitter* Emitter = Cast<UNiagaraEmitter>(Object);
		const FVersionedNiagaraEmitterData* Data = Emitter ? Emitter->GetLatestEmitterData() : nullptr;
		const auto* Source = Data ? Cast<UNiagaraScriptSource>(Data->GraphSource) : nullptr;
		if (!Source || !Source->NodeGraph || !Source->NodeGraph->IsIn(Emitter))
		{
			Error = TEXT("Expected a standalone emitter owning a Niagara graph.");
			return false;
		}
		Result->SetStringField(TEXT("usage"), TEXT("Emitter"));
		Result->SetStringField(TEXT("version"), Data->Version.VersionGuid.ToString());
		Result->SetNumberField(TEXT("versionCount"), Emitter->GetAllAvailableVersions().Num());
		Result->SetBoolField(TEXT("inheritable"), Emitter->bIsInheritable);
		Result->SetBoolField(TEXT("localSpace"), Data->bLocalSpace);
		Result->SetNumberField(TEXT("randomSeed"), Data->RandomSeed);
		Result->SetNumberField(TEXT("renderers"), Data->GetRenderers().Num());
		Result->SetNumberField(TEXT("nodeCount"), Source->NodeGraph->Nodes.Num());
		const auto Graph = MakeShared<FJsonObject>();
		if (!SerializeGraph(*Source->NodeGraph, Graph, Error)) { return false; }
		Result->SetObjectField(TEXT("stackGraph"), Graph);
		const FVersionedNiagaraEmitter Parent = Data->GetParent();
		if (Parent.Emitter)
		{
			Result->SetStringField(TEXT("parent"), Parent.Emitter->GetPathName());
			Result->SetStringField(TEXT("parentVersion"), Parent.Version.ToString());
		}
		return true;
	}
}
