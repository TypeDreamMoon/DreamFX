#include "Native/DreamFXGraphsInternal.h"

#include "Decompiler/DreamFXDecompiler.h"
#include "DreamFXParser.h"
#include "Generation/DreamFXGenerator.h"
#include "Generation/DreamFXPreviewHistory.h"
#include "Materials/MaterialInterface.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSystem.h"
#include "Schema/DreamFXModuleLibrary.h"
#include "UObject/UObjectHash.h"

namespace UE::DreamFX::Editor::ScratchGraphs
{
	struct FConsumerCheck
	{
		FModuleLibrary Library;
		FDependencies* Dependencies = nullptr;
		TArray<FString> Calls;
		FString Error;

		bool Reject(const FString& Message)
		{
			if (Error.IsEmpty()) { Error = Message; }
			return false;
		}

		bool Resolve(const FString& Name, const FString& Owner, bool bDynamic)
		{
			if (Name.StartsWith(TEXT("private:"), ESearchCase::CaseSensitive))
			{
				if (!Name.StartsWith(TEXT("private:system/"), ESearchCase::CaseSensitive)
					&& !Name.StartsWith(TEXT("private:") + Owner + TEXT("/"), ESearchCase::CaseSensitive))
				{
					return Reject(Owner + TEXT(" cannot consume ") + Name);
				}
				if (!ResolveGraphScript(Name, bDynamic, Error)) { return false; }
				Calls.Add(Owner + TEXT(" -> ") + Name);
				return true;
			}
			// Consumer source can address stock modules only. No user package path, file
			// include, renderer path, or unqualified third-party winner is admitted.
			static const TSet<FString> Stock = {
				TEXT("SystemState"), TEXT("EmitterState"), TEXT("SpawnRate"), TEXT("ParticleState"),
				TEXT("SolveForcesAndVelocity"), TEXT("SystemLocation"), TEXT("AddVelocity"),
				TEXT("InitializeParticle"), TEXT("Spawn/Initialization/V2/InitializeParticle")
			};
			if (bDynamic || !Stock.Contains(Name)) { return Reject(TEXT("Unsupported consumer script ") + Name); }
			const UNiagaraScript* Module = Library.FindModule(Name, Error);
			if (!Module || !Module->GetOutermost()->GetName().StartsWith(TEXT("/Niagara/")))
			{
				return Reject(TEXT("Expected an installed Niagara module: ") + Name);
			}
			return !Dependencies || Dependencies->Capture(*Module, Error);
		}

		bool Value(const FValuePtr& Input, const FString& Owner, int32 Depth = 0)
		{
			if (!Input || Depth > 16 || !Input->VersionPin.IsEmpty()) { return Reject(TEXT("Invalid consumer value or version.")); }
			switch (Input->Kind)
			{
			case EValueKind::Number:
			case EValueKind::Bool:
			case EValueKind::Name:
				return !Input->Text.Contains(TEXT("/")) && !Input->Text.Contains(TEXT(":"));
			case EValueKind::Negate: return Value(Input->Left, Owner, Depth + 1);
			case EValueKind::Vector: break;
			case EValueKind::Call:
				if (!Resolve(Input->Text, Owner, true)) { return false; }
				break;
			default: return Reject(TEXT("Expected literals, names or private dynamic inputs in consumer source."));
			}
			for (const auto& Item : Input->Elements) { if (!Value(Item, Owner, Depth + 1)) { return false; } }
			for (const auto& Arg : Input->Arguments) { if (!Value(Arg.Value, Owner, Depth + 1)) { return false; } }
			return true;
		}

		bool Stacks(const TArray<FStack>& Items, const FString& Owner)
		{
			for (const auto& Stack : Items)
			{
				if (Stack.Kind == EStackKind::SimulationStage || Stack.Kind == EStackKind::EventHandler)
				{
					return Reject(Owner + TEXT(" contains an event or simulation stage."));
				}
				for (const auto& Statement : Stack.Statements)
				{
					if (!Statement.VersionPin.IsEmpty()) { return Reject(TEXT("Version-pinned consumer calls are unsupported.")); }
					if (Statement.Kind == EStatementKind::ModuleCall)
					{
						if (!Resolve(Statement.Name, Owner, false)) { return false; }
						for (const auto& Arg : Statement.Arguments)
						{
							if (!Value(Arg.Value, Owner)) { return Reject(TEXT("Unsupported input on ") + Statement.Name); }
						}
					}
					else if (!Statement.Name.StartsWith(TEXT("Particles.")) || !Statement.InnerTypeName.IsEmpty()
						|| !Value(Statement.Value, Owner)) { return Reject(TEXT("Unsupported assignment on ") + Statement.Name); }
				}
			}
			return true;
		}

		static bool Number(const FValuePtr& Input)
		{
			return Input && (Input->Kind == EValueKind::Number
				|| (Input->Kind == EValueKind::Negate && Input->Left && Input->Left->Kind == EValueKind::Number));
		}

		static bool SettingValue(const FPropertyEntry& Setting, bool bSystem)
		{
			const auto& Input = Setting.Value;
			if (!Input) { return false; }
			// The decompiler always emits the legacy system settings, even at class
			// defaults. Validate these native literals without opening asset-valued settings.
			if (Setting.Name == TEXT("FixedBounds"))
			{
				if (Input->Kind != EValueKind::Call || !Input->Text.Equals(TEXT("box"), ESearchCase::IgnoreCase)
					|| Input->Elements.Num() != 6 || Input->Arguments.Num() || !Input->VersionPin.IsEmpty()) { return false; }
				for (const auto& Element : Input->Elements) { if (!Number(Element)) { return false; } }
				return true;
			}
			if (Setting.Name == TEXT("RandomSeed") || Setting.Name == TEXT("QualityLevelMask")) { return Number(Input); }
			if (Setting.Name == TEXT("Determinism")) { return Input->Kind == EValueKind::Bool; }
			if (bSystem)
			{
				static const TSet<FString> Flags = { TEXT("FixedTickDelta"), TEXT("InitialOwnerVelocityFromActor"),
					TEXT("SupportLargeWorldCoordinates"), TEXT("UseFixedBounds") };
				if (Setting.Name == TEXT("WarmupTime") || Setting.Name == TEXT("FixedTickDeltaTime")) { return Number(Input); }
				return Flags.Contains(Setting.Name) && Input->Kind == EValueKind::Bool;
			}
			if (Setting.Name == TEXT("SimTarget")) { return Input->Kind == EValueKind::Name && Input->Text == TEXT("CPU"); }
			if (Setting.Name == TEXT("PreAllocationCount")) { return Number(Input); }
			if (Setting.Name == TEXT("LocalSpace") || Setting.Name == TEXT("Enabled") || Setting.Name == TEXT("RequiresPersistentIDs"))
			{
				return Input->Kind == EValueKind::Bool;
			}
			static const TSet<FString> Enums = { TEXT("AllocationMode"), TEXT("InterpolatedSpawning"),
				TEXT("CalculateBoundsMode"), TEXT("Importance") };
			return Enums.Contains(Setting.Name) && Input->Kind == EValueKind::Name && !Input->Text.Contains(TEXT("/"))
				&& !Input->Text.Contains(TEXT(":"));
		}

		bool Parse(const FString& Source, FDocument& Document)
		{
			FDiagnosticSink Diagnostics;
			if (!FParser::ParseText(Source, TEXT("GraphConsumer.dfs"), Document, Diagnostics))
			{
				return Reject(Diagnostics.FormatAll());
			}
			if (Document.Kind != EDocumentKind::System || Document.Root != TEXT("Game") || Document.Name != TEXT("GraphConsumer")
				|| !Document.ParentPath.IsEmpty() || Document.DynamicMeshes.Num() || Document.Parameters.Num()
				|| Document.Emitters.IsEmpty())
			{
				return Reject(TEXT("Expected a self-contained GraphConsumer system under Game without a parent, user parameters or DynamicMesh."));
			}
			for (const auto& Setting : Document.Settings)
			{
				if (!SettingValue(Setting, true)) { return Reject(TEXT("Unsupported system setting: ") + Setting.Name); }
			}
			if (!Stacks(Document.Stacks, TEXT("system"))) { return false; }
			for (const FEmitter& Emitter : Document.Emitters)
			{
				if (!Emitter.FromPath.IsEmpty() || !Emitter.NativeParentPath.IsEmpty() || Emitter.Defaults.Num())
				{
					return Reject(TEXT("No inherited emitter, from or attribute defaults: ") + Emitter.Name);
				}
				const FString Owner = TEXT("emitter:") + Emitter.Name;
				if (!Stacks(Emitter.Stacks, Owner)) { return false; }
				for (const auto& Setting : Emitter.Settings)
				{
					if (!SettingValue(Setting, false)) { return Reject(Owner + TEXT(" unsupported setting ") + Setting.Name); }
				}
				for (const auto& Renderer : Emitter.Renderers)
				{
					if (Renderer.TypeName != TEXT("SpriteRenderer") || Renderer.Properties.Num() > 1 || Renderer.Bindings.Num()
						|| Renderer.MaterialParameters.Num())
					{
						return Reject(FString::Printf(TEXT("%s requires a default SpriteRenderer, got '%s' (%d properties, %d bindings, %d material parameters)."),
							*Owner, *Renderer.TypeName, Renderer.Properties.Num(), Renderer.Bindings.Num(), Renderer.MaterialParameters.Num()));
					}
					// An empty sprite declaration receives Niagara's stock material in ApplyPlan.
					// Export may therefore include this explicit property. Never resolve user input
					// to decide whether it matches the one supported default.
					const FString Stock = TEXT("/Niagara/DefaultAssets/DefaultSpriteMaterial");
					const FString Material = Stock + TEXT(".DefaultSpriteMaterial");
					for (const FPropertyEntry& Field : Renderer.Properties)
					{
						if (Field.Name != TEXT("Material") || !Field.Value || Field.Value->Kind != EValueKind::String
							|| (Field.Value->Text != Stock && Field.Value->Text != Material
								&& Field.Value->Text != (TEXT("/Script/Engine.Material'") + Material + TEXT("'"))))
						{
							return Reject(FString::Printf(TEXT("%s unsupported SpriteRenderer field: %s (kind %d, value '%s')."),
								*Owner, *Field.Name, Field.Value ? int32(Field.Value->Kind) : -1,
								Field.Value ? *Field.Value->Text.Left(180) : TEXT("missing")));
						}
					}
					if (Dependencies)
					{
						auto* Asset = LoadObject<UMaterialInterface>(nullptr, *Material, nullptr, LOAD_NoRedirects | LOAD_NoWarn);
						if (!Asset || Asset->GetPathName() != Material) { return Reject(TEXT("Missing stock sprite material.")); }
						if (!Dependencies->Capture(*Asset, Error)) { return false; }
					}
				}
			}
			Calls.Sort();
			return Calls.Num() > 0 || Reject(TEXT("Consumer has no declared private calls."));
		}
	};

	static UObject* OwnerObject(UNiagaraSystem& System, const FString& Owner)
	{
		if (Owner == TEXT("system")) { return &System; }
		for (const auto& Handle : System.GetEmitterHandles())
		{
			if (TEXT("emitter:") + Handle.GetName().ToString() == Owner)
			{
				const auto* Data = Handle.GetInstance().GetEmitterData();
				return Data ? Data->ScratchPads.Get() : nullptr;
			}
		}
		return nullptr;
	}

	static bool Reparent(UNiagaraSystem& System, const FScriptTable& Scripts, FString& Error)
	{
		for (const auto& Pair : Scripts)
		{
			FString Owner, Name;
			if (!Pair.Key.RightChop(8).Split(TEXT("/"), &Owner, &Name)) { Error = TEXT("Invalid identity: ") + Pair.Key; return false; }
			UObject* Outer = OwnerObject(System, Owner);
			auto* OldSystem = Cast<UNiagaraSystem>(Pair.Value->GetOuter());
			auto* OldContainer = Cast<UNiagaraScratchPadContainer>(Pair.Value->GetOuter());
			if (!Outer || Outer == Pair.Value->GetOuter() || (!OldSystem && !OldContainer)
				|| FindObject<UObject>(Outer, *Name) || Pair.Value->GetOutermost() != GetTransientPackage()
				|| !Pair.Value->Rename(*Name, Outer, REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty))
			{
				Error = TEXT("Missing owner or private script collision: ") + Pair.Key;
				return false;
			}
			// Rename changes the UObject outer, but neither of the old owner's
			// reflected arrays. Keep a single owner even before the shell is collected.
			const int32 Removed = OldContainer ? OldContainer->Scripts.Remove(Pair.Value)
				: OldSystem->ScratchPadScripts.Remove(Pair.Value);
			if (Removed != 1)
			{
				Error = TEXT("Expected one original private script declaration for ") + Pair.Key;
				return false;
			}
			if (auto* Container = Cast<UNiagaraScratchPadContainer>(Outer)) { Container->Scripts.Add(Pair.Value); }
			else { System.ScratchPadScripts.Add(Pair.Value); }
		}
		return true;
	}

	static FScriptTable Table(UNiagaraSystem& System)
	{
		FScriptTable Result;
		for (UNiagaraScript* Script : System.ScratchPadScripts)
		{
			if (Script) { Result.Add(TEXT("private:system/") + Script->GetName(), Script); }
		}
		for (const auto& Handle : System.GetEmitterHandles())
		{
			const auto* Data = Handle.GetInstance().GetEmitterData();
			if (!Data || !Data->ScratchPads) { continue; }
			for (UNiagaraScript* Script : Data->ScratchPads->Scripts)
			{
				if (Script) { Result.Add(TEXT("private:emitter:") + Handle.GetName().ToString() + TEXT("/") + Script->GetName(), Script); }
			}
		}
		return Result;
	}

	bool CheckReferences(UNiagaraSystem& System, FString& Error)
	{
		// Walk only persistent links reachable from this system. Never follow unrelated
		// objects in the transient package, which is also home to the schema probes.
		TArray<UObject*> Work = { &System };
		TSet<UObject*> Visited;
		while (Work.Num())
		{
			UObject* Object = Work.Pop();
			if (Visited.Contains(Object)) { continue; }
			Visited.Add(Object);
			TArray<UObject*> References;
			FReferenceFinder Finder(References, nullptr, false, true, false, true);
			Finder.FindReferences(Object);
			for (UObject* Other : References)
			{
				if (!Other || Other == &System || Other->HasAnyFlags(RF_ClassDefaultObject) || Other->IsA<UPackage>()) { continue; }
				if (Other->IsIn(&System)) { Work.Add(Other); continue; }
				if (Other->GetOutermost() == GetTransientPackage()
					|| (Other->IsA<UNiagaraScript>() && !Other->IsAsset()))
				{
					Error = Object->GetName() + TEXT(" retains an external private or transient reference to ") + Other->GetPathName();
					return false;
				}
			}
		}
		return true;
	}

	static bool NativeCalls(UNiagaraSystem& System, const TArray<FString>& Expected, FString& Error)
	{
		TSet<const UNiagaraGraph*> Seen;
		TArray<FString> Actual;
		auto InspectStack = [&](const FString& Owner, UNiagaraScript* Script)
		{
			const auto* Source = Script ? Cast<UNiagaraScriptSource>(Script->GetLatestSource()) : nullptr;
			const UNiagaraGraph* Graph = Source ? Source->NodeGraph.Get() : nullptr;
			if (!Graph || Seen.Contains(Graph)) { return; }
			Seen.Add(Graph);
			for (const UEdGraphNode* Node : Graph->Nodes)
			{
				const auto* Call = Cast<UNiagaraNodeFunctionCall>(Node);
				if (!Call || !Call->FunctionScript || Call->GetClass() != UNiagaraNodeFunctionCall::StaticClass()) { continue; }
				const FString Ref = GraphScriptName(Call->FunctionScript);
				if (!Ref.IsEmpty()) { Actual.Add(Owner + TEXT(" -> ") + Ref.Mid(1, Ref.Len() - 2)); }
				else if (!Call->FunctionScript->GetOutermost()->GetName().StartsWith(TEXT("/Niagara/")))
				{
					Actual.Add(Owner + TEXT(" -> undeclared ") + Call->FunctionScript->GetName());
				}
			}
		};
		InspectStack(TEXT("system"), System.GetSystemSpawnScript());
		InspectStack(TEXT("system"), System.GetSystemUpdateScript());
		for (const auto& Handle : System.GetEmitterHandles())
		{
			const auto* Data = Handle.GetInstance().GetEmitterData();
			if (!Data || Data->SimTarget != ENiagaraSimTarget::CPUSim)
			{
				Error = Handle.GetName().ToString() + TEXT(" is not a standard CPU emitter.");
				return false;
			}
			const FString Owner = TEXT("emitter:") + Handle.GetName().ToString();
			InspectStack(Owner, Data->EmitterSpawnScriptProps.Script);
			InspectStack(Owner, Data->EmitterUpdateScriptProps.Script);
			InspectStack(Owner, Data->SpawnScriptProps.Script);
			InspectStack(Owner, Data->UpdateScriptProps.Script);
		}
		Actual.Sort();
		if (Actual == Expected) { return true; }
		Error = TEXT("Private consumer references differ. Expected ") + FString::Join(Expected, TEXT(", "))
			+ TEXT(". Found ") + FString::Join(Actual, TEXT(", "));
		return false;
	}

	bool BuildConsumer(const FString& Source, const FScriptTable& Scripts,
		TStrongObjectPtr<UNiagaraSystem>& Output, FDependencies* Dependencies, FString& Error)
	{
		FScriptScope Scope(Scripts);
		if (!Scope.bActive) { Error = TEXT("A graph transfer is already active."); return false; }
		FConsumerCheck Check;
		Check.Dependencies = Dependencies;
		FDocument Document;
		if (!Check.Parse(Source, Document)) { Error = Check.Error; return false; }
		Document.Name = TEXT("DreamFXGraphPreview/NS_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		FGenerateOptions Options;
		Options.bTemplatePreview = true;
		Options.bForce = true;
		Options.bSave = false;
		FDiagnosticSink Diagnostics;
		const auto Built = FGenerator::Generate(Document, Options, Diagnostics);
		if (!Built.bSucceeded || !Built.System || Built.System->GetOutermost() != GetTransientPackage())
		{
			Error = TEXT("Could not build the graph consumer in isolation: ") + Diagnostics.FormatAll();
			return false;
		}
		Output.Reset(Built.System);
		if (!Reparent(*Output.Get(), Scripts, Error) || !NativeCalls(*Output.Get(), Check.Calls, Error)
			|| !CheckReferences(*Output.Get(), Error)) { return false; }
		return true;
	}

	bool ExportConsumer(UNiagaraSystem& System, const FObject& Result, FString& Error)
	{
		if (UsesGraphScripts()) { Error = TEXT("A graph transfer is already active."); return false; }
		const bool bDirty = System.GetOutermost()->IsDirty();
		// Resolving switch defaults can add and remove modules on a probe.
		// They must not enter the user's undo queue during read-only export.
		FPreviewHistory ProbeHistory;
		if (!ProbeHistory.Begin()) { Error = TEXT("Finish the active editor operation before inspecting graph consumers."); return false; }
		// FDecompiler needs a stack view model. Even when a live editor already owns
		// one on the source asset, a fresh copy can own its own model independently.
		const FName Name = MakeUniqueObjectName(GetTransientPackage(), UNiagaraSystem::StaticClass(), TEXT("GraphConsumer"));
		TStrongObjectPtr<UNiagaraSystem> Copy(DuplicateObject<UNiagaraSystem>(&System, GetTransientPackage(), Name));
		if (!Copy) { Error = TEXT("Cannot isolate consumer for read-only export."); return false; }
		Copy->ClearFlags(RF_Standalone | RF_Public);
		Copy->SetFlags(RF_Transient);
		const FScriptTable Scripts = Table(*Copy.Get());
		FScriptScope Scope(Scripts);
		if (!Scope.bActive) { Error = TEXT("Could not isolate script lookup."); return false; }
		FDiagnosticSink Diagnostics;
		const auto Export = FDecompiler::Decompile(Copy.Get(), TEXT("Game"), Diagnostics);
		if (!ProbeHistory.Finish()) { Error = TEXT("Graph inspection lost its isolated editor transaction."); return false; }
		if (bDirty != System.GetOutermost()->IsDirty())
		{
			Error = TEXT("Source dirty state changed during consumer inspection.");
			return false;
		}
		if (!Export.bSucceeded || Export.UnsupportedFeatures.Num())
		{
			Error = TEXT("Incomplete consumer export: ") + FString::Join(Export.UnsupportedFeatures, TEXT(", ")) + Diagnostics.FormatAll();
			return false;
		}
		const int32 Header = Export.Source.Find(TEXT("System(Name="));
		const int32 Opening = Export.Source.Find(TEXT("{"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Header);
		if (Header == INDEX_NONE || Opening == INDEX_NONE) { Error = TEXT("Missing consumer system body."); return false; }
		const FString Source = FString(TEXT("System(Name=\"GraphConsumer\", Root=\"Game\")\n")) + Export.Source.Mid(Opening);
		FConsumerCheck Check;
		FDocument Parsed;
		if (!Check.Parse(Source, Parsed)) { Error = Check.Error; return false; }
		if (!NativeCalls(*Copy.Get(), Check.Calls, Error)) { return false; }
		FArray Calls;
		for (const FString& Call : Check.Calls) { Calls.Add(Json(Call)); }
		Result->SetArrayField(TEXT("privateCalls"), Calls);
		Result->SetStringField(TEXT("source"), Source);
		return true;
	}
}
