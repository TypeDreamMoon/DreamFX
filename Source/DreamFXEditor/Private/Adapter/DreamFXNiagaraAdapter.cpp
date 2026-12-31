#include "DreamFXNiagaraAdapter.h"

#include "Adapter/DreamFXStackLookup.h"
#include "DreamFXModule.h"
#include "Workspace/DreamFXPullOnSave.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#include "EdGraphSchema_Niagara.h"
#include "ViewModels/NiagaraSystemViewModel.h"
#include "ViewModels/Stack/NiagaraParameterHandle.h"
#include "ViewModels/Stack/NiagaraStackFunctionInput.h"
#include "ViewModels/Stack/NiagaraStackGraphUtilities.h"
#include "ViewModels/Stack/NiagaraStackModuleItem.h"
#include "ViewModels/Stack/NiagaraStackScriptItemGroup.h"
#include "DataHierarchyViewModelBase.h"
#include "NiagaraCommon.h"
#include "NiagaraEditorUtilities.h"
#include "NiagaraSystemEditorData.h"
#include "ViewModels/HierarchyEditor/NiagaraUserParametersHierarchyViewModel.h"
#include "NiagaraDataInterface.h"
#include "NiagaraDataInterfaceCurveBase.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraEmitterFactoryNew.h"
#include "NiagaraExternalSystemEditorUtilities.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeInput.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraRendererProperties.h"
#include "NiagaraMeshRendererProperties.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraScriptVariable.h"
#include "NiagaraSimulationStageBase.h"
#include "NiagaraSystem.h"
#include "NiagaraTypes.h"
#include "NiagaraVariant.h"
#include "UpgradeNiagaraScriptResults.h"

#include "Dom/JsonObject.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMemory.h"
#include "JsonObjectConverter.h"
#include "Misc/EngineVersionComparison.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "ScopedTransaction.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Package.h"
#include "UObject/GCObjectScopeGuard.h"
#include "UObject/SavePackage.h"
#include "UObject/UObjectArray.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"

#if DREAMFX_HAS_NIAGARA_EXTERNAL_EDIT
#include "Misc/DefinePrivateMemberPtr.h"

// The view model an external edit context works through. FNiagaraExternalEditContext::GetSystemViewModel
// is not exported, and refreshing one module after a static switch write needs exactly this model --
// not "a" view model of the system: FNiagaraEditorModule::GetExistingViewModelForSystem answers with the
// first one registered, which is the Niagara editor's own whenever the author has the system open.
// The engine's own helper for this, so a renamed or retyped member fails the build rather than a run.
UE_DEFINE_PRIVATE_MEMBER_PTR(TSharedPtr<FNiagaraSystemViewModel>, GDreamFXEditContextViewModel,
	FNiagaraExternalEditContext, SystemViewModel);
#endif

namespace UE::DreamFX::Editor
{
	namespace
	{
		/** Drains an edit context's error list into the adapter's plain-string error channel. */
		bool Drain(FNiagaraExternalEditContext& Context, TArray<FString>& OutErrors)
		{
			const bool bHadErrors = Context.HasErrors();
			for (const FText& Error : Context.Errors)
			{
				OutErrors.Add(Error.ToString());
			}
			return !bHadErrors;
		}

		/**
		 * The contexts open scopes are sharing, by system.
		 *
		 * Empty except inside FNiagaraAdapter::FReadScope or FWriteScope, so nothing changes for any
		 * caller that has not asked for the sharing.
		 */
		TMap<UNiagaraSystem*, TSharedPtr<FNiagaraExternalEditContext>> GSharedContexts;

		/**
		 * Systems with an open FWriteScope.
		 *
		 * Separate from the map above because a write scope outlives the contexts it hands out: a
		 * structural operation drops the shared context and the next call builds the epoch's new one,
		 * so "sharing is enabled" and "a context exists right now" are two different facts.
		 */
		TSet<UNiagaraSystem*> GWriteScopedSystems;

		/** Systems with an open FReadScope, for the both-at-once guard. */
		TSet<UNiagaraSystem*> GReadScopedSystems;

		/** False restores the pre-P1 behaviour: one context per call. See SetWriteScopeEnabled. */
		bool GWriteScopeEnabled = true;

		/** True restores the pre-P3 behaviour: every structural mutator drops the context. */
		bool GRebuildContextOnStructural = false;

		/** True restores the pre-switch-refresh behaviour: every static-switch write drops the context. */
		bool GRebuildContextOnSwitch = false;

		/** False restores the per-add engine stack refresh instead of one batch refresh per stack. */
		bool GBatchAddRefresh = true;

		/** False restores the per-module stack clear on the stock engine instead of one graph cut. */
		bool GClearStackByGraph = true;

		/**
		 * Wall time and call count per operation, for `-LogCmds="LogDreamFX Verbose"`.
		 *
		 * The counters below say how many times something happened; these say what it cost. Added
		 * after the first two attempts to explain a slow build from log timestamps both reached the
		 * wrong conclusion -- the only readings that have survived contact are the ones taken with a
		 * clock around the thing being blamed.
		 */
		TMap<FString, double> GOpSeconds;
		TMap<FString, int32> GOpCounts;

		/** The operation most recently started, for saying what a stray compile followed. */
		FString GLastOpLabel = TEXT("(none)");

		/** The innermost operation still running, for saying which one dropped or built a context. */
		FString GCurrentOpLabel = TEXT("(none)");

		/** Charges the enclosing scope to one operation label. */
		struct FOpTimer
		{
			explicit FOpTimer(const TCHAR* InLabel)
				: Label(InLabel), Start(FPlatformTime::Seconds()), PreviousOpLabel(GCurrentOpLabel)
#if CPUPROFILERTRACE_ENABLED
				, TraceScope(InLabel, true)
#endif
			{
				GLastOpLabel = InLabel;
				GCurrentOpLabel = InLabel;
			}

			~FOpTimer()
			{
				GCurrentOpLabel = PreviousOpLabel;
				GOpSeconds.FindOrAdd(Label) += FPlatformTime::Seconds() - Start;
				++GOpCounts.FindOrAdd(Label);
			}

			FOpTimer(const FOpTimer&) = delete;
			FOpTimer& operator=(const FOpTimer&) = delete;

			FString Label;
			double Start;
			FString PreviousOpLabel;
#if CPUPROFILERTRACE_ENABLED
			// Same label in an Insights capture, so the engine scopes beneath an operation are attributed to it.
			FCpuProfilerTrace::FDynamicEventScope TraceScope;
#endif
		};

		/** One-shot counters for the build's summary line (plan-v6 P0). */
		struct FAdapterStats
		{
			int32 ContextsBuilt = 0;
			int32 StructuralCalls = 0;
			int32 ValueCalls = 0;
			int32 EpochBoundaries = 0;

			/** Of the structural calls, the ones that were a static switch write. */
			int32 StaticSwitchCalls = 0;

			/** Of the structural calls, the ones that kept the context because the engine refreshed. */
			int32 RefreshedInPlaceCalls = 0;

			/** Of the static switch writes, the ones that refreshed their module instead of the context. */
			int32 StaticSwitchRefreshedInPlace = 0;

			/** Compiles an engine path launched inside a suppression scope anyway, and that were aborted. */
			int32 StrayCompilesAborted = 0;
		};
		FAdapterStats GStats;

		/** Systems inside an FCompileSuppressionScope, on an engine without the fast-edit API. */
		TSet<UNiagaraSystem*> GCompileDebtSystems;

		/**
		 * Keeps a pending compile request on the system, so the engine's guarded launch sites stay shut.
		 *
		 * The stock engine has no way to refuse RequestCompile, but most of its launches during an edit
		 * are guarded: FNiagaraSystemViewModel::RefreshAll -- run by every view model construction and
		 * by every PostEditChangeProperty the external edit API makes -- compiles only when
		 * HasOutstandingCompilationRequests() is false, and that is true while a request is pending.
		 * SetCompileForEdit is the one exported way to set that status without launching anything: a
		 * change of the flag marks the system RequestPending and does nothing else. Setting it to the
		 * other value and straight back leaves the flag as it was -- the Niagara editor's own view
		 * model checks that it matches -- and the request pending. The final compile pays it once,
		 * which is what MoonEngine's DeferRequestCompile does.
		 *
		 * It is not a lock. An unguarded caller (an emitter rename, enabling an emitter) still calls
		 * RequestCompile, which clears the status and launches a compile of the half-built system. So
		 * this runs again at every point the adapter can observe -- before a view model is built and
		 * after every structural call -- aborts what got through, and pends the request again.
		 *
		 * Why it matters beyond time: each launch prepares the scripts' rapid-iteration parameters from
		 * the graph as it stands at that moment, and a hidden input's constant keeps the value the first
		 * launch after it appeared gave it. With a launch after every edit, that value depends on the
		 * order of the edits, so rebuilding part of a system and rebuilding all of it land on different
		 * constants. With one launch at the end there is no order to depend on.
		 *
		 * @param bAbortStray  count and abort a compile found in flight. False when a scope opens: a
		 *                     compile already running then was not launched by this build.
		 */
		void HoldCompileDebt(UNiagaraSystem* System, bool bAbortStray = true)
		{
#if !DREAMFX_HAS_NIAGARA_FAST_EDIT
			if (System == nullptr || !GCompileDebtSystems.Contains(System))
			{
				return;
			}
			if (bAbortStray && System->HasActiveCompilations())
			{
				// RequestCompile itself aborts whatever is queued before it launches, so an abort here is
				// the engine's own way of discarding a compile that a later one supersedes.
				++GStats.StrayCompilesAborted;
				UE_LOG(LogDreamFX, Verbose, TEXT("stray compile aborted on '%s' (last operation: %s)"),
					*System->GetName(), *GLastOpLabel);
				System->KillAllActiveCompilations();
			}
			if (!System->NeedsRequestCompile() && !System->HasActiveCompilations())
			{
				const bool bCompileForEdit = System->GetCompileForEdit();
				System->SetCompileForEdit(!bCompileForEdit);
				System->SetCompileForEdit(bCompileForEdit);
			}
#else
			(void)System;
			(void)bAbortStray;
#endif
		}

		/** The shared context if this system has one open, otherwise a private one for this call. */
		class FEditContext
		{
		public:
			explicit FEditContext(UNiagaraSystem* System)
			{
				// Building a view model runs RefreshAll, the busiest compile launch site there is.
				HoldCompileDebt(System);

				if (TSharedPtr<FNiagaraExternalEditContext>* Shared = GSharedContexts.Find(System))
				{
					if (Shared->IsValid())
					{
						Context = Shared->Get();

						// Errors accumulate on a context and Drain does not clear them. A shared one
						// has to start each call clean, or the first failure makes every later call
						// report it too -- and return false.
						Context->Errors.Reset();
						return;
					}
				}

				++GStats.ContextsBuilt;
				UE_LOG(LogDreamFX, Verbose, TEXT("context built in: %s [%s, %s]"), *GCurrentOpLabel,
					*GetNameSafe(System), GWriteScopedSystems.Contains(System) ? TEXT("shared") : TEXT("own"));

				// Charged separately from whatever operation happens to trigger it: building a context
				// is the same cost wherever it lands, and attributing it to the caller that unluckily
				// crossed an epoch boundary would smear it across every label.
				FOpTimer Timer(TEXT("~context build (view model)"));

				// Inside a write scope the epoch's context is built on first use rather than at the
				// boundary, so a structural operation that is never followed by a write costs nothing.
				if (GWriteScopedSystems.Contains(System))
				{
					TSharedPtr<FNiagaraExternalEditContext> Fresh = MakeShared<FNiagaraExternalEditContext>(System);
					Context = Fresh.Get();
					GSharedContexts.Add(System, MoveTemp(Fresh));
					return;
				}

				Owned = MakeUnique<FNiagaraExternalEditContext>(System);
				Context = Owned.Get();
			}

			FNiagaraExternalEditContext& Get() { return *Context; }

		private:
			TUniquePtr<FNiagaraExternalEditContext> Owned;
			FNiagaraExternalEditContext* Context = nullptr;
		};

		/**
		 * Drops the shared context, so the next FEditContext on this system builds a fresh view model.
		 *
		 * Only a write scope has epochs. Guarding on it keeps a structural call made while a read scope
		 * happens to be open -- the decompiler builds a host system for a standalone emitter this way --
		 * from quietly dropping that scope's context and costing it the sharing.
		 */
		void DropSharedContext(UNiagaraSystem* System)
		{
			if (System != nullptr && GWriteScopedSystems.Contains(System)
				&& GSharedContexts.Remove(System) > 0)
			{
				++GStats.EpochBoundaries;
				UE_LOG(LogDreamFX, Verbose, TEXT("context dropped in: %s"), *GCurrentOpLabel);
			}
		}

		/** Whether the engine refreshed what this operation invalidated, before it returned. */
		enum class EStructuralKind
		{
			/**
			 * It did not, or not observably. The context is dropped.
			 *
			 * The default, and where an operation belongs until someone has read the engine's
			 * implementation and found the refresh. Guessing here is not free: assuming a whole build's
			 * worth of operations refreshed in place produced a system whose data channel reads
			 * compiled to a single namespace entry.
			 */
			Unrefreshed,

			/**
			 * It did, synchronously, on the group it changed -- so the context still describes the
			 * system accurately and dropping it only pays to rebuild the other emitters.
			 *
			 * Only for operations where that call is visible in the engine source. Today:
			 * AddModule and AddSetParametersModule call ScriptItem->RefreshChildren(), RemoveModule
			 * calls it on the script it removed from, and AddEmitter goes as far as RefreshAll().
			 *
			 * The cached data these operations invalidate is covered too, by the view model itself:
			 * EmitterScriptGraphChanged drops that emitter's stack module data on any graph edit, and
			 * SystemScriptGraphChanged empties the whole map.
			 */
			RefreshedInPlace,
		};

		/**
		 * Records a structural operation, and drops the context unless the engine already refreshed.
		 *
		 * A refresh the engine *defers* does not count as refreshed: a commandlet never pumps the tick
		 * that would run it. That is also why the deliberate drop stayed -- see EndStructuralEpoch.
		 *
		 * Cheap and idempotent outside a write scope, which is what lets every structural mutator call
		 * it unconditionally instead of asking first.
		 */
		void EndEpoch(UNiagaraSystem* System, EStructuralKind Kind = EStructuralKind::Unrefreshed)
		{
			++GStats.StructuralCalls;

			// A structural call is where the unguarded launch sites live (an emitter rename, enabling
			// an emitter); catch what they launched before anything else runs against it.
			HoldCompileDebt(System);

			if (Kind == EStructuralKind::Unrefreshed || GRebuildContextOnStructural)
			{
				DropSharedContext(System);
			}
			else
			{
				++GStats.RefreshedInPlaceCalls;
			}
		}

		/**
		 * Ends the epoch when the enclosing call returns, by whichever of its paths.
		 *
		 * Declare it *before* the FEditContext it accompanies. Destruction runs in reverse, so the
		 * context holder is released first and this then drops the shared context -- rather than
		 * destroying the context out from under a holder that still points at it.
		 */
		struct FEpochGuard
		{
			explicit FEpochGuard(UNiagaraSystem* InSystem, EStructuralKind InKind = EStructuralKind::Unrefreshed)
				: System(InSystem), Kind(InKind) {}
			~FEpochGuard() { EndEpoch(System, Kind); }

			FEpochGuard(const FEpochGuard&) = delete;
			FEpochGuard& operator=(const FEpochGuard&) = delete;

			UNiagaraSystem* System = nullptr;
			EStructuralKind Kind = EStructuralKind::Unrefreshed;
		};

#if !DREAMFX_HAS_NIAGARA_FAST_EDIT
		/**
		 * Empties one stack graph: every node between its input node and its output node is removed and
		 * the two are linked directly, which is the graph an emptied stack has.
		 *
		 * False, with nothing changed, when the stack does not have the shape the walk expects -- no
		 * parameter-map chain from the output back to an input node -- so the caller can take the
		 * per-module path instead.
		 */
		bool ClearStackGraph(UNiagaraNodeOutput& OutputNode)
		{
			// UNiagaraNodeParameterMapSet's header is private to the editor module, so it is asked by
			// class name; a subclass counts.
			auto IsParameterMapSet = [](const UEdGraphNode* Node)
			{
				static const FName MapSetName(TEXT("NiagaraNodeParameterMapSet"));
				for (const UClass* Class = Node != nullptr ? Node->GetClass() : nullptr; Class != nullptr; Class = Class->GetSuperClass())
				{
					if (Class->GetFName() == MapSetName)
					{
						return true;
					}
				}
				return false;
			};

			const UEdGraphSchema_Niagara* Schema = GetDefault<UEdGraphSchema_Niagara>();
			UNiagaraGraph* Graph = OutputNode.GetNiagaraGraph();
			if (Schema == nullptr || Graph == nullptr)
			{
				return false;
			}
			auto MapPin = [Schema](UEdGraphNode& Node, EEdGraphPinDirection Direction) -> UEdGraphPin*
			{
				for (UEdGraphPin* Pin : Node.Pins)
				{
					if (Pin != nullptr && Pin->Direction == Direction
						&& Schema->PinToTypeDefinition(Pin) == FNiagaraTypeDefinition::GetParameterMapDef())
					{
						return Pin;
					}
				}
				return nullptr;
			};

			UEdGraphPin* OutputIn = MapPin(OutputNode, EGPD_Input);
			if (OutputIn == nullptr || OutputIn->LinkedTo.Num() != 1)
			{
				return false;
			}

			// The stack's input node, by the engine's rule: follow single parameter-map links up from the
			// output until a UNiagaraNodeInput.
			//
			// Every node on that chain has to belong to a module group -- the module call, or a map set
			// carrying its overrides -- or the cut is refused. A system stack's chain also runs through
			// the emitter nodes that splice each emitter's scripts into the system's, and those are not
			// modules: RemoveModuleFromStack never touches them, and cutting them out leaves a system
			// script that no longer runs its emitters.
			UEdGraphPin* InputOut = nullptr;
			UEdGraphNode* Walk = &OutputNode;
			for (int32 Guard = 0; Guard < 100000 && InputOut == nullptr; ++Guard)
			{
				UEdGraphPin* In = MapPin(*Walk, EGPD_Input);
				if (In == nullptr || In->LinkedTo.Num() != 1 || In->LinkedTo[0] == nullptr)
				{
					return false;
				}
				UEdGraphNode* Upstream = In->LinkedTo[0]->GetOwningNode();
				if (Cast<UNiagaraNodeInput>(Upstream) != nullptr)
				{
					InputOut = In->LinkedTo[0];
				}
				else if (Cast<UNiagaraNodeFunctionCall>(Upstream) == nullptr && !IsParameterMapSet(Upstream))
				{
					return false;
				}
				Walk = Upstream;
			}
			if (InputOut == nullptr)
			{
				return false;
			}
			if (OutputIn->LinkedTo[0] == InputOut)
			{
				return true; // already empty
			}

			// Everything upstream of the output that is not the stack's input node.
			const UEdGraphNode* InputNode = InputOut->GetOwningNode();
			TArray<UEdGraphNode*> ToRemove;
			TSet<UEdGraphNode*> Seen = { &OutputNode, const_cast<UEdGraphNode*>(InputNode) };
			TArray<UEdGraphNode*> Pending = { OutputIn->LinkedTo[0]->GetOwningNode() };
			while (Pending.Num() > 0)
			{
				UEdGraphNode* Node = Pending.Pop(EAllowShrinking::No);
				if (Node == nullptr || Seen.Contains(Node))
				{
					continue;
				}
				Seen.Add(Node);
				ToRemove.Add(Node);
				for (UEdGraphPin* Pin : Node->Pins)
				{
					if (Pin != nullptr && Pin->Direction == EGPD_Input)
					{
						for (UEdGraphPin* Linked : Pin->LinkedTo)
						{
							Pending.Add(Linked != nullptr ? Linked->GetOwningNode() : nullptr);
						}
					}
				}
			}

			Graph->Modify();
			for (UEdGraphNode* Node : ToRemove)
			{
				Node->Modify();
				Graph->RemoveNode(Node);
			}
			InputOut->MakeLinkTo(OutputIn);
			return true;
		}
#endif

		/**
		 * The script group an address names, in the view model the given context works through.
		 *
		 * Null wherever that cannot be resolved -- an engine without the external edit API, a stack the
		 * lookup does not address (event handlers, simulation stages) -- and every caller treats null as
		 * "take the engine's own path", never as an error.
		 */
		UNiagaraStackScriptItemGroup* ResolveContextScriptGroup(FNiagaraExternalEditContext* Context,
			const FStackAddress& Address)
		{
#if DREAMFX_HAS_NIAGARA_EXTERNAL_EDIT
			const TSharedPtr<FNiagaraSystemViewModel> ViewModel = Context != nullptr
				? Context->*GDreamFXEditContextViewModel : nullptr;
			ENiagaraScriptUsage Usage;
			if (!ViewModel.IsValid() || !StackLookup::ScriptUsageFromName(Address.ScriptName, Usage))
			{
				return nullptr;
			}

			// Only a usage one group answers to. Simulation stages and event handlers share a usage and
			// differ by usage id, which a script name does not carry -- the first match would be some
			// other stage's stack.
			TArray<UNiagaraStackScriptItemGroup*> Groups;
			StackLookup::CollectDescendants<UNiagaraStackScriptItemGroup>(
				StackLookup::GetStackRoot(*ViewModel, Address.EmitterName), Groups, /*bStopAtT=*/true);
			UNiagaraStackScriptItemGroup* Found = nullptr;
			for (UNiagaraStackScriptItemGroup* Group : Groups)
			{
				if (Group != nullptr && Group->GetScriptUsage() == Usage)
				{
					if (Found != nullptr)
					{
						return nullptr;
					}
					Found = Group;
				}
			}
			return Found;
#else
			(void)Context;
			(void)Address;
			return nullptr;
#endif
		}

		/** Where a module stands in the context a write scope is sharing. */
		enum class EModuleInContext
		{
			/** No shared context, or its stack for the module cannot be resolved. */
			Unresolved,
			/**
			 * The stack resolves and has no item for the module: it was added to the graph by a
			 * deferred add whose batch has not refreshed the stack yet. Nothing in the context has
			 * seen it, so changing it cannot leave the context describing something stale -- the
			 * batch's refresh builds its item from the graph as it is then.
			 */
			Pending,
			/** The context has an item for it. */
			Present,
		};

		EModuleInContext FindModuleInSharedContext(const FStackAddress& ModuleAddress, UNiagaraStackModuleItem*& OutItem)
		{
			OutItem = nullptr;
			const TSharedPtr<FNiagaraExternalEditContext>* Shared = ModuleAddress.System != nullptr
				? GSharedContexts.Find(ModuleAddress.System) : nullptr;
			UNiagaraStackScriptItemGroup* Group = ResolveContextScriptGroup(
				Shared != nullptr ? Shared->Get() : nullptr, ModuleAddress);
			if (Group == nullptr)
			{
				return EModuleInContext::Unresolved;
			}
			OutItem = StackLookup::FindModuleItem(*Group, ModuleAddress.ModuleName);
			return OutItem != nullptr ? EModuleInContext::Present : EModuleInContext::Pending;
		}

		/**
		 * Rewrites the `{"refPath": "..."}` spelling of an object reference to the bare path string,
		 * throughout a property JSON blob.
		 *
		 * UE 5.8.1 replaced the external edit API's property importer: 5.8.0 called
		 * `UToolsetLibrary::SetObjectProperties(..., EBypassContainerCheck::Yes)`, 5.8.1 calls
		 * `FJsonObjectConverter::JsonObjectToUStruct` directly. The exporter was not changed with it, so
		 * the engine now emits object references in a shape its own importer rejects, and every property
		 * that holds one fails to apply -- a mesh renderer's `Meshes`, an audio player's `SoundToPlay`.
		 * The failure is per-object and total: one bad reference fails the whole blob.
		 *
		 * Measured rather than guessed: `[]` imports, `[{"scale":{...}}]` imports, and
		 * `[{"mesh":{"refPath":"..."}}]` does not while `[{"mesh":"..."}]` does.
		 *
		 * This runs on the way into the engine and not on the way out, so the exported text keeps the
		 * engine's own spelling. When Epic fixes the importer this function is the only thing to delete.
		 *
		 * Deleting it is an experiment, not a cleanup: build the content pack on the new engine with
		 * this gone and check the count, because "the current build is green" says nothing about a
		 * build without it. The static switch exemption was retired on that reasoning and had to be
		 * put back -- a full build went 55/0/0 to 54/1/2 the moment it was actually removed.
		 */
		TSharedPtr<FJsonValue> RewriteObjectReferences(const TSharedPtr<FJsonValue>& Value)
		{
			if (!Value.IsValid())
			{
				return Value;
			}

			if (Value->Type == EJson::Object)
			{
				const TSharedPtr<FJsonObject> Object = Value->AsObject();

				// Exactly one field, named refPath, holding a string: that shape is the exporter's, not
				// something a Niagara property struct declares, so there is nothing else it could be.
				if (Object->Values.Num() == 1)
				{
					if (const TSharedPtr<FJsonValue>* RefPath = Object->Values.Find(TEXT("refPath")))
					{
						if ((*RefPath)->Type == EJson::String)
						{
							return MakeShared<FJsonValueString>((*RefPath)->AsString());
						}
					}
				}

				const TSharedRef<FJsonObject> Rewritten = MakeShared<FJsonObject>();
				for (const TPair<FString, TSharedPtr<FJsonValue>>& Field : Object->Values)
				{
					Rewritten->SetField(Field.Key, RewriteObjectReferences(Field.Value));
				}
				return MakeShared<FJsonValueObject>(Rewritten);
			}

			if (Value->Type == EJson::Array)
			{
				TArray<TSharedPtr<FJsonValue>> Rewritten;
				for (const TSharedPtr<FJsonValue>& Element : Value->AsArray())
				{
					Rewritten.Add(RewriteObjectReferences(Element));
				}
				return MakeShared<FJsonValueArray>(Rewritten);
			}

			return Value;
		}

		/** The blob as the engine's importer can read it. Returns the input unchanged if it will not parse. */
		FString NormalizeObjectReferences(const FString& PropertiesJson)
		{
			if (PropertiesJson.IsEmpty())
			{
				return PropertiesJson;
			}

			TSharedPtr<FJsonObject> Parsed;
			const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(PropertiesJson);
			if (!FJsonSerializer::Deserialize(Reader, Parsed) || !Parsed.IsValid())
			{
				// Not our JSON to fix. Let the engine report whatever it makes of it.
				return PropertiesJson;
			}

			const TSharedPtr<FJsonValue> Rewritten =
				RewriteObjectReferences(MakeShared<FJsonValueObject>(Parsed));

			FString Out;
			const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
			FJsonSerializer::Serialize(Rewritten->AsObject().ToSharedRef(), Writer);
			return Out;
		}

		/**
		 * A compile-time constant as the string a pin default holds.
		 *
		 * Shared by both static write paths -- the switch pin on the function call node and the
		 * override pin on the map set node -- because the encoding is the same either way: build a
		 * variable of the *static-flagged* type and let the schema serialise it. The flag has to be on
		 * the type here, which is the whole reason these paths exist; it is what the external edit
		 * API's payload cannot carry.
		 */
		bool EncodeStaticPinDefault(const FNiagaraTypeDefinition& Type, FName InputName,
			const FInputValue& Value, FString& OutPinDefault, TArray<FString>& OutErrors)
		{
			const UEdGraphSchema_Niagara* Schema = GetDefault<UEdGraphSchema_Niagara>();
			if (Schema == nullptr)
			{
				OutErrors.Add(TEXT("The Niagara graph schema is unavailable."));
				return false;
			}

			FNiagaraVariable LocalValue(Type, NAME_None);
			LocalValue.AllocateData();

			if (Value.Mode == EInputValueMode::Literal
				&& Value.LiteralBytes.Num() == LocalValue.GetSizeInBytes())
			{
				LocalValue.SetData(Value.LiteralBytes.GetData());
			}
			else if (Value.Mode == EInputValueMode::Enum && Value.EnumType != nullptr)
			{
				const int64 EntryValue = Value.EnumType->GetValueByName(Value.EnumEntryName);
				if (EntryValue == INDEX_NONE || LocalValue.GetSizeInBytes() != sizeof(int32))
				{
					OutErrors.Add(FString::Printf(TEXT("'%s' is not an entry of enum '%s'."),
						*Value.EnumEntryName.ToString(), *Value.EnumType->GetName()));
					return false;
				}
				const int32 Narrowed = static_cast<int32>(EntryValue);
				LocalValue.SetData(reinterpret_cast<const uint8*>(&Narrowed));
			}
			else
			{
				OutErrors.Add(FString::Printf(
					TEXT("A static input takes a compile-time constant; '%s' was given a value this write path cannot encode."),
					*InputName.ToString()));
				return false;
			}

			if (!Schema->TryGetPinDefaultValueFromNiagaraVariable(LocalValue, OutPinDefault))
			{
				OutErrors.Add(FString::Printf(TEXT("Niagara could not encode a %s value as a pin default for '%s'."),
					*Type.GetName(), *InputName.ToString()));
				return false;
			}
			return true;
		}

		/**
		 * A linked value for a static switch, resolved against the module's own default binding.
		 *
		 * The engine has no call-site mechanism for this at all. A calling node can hand a switch a
		 * compile-time constant (the pin default), and nothing else: the traversal resolves the pin
		 * with ResolveConstantValue (NiagaraTraversalStateContext.cpp:54), and a wire onto the pin
		 * leaves the selector INDEX_NONE with two ensures (NiagaraGraphDigest.cpp:4235; measured --
		 * the wire shape was built and rejected). Every "linked" switch the stack shows in real
		 * content is the module's OWN default binding, which the caller never writes.
		 *
		 * So a linked value that names the module's default binding is a no-op -- writing nothing is
		 * exactly what reproduces the original, and it is what the API rail's value-unchanged
		 * early-out used to do by accident. A linked value that names anything else asks for a
		 * mechanism the engine does not have, and says so in words. The API rail said it with an
		 * appError instead: SetLinkedParameterValue's unconditional RemoveOverridePin CastCheckeds
		 * this pin's owner as a parameter map set -- a legal source file killing the editor.
		 *
		 * The default binding is read off the called graph's VariableToScriptVariable map through
		 * reflection -- the map and UNiagaraScriptVariable's DefaultMode/DefaultBinding are
		 * UPROPERTYs, the same route FindGraphVariableTypeByName takes for types.
		 */
		bool LinkStaticSwitchPin(UNiagaraNodeFunctionCall& Node, UNiagaraGraph& CalledGraph,
			FName SwitchVariableName, const FNiagaraVariableBase& LinkedVariable,
			TArray<FString>& OutErrors)
		{
			FName DefaultBindingName;

			FMapProperty* MapProperty = CastField<FMapProperty>(
				CalledGraph.GetClass()->FindPropertyByName(TEXT("VariableToScriptVariable")));
			if (MapProperty != nullptr)
			{
				FScriptMapHelper Map(MapProperty, MapProperty->ContainerPtrToValuePtr<void>(&CalledGraph));
				for (FScriptMapHelper::FIterator It(Map); It; ++It)
				{
					const FNiagaraVariable* Key = reinterpret_cast<const FNiagaraVariable*>(
						Map.GetKeyPtr(It.GetInternalIndex()));
					if (Key == nullptr || Key->GetName() != SwitchVariableName)
					{
						continue;
					}
					UObject* ScriptVariable = *reinterpret_cast<UObject* const*>(
						Map.GetValuePtr(It.GetInternalIndex()));
					if (ScriptVariable == nullptr)
					{
						break;
					}
					FStructProperty* BindingProperty = CastField<FStructProperty>(
						ScriptVariable->GetClass()->FindPropertyByName(TEXT("DefaultBinding")));
					FNameProperty* NameProperty = BindingProperty != nullptr
						? CastField<FNameProperty>(BindingProperty->Struct->FindPropertyByName(TEXT("Name")))
						: nullptr;
					if (NameProperty != nullptr)
					{
						const void* Binding = BindingProperty->ContainerPtrToValuePtr<void>(ScriptVariable);
						DefaultBindingName = NameProperty->GetPropertyValue_InContainer(Binding);
					}
					break;
				}
			}

			if (DefaultBindingName == LinkedVariable.GetName())
			{
				// The source spells out what the module already does. Writing nothing is the exact
				// reproduction -- the pin default stays untouched and the module's binding governs,
				// same as the original asset.
				return true;
			}

			OutErrors.Add(FString::Printf(
				TEXT("Static switch '%s' cannot be linked to '%s' from a module call: Niagara resolves a switch from a compile-time constant or from the module's own default binding%s. Set a literal value, or change the binding inside the module."),
				*SwitchVariableName.ToString(), *LinkedVariable.GetName().ToString(),
				DefaultBindingName.IsNone()
					? TEXT("")
					: *FString::Printf(TEXT(" (which is '%s' here)"), *DefaultBindingName.ToString())));
			return false;
		}

		// Defined further down, next to the other graph lookups; declared here because the pin-default
		// repair below runs before them in the file and there is no reason to reorder either.
		UNiagaraNodeFunctionCall* FindModuleNode(const FStackAddress& ModuleAddress);

		/**
		 * How many floats a type is, for the types that are nothing but floats.
		 *
		 * The list is explicit rather than derived from the size because a same-sized type that is
		 * not floats -- SpawnInfo is two ints -- would be respelled into nonsense by the caller.
		 *
		 * Named for the pin defaults rather than the types because the lowering layer has its own
		 * near-identical FloatComponentCount with a different contract (vector family only, no
		 * scalar float). Two anonymous-namespace functions of one name land in the same unity blob
		 * and stop the build -- on one project and not the other, since the blobs are packed per
		 * project. Merging them would be worse: a caller of either would silently get the other's
		 * answer for a plain float.
		 */
		int32 PinDefaultFloatCount(const FNiagaraTypeDefinition& Type)
		{
			if (Type == FNiagaraTypeDefinition::GetFloatDef())    { return 1; }
			if (Type == FNiagaraTypeDefinition::GetVec2Def())     { return 2; }
			if (Type == FNiagaraTypeDefinition::GetVec3Def())     { return 3; }
			if (Type == FNiagaraTypeDefinition::GetPositionDef()) { return 3; }
			if (Type == FNiagaraTypeDefinition::GetVec4Def())     { return 4; }
			if (Type == FNiagaraTypeDefinition::GetColorDef())    { return 4; }
			if (Type == FNiagaraTypeDefinition::GetQuatDef())     { return 4; }
			return 0;
		}

		/**
		 * The engine's own pin-default string with every number in it respelled losslessly.
		 *
		 * Every engine encoder for a float-bearing type rounds: colour is FLinearColor::ToString(),
		 * which is "%f"; the vector and quaternion encoders are "%3.3f", so a position of 1234.5678
		 * is stored as 1234.568. That is a silent edit to authored data, and it is what made
		 * Emitter.MyColor3 come back as 0.01 from an asset holding 0.01000011.
		 *
		 * Rather than restate each encoder's format here -- five formats that would then have to be
		 * kept in step with the engine's, including the "(X=%3.3f, Y=%3.3f)" that is deliberately not
		 * ToString() -- this takes the engine's answer and substitutes the numbers inside it. The
		 * format, separators and spacing stay whatever the engine says they are, so a type this code
		 * has never heard of is still handled, and the count check means a format that does not look
		 * the way we assume is declined rather than mangled.
		 *
		 * Returns false when nothing needs changing, so the caller can skip touching the graph.
		 */
		bool RespellPinDefaultLossless(const FNiagaraTypeDefinition& Type, const FInputValue& Value,
			const FString& EngineDefault, FString& OutRespelled)
		{
			const int32 Components = PinDefaultFloatCount(Type);
			if (Components == 0 || Value.Mode != EInputValueMode::Literal
				|| Value.LiteralBytes.Num() != Components * static_cast<int32>(sizeof(float)))
			{
				return false;
			}

			const float* Floats = reinterpret_cast<const float*>(Value.LiteralBytes.GetData());

			// Every maximal run of number characters, in order. A run may carry a sign or an exponent;
			// both stay inside the run so that the replacement lands on the whole number.
			TArray<TPair<int32, int32>> Spans;
			for (int32 Index = 0; Index < EngineDefault.Len(); )
			{
				const TCHAR Character = EngineDefault[Index];
				const bool bStartsNumber = FChar::IsDigit(Character)
					|| ((Character == TEXT('-') || Character == TEXT('+') || Character == TEXT('.'))
						&& Index + 1 < EngineDefault.Len() && FChar::IsDigit(EngineDefault[Index + 1]));
				if (!bStartsNumber)
				{
					++Index;
					continue;
				}

				const int32 Start = Index++;
				while (Index < EngineDefault.Len()
					&& (FChar::IsDigit(EngineDefault[Index]) || EngineDefault[Index] == TEXT('.')))
				{
					++Index;
				}
				if (Index < EngineDefault.Len()
					&& (EngineDefault[Index] == TEXT('e') || EngineDefault[Index] == TEXT('E')))
				{
					const int32 ExponentStart = Index++;
					if (Index < EngineDefault.Len()
						&& (EngineDefault[Index] == TEXT('-') || EngineDefault[Index] == TEXT('+')))
					{
						++Index;
					}
					if (Index < EngineDefault.Len() && FChar::IsDigit(EngineDefault[Index]))
					{
						while (Index < EngineDefault.Len() && FChar::IsDigit(EngineDefault[Index]))
						{
							++Index;
						}
					}
					else
					{
						Index = ExponentStart; // a trailing 'e' that was not an exponent after all
					}
				}
				Spans.Emplace(Start, Index - Start);
			}

			if (Spans.Num() != Components)
			{
				return false;
			}

			// Back to front, so an earlier span's offsets survive a later one's replacement.
			FString Result = EngineDefault;
			for (int32 Component = Components - 1; Component >= 0; --Component)
			{
				Result = Result.Left(Spans[Component].Key)
					+ FormatFloatLossless(Floats[Component])
					+ Result.RightChop(Spans[Component].Key + Spans[Component].Value);
			}

			if (Result == EngineDefault)
			{
				return false;
			}
			OutRespelled = MoveTemp(Result);
			return true;
		}

		FNiagaraExt_StackItemReference ToReference(const FStackAddress& Address)
		{
			FNiagaraExt_StackItemReference Reference(Address.System, Address.EmitterName, Address.ScriptName, Address.ModuleName);
			Reference.RendererIndex = Address.RendererIndex;
			Reference.InputNameStack = Address.InputNameStack;
			return Reference;
		}

		/** Fills a stack input value struct from the adapter's neutral representation. */
		bool ToStackInputValue(const FInputValue& Value, FNiagaraExt_StackInputValue& OutValue, TArray<FString>& OutErrors)
		{
			switch (Value.Mode)
			{
			case EInputValueMode::Literal:
				if (Value.LiteralStruct == nullptr || Value.LiteralBytes.Num() == 0)
				{
					OutErrors.Add(TEXT("Internal error: literal input value has no struct or no data."));
					return false;
				}
				OutValue.InitializeAs(Value.LiteralStruct, Value.LiteralBytes.GetData());
				return true;

			case EInputValueMode::Enum:
			{
				FNiagaraExt_StackInputData_Enum& Data = OutValue.InitializeAs<FNiagaraExt_StackInputData_Enum>();
				Data.Enum = Value.EnumType;
				Data.EnumName = Value.EnumEntryName;
				return true;
			}

			case EInputValueMode::Linked:
			{
				FNiagaraExt_StackInputData_Linked& Data = OutValue.InitializeAs<FNiagaraExt_StackInputData_Linked>();
				Data.LinkedVariable.Name = Value.LinkedVariable.GetName();
				Data.LinkedVariable.Type = Value.LinkedVariable.GetType();
				return true;
			}

			case EInputValueMode::Hlsl:
			{
				FNiagaraExt_StackInputData_HlslExpression& Data = OutValue.InitializeAs<FNiagaraExt_StackInputData_HlslExpression>();
				Data.HlslExpression = Value.HlslExpression;
				return true;
			}

			case EInputValueMode::DynamicInput:
			{
				FNiagaraExt_StackInputData_DynamicInput& Data = OutValue.InitializeAs<FNiagaraExt_StackInputData_DynamicInput>();
				Data.DynamicInputAsset = Value.DynamicInputAsset;
				return true;
			}

			case EInputValueMode::DataInterface:
			{
				FNiagaraExt_StackInputData_DataInterface& Data = OutValue.InitializeAs<FNiagaraExt_StackInputData_DataInterface>();
				Data.PropertyValues = NormalizeObjectReferences(Value.DataInterfaceJson);
				return true;
			}

			default:
				OutErrors.Add(TEXT("Internal error: attempted to write an unset input value."));
				return false;
			}
		}

		/** Inverse of ToStackInputValue, for the decompiler. */
		void FromStackInputValue(const FNiagaraExt_StackInputValue& In, FInputValue& OutValue)
		{
			if (const FNiagaraExt_StackInputData_Enum* Data = In.GetPtr<FNiagaraExt_StackInputData_Enum>())
			{
				OutValue = FInputValue::MakeEnum(Data->Enum, Data->EnumName);
				return;
			}
			if (const FNiagaraExt_StackInputData_Linked* Data = In.GetPtr<FNiagaraExt_StackInputData_Linked>())
			{
				OutValue = FInputValue::MakeLinked(FNiagaraVariableBase(Data->LinkedVariable.Type, Data->LinkedVariable.Name));
				return;
			}
			if (const FNiagaraExt_StackInputData_HlslExpression* Data = In.GetPtr<FNiagaraExt_StackInputData_HlslExpression>())
			{
				OutValue = FInputValue::MakeHlsl(Data->HlslExpression);
				return;
			}
			if (const FNiagaraExt_StackInputData_DynamicInput* Data = In.GetPtr<FNiagaraExt_StackInputData_DynamicInput>())
			{
				OutValue = FInputValue::MakeDynamicInput(Data->DynamicInputAsset);
				return;
			}
			if (const FNiagaraExt_StackInputData_DataInterface* Data = In.GetPtr<FNiagaraExt_StackInputData_DataInterface>())
			{
				OutValue = FInputValue::MakeDataInterface(nullptr, Data->PropertyValues);
				return;
			}
			if (In.GetPtr<FNiagaraExt_StackInputData_Unsupported>() != nullptr)
			{
				OutValue = FInputValue();
				return;
			}
			if (In.IsValid())
			{
				OutValue = FInputValue::MakeLiteral(In.GetScriptStruct(), In.GetMemory());
				return;
			}
			OutValue = FInputValue();
		}

		/**
		 * Inverse of ToVariableValue.
		 *
		 * Separate from FromStackInputValue because the two carry different payload structs even
		 * though both descend from FNiagaraExt_InstancedValue: a stack input can be a link, an HLSL
		 * expression or a dynamic input chain, and a variable value never is.
		 */
		void FromVariableValue(const FNiagaraExt_VariableValue& In, FInputValue& OutValue)
		{
			if (const FNiagaraExt_VariableValue_Enum* Data = In.GetPtr<FNiagaraExt_VariableValue_Enum>())
			{
				OutValue = FInputValue::MakeEnum(Data->Enum, Data->EnumName);
				return;
			}
			if (const FNiagaraExt_VariableValue_DataInterface* Data = In.GetPtr<FNiagaraExt_VariableValue_DataInterface>())
			{
				// The configuration IS the value, exactly as it is for the object reference below.
				// Reporting an empty one -- which this did, deliberately, while plan 3.5's "declare
				// but do not configure" stood -- exported every user data interface as a bare
				// declaration, so a rebuilt mirror default-constructed the collision sources and
				// property readers the effect queries the world through.
				//
				// The property list is built by the same rule the engine's own reader uses for
				// module-input interfaces (its private GetAllPropertyNames): everything visible to
				// blueprints or the details panel, minus the deprecated. Matching that rule is the
				// point -- the two channels must mean the same thing by a blob, because they share
				// the applier that consumes it.
				UNiagaraDataInterface* Instance = Data->DataInterface;
				FString Json;
				if (Instance != nullptr)
				{
					EPropertyFlags CheckFlags = CPF_BlueprintVisible | CPF_BlueprintAssignable;
					if (GEditor != nullptr)
					{
						CheckFlags |= CPF_Edit;
					}
					TArray<FName> PropertyNames;
					for (TFieldIterator<FProperty> It(Instance->GetClass()); It; ++It)
					{
						if (It->HasAnyPropertyFlags(CheckFlags) && !It->HasAnyPropertyFlags(CPF_Deprecated))
						{
							PropertyNames.Add(It->GetFName());
						}
					}
					const FNiagaraExternalEditPropertyProvider& Provider =
						UNiagaraExternalEditUtilities::GetPropertyProvider();
					Json = Provider.GetObjectProperties(Instance, PropertyNames);

					// Suppressed against the class default, the same bargain every other value in the
					// export makes. A parameter meant to be filled at runtime is declared bare, and
					// without this every one of them would come back carrying a full blob of its own
					// defaults -- true, useless, and enough of it to bury the parameters that do say
					// something. The CDO is the baseline because it is what the store's own
					// AddParameter news up.
					if (const UObject* Pristine = Instance->GetClass()->GetDefaultObject())
					{
						if (Json == Provider.GetObjectProperties(Pristine, PropertyNames))
						{
							Json.Reset();
						}
					}
				}
				OutValue = FInputValue::MakeDataInterface(
					Instance != nullptr ? Instance->GetClass() : Data->DataInterfaceClass.Get(), Json);
				return;
			}
			if (const FNiagaraExt_VariableValue_Object* Data = In.GetPtr<FNiagaraExt_VariableValue_Object>())
			{
				// The reference IS the value here, unlike a data interface. Returning an unset value
				// -- which this did -- exported the parameter as a bare declaration, and the rebuild
				// left an empty slot: the _LevelUpSpawn systems came back without the texture their
				// "LEVEL UP" text is drawn from.
				OutValue = FInputValue::MakeObjectAsset(Data->Object);
				return;
			}
			if (In.IsValid())
			{
				OutValue = FInputValue::MakeLiteral(In.GetScriptStruct(), In.GetMemory());
				return;
			}
			OutValue = FInputValue();
		}

		/** Builds the FNiagaraVariant that FNiagaraExt_VariableValue::Set expects for a user variable. */
		bool ToVariableValue(const FInputValue& Value, const FNiagaraTypeDefinition& Type,
			FNiagaraExt_VariableValue& OutValue, TArray<FString>& OutErrors)
		{
			switch (Value.Mode)
			{
			case EInputValueMode::Literal:
			{
				if (Value.LiteralBytes.Num() == 0)
				{
					OutErrors.Add(TEXT("Internal error: literal default has no data."));
					return false;
				}
				const FNiagaraVariant Variant(Value.LiteralBytes.GetData(), Value.LiteralBytes.Num());
				OutValue.Set(Type, Variant);
				return true;
			}

			case EInputValueMode::Enum:
			{
				const int32 EnumValue = Value.EnumType ? static_cast<int32>(Value.EnumType->GetValueByName(Value.EnumEntryName)) : 0;
				const FNiagaraVariant Variant(&EnumValue, sizeof(int32));
				OutValue.Set(Type, Variant);
				return true;
			}

			case EInputValueMode::DataInterface:
			{
				// Declaration only: the DI instance is created by the engine and fed at runtime (3.5).
				FNiagaraVariant Variant;
				Variant.SetDataInterface(nullptr);
				OutValue.Set(Type, Variant);
				return true;
			}

			case EInputValueMode::ObjectAsset:
			{
				// A null asset is written as deliberately as a non-null one: the source said the slot
				// is empty, and leaving whatever the previous build put there would be a rebuild that
				// does not match its source.
				FNiagaraVariant Variant;
				Variant.SetUObject(Value.ObjectAsset);
				OutValue.Set(Type, Variant);
				return true;
			}

			default:
				OutErrors.Add(TEXT("Internal error: user variable defaults must be literals, enums or data interfaces."));
				return false;
			}
		}
	}

	// -------------------------------------------------------------------------------------------
	// FStackAddress
	// -------------------------------------------------------------------------------------------

	FStackAddress FStackAddress::WithEmitter(FName InEmitterName) const
	{
		FStackAddress Copy = *this;
		Copy.EmitterName = InEmitterName;
		return Copy;
	}

	FStackAddress FStackAddress::WithScript(FName InScriptName) const
	{
		FStackAddress Copy = *this;
		Copy.ScriptName = InScriptName;
		return Copy;
	}

	FStackAddress FStackAddress::WithModule(FName InModuleName) const
	{
		FStackAddress Copy = *this;
		Copy.ModuleName = InModuleName;
		return Copy;
	}

	FStackAddress FStackAddress::WithRenderer(int32 InRendererIndex) const
	{
		FStackAddress Copy = *this;
		Copy.RendererIndex = InRendererIndex;
		return Copy;
	}

	FStackAddress FStackAddress::WithInput(FName InInputName) const
	{
		FStackAddress Copy = *this;
		Copy.InputNameStack.Add(InInputName);
		return Copy;
	}

	FStackAddress FStackAddress::WithInputPath(const TArray<FName>& InPath) const
	{
		FStackAddress Copy = *this;
		Copy.InputNameStack = InPath;
		return Copy;
	}

	// -------------------------------------------------------------------------------------------
	// FInputValue
	// -------------------------------------------------------------------------------------------

	FInputValue FInputValue::MakeLiteral(const UScriptStruct* Struct, const void* SourceMemory)
	{
		FInputValue Value;
		if (Struct == nullptr || SourceMemory == nullptr)
		{
			return Value;
		}
		Value.Mode = EInputValueMode::Literal;
		Value.LiteralStruct = Struct;
		Value.LiteralBytes.SetNumUninitialized(Struct->GetStructureSize());
		FMemory::Memcpy(Value.LiteralBytes.GetData(), SourceMemory, Struct->GetStructureSize());
		return Value;
	}

	FInputValue FInputValue::MakeEnum(UEnum* Enum, FName EntryName)
	{
		FInputValue Value;
		Value.Mode = EInputValueMode::Enum;
		Value.EnumType = Enum;
		Value.EnumEntryName = EntryName;
		return Value;
	}

	FInputValue FInputValue::MakeLinked(const FNiagaraVariableBase& Variable)
	{
		FInputValue Value;
		Value.Mode = EInputValueMode::Linked;
		Value.LinkedVariable = Variable;
		return Value;
	}

	FInputValue FInputValue::MakeHlsl(const FString& Expression)
	{
		FInputValue Value;
		Value.Mode = EInputValueMode::Hlsl;
		Value.HlslExpression = Expression;
		return Value;
	}

	FInputValue FInputValue::MakeDynamicInput(UNiagaraScript* Asset)
	{
		FInputValue Value;
		Value.Mode = EInputValueMode::DynamicInput;
		Value.DynamicInputAsset = Asset;
		return Value;
	}

	FInputValue FInputValue::MakeDataInterface(UClass* Class, const FString& Json)
	{
		FInputValue Value;
		Value.Mode = EInputValueMode::DataInterface;
		Value.DataInterfaceClass = Class;
		Value.DataInterfaceJson = Json;
		return Value;
	}

	FInputValue FInputValue::MakeObjectAsset(UObject* Asset)
	{
		FInputValue Value;
		Value.Mode = EInputValueMode::ObjectAsset;
		Value.ObjectAsset = Asset;
		return Value;
	}

	bool FInputValue::Equals(const FInputValue& Other) const
	{
		if (Mode != Other.Mode)
		{
			return false;
		}

		switch (Mode)
		{
		case EInputValueMode::Literal:
			return LiteralStruct == Other.LiteralStruct && LiteralBytes == Other.LiteralBytes;
		case EInputValueMode::Enum:
			return EnumType == Other.EnumType && EnumEntryName == Other.EnumEntryName;
		case EInputValueMode::Linked:
			return LinkedVariable == Other.LinkedVariable;
		case EInputValueMode::Hlsl:
			return HlslExpression == Other.HlslExpression;
		case EInputValueMode::DynamicInput:
			return DynamicInputAsset == Other.DynamicInputAsset;
		case EInputValueMode::DataInterface:
			return DataInterfaceJson == Other.DataInterfaceJson;
		case EInputValueMode::ObjectAsset:
			return ObjectAsset == Other.ObjectAsset;
		default:
			return true;
		}
	}

	FString NormalizeInputIdentifier(const FString& Name)
	{
		FString Result = Name;
		Result.ReplaceInline(TEXT(" "), TEXT(""), ESearchCase::CaseSensitive);
		Result.ReplaceInline(TEXT("_"), TEXT(""), ESearchCase::CaseSensitive);
		// Hyphens come from enum display labels like "Non-Uniform"; a DSL identifier cannot hold one,
		// so both sides drop it.
		Result.ReplaceInline(TEXT("-"), TEXT(""), ESearchCase::CaseSensitive);
		Result.ToLowerInline();
		// Inline edit conditions come back namespace-qualified ("Module.WriteLifetime") while ordinary
		// inputs do not ("Lifetime"). Inside a module call the namespace is implied, so it is dropped
		// on both sides rather than forcing authors to know which inputs happen to be checkboxes.
		Result.RemoveFromStart(TEXT("module."), ESearchCase::CaseSensitive);
		return Result;
	}

	FString ToInputIdentifier(FName InputName)
	{
		FString Result = InputName.ToString();
		Result.ReplaceInline(TEXT(" "), TEXT(""), ESearchCase::CaseSensitive);
		Result.RemoveFromStart(TEXT("Module."), ESearchCase::IgnoreCase);
		return ToNameToken(Result);
	}

	FString ToNameToken(const FString& Name)
	{
		if (Name.IsEmpty())
		{
			return Name;
		}

		// The lexer's own rule, segment by segment: a dotted name is bare only when every segment is.
		auto IsBareSegment = [](const FString& Segment)
		{
			if (Segment.IsEmpty() || !(FChar::IsAlpha(Segment[0]) || Segment[0] == TEXT('_')))
			{
				return false;
			}
			for (const TCHAR Character : Segment)
			{
				if (!FChar::IsAlnum(Character) && Character != TEXT('_'))
				{
					return false;
				}
			}
			return true;
		};

		TArray<FString> Segments;
		Name.ParseIntoArray(Segments, TEXT("."), /*InCullEmpty=*/false);

		bool bBare = Segments.Num() > 0;
		for (const FString& Segment : Segments)
		{
			bBare = bBare && IsBareSegment(Segment);
		}

		if (bBare)
		{
			return Name;
		}

		// A name containing a back-quote has no representation at all; the escape would need an
		// escape. Nothing in Niagara produces one, and inventing a rule for it now would be a rule
		// nobody could check.
		return FString::Printf(TEXT("`%s`"), *Name);
	}

	FString FormatFloatLossless(float Value)
	{
		// Keep the short form whenever it survives the trip and widen only for the values that need
		// it, so the overwhelming majority of values are spelled the way everything else spells them.
		//
		// The widening is not cosmetic. 11/15 stores as 0.73333335 and SanitizeFloat returns
		// 0.733333, which is *below* the value it came from; Niagara resolves WarmupTime with
		// FloorToInt(WarmupTime / WarmupTickDelta), so a value landing a hair low costs a whole tick
		// and 0.733333 rebuilds as 0.666667.
		FString Text = FString::SanitizeFloat(Value);
		if (FCString::Atof(*Text) == Value)
		{
			return Text;
		}

		for (int32 Digits = 7; Digits <= 9; ++Digits)
		{
			FString Candidate = FString::Printf(TEXT("%.*g"), Digits, Value);
			if (FCString::Atof(*Candidate) == Value)
			{
				// %g drops the decimal point once the value is integral, and a bare 1 reads as an int
				// rather than a float, so put it back.
				if (!Candidate.Contains(TEXT(".")) && !Candidate.Contains(TEXT("e")))
				{
					Candidate += TEXT(".0");
				}
				return Candidate;
			}
		}

		// Not a finite number: SanitizeFloat already returned it verbatim.
		return Text;
	}

	const FInputSchema* FModuleSchema::FindInput(FName Name) const
	{
		return Inputs.FindByPredicate([Name](const FInputSchema& Input) { return Input.Name == Name; });
	}

	const FInputSchema* FModuleSchema::FindInputByIdentifier(const FString& Identifier) const
	{
		if (const FInputSchema* Exact = Inputs.FindByPredicate(
			[&Identifier](const FInputSchema& Input) { return Input.Name.ToString() == Identifier; }))
		{
			return Exact;
		}

		const FString Normalized = NormalizeInputIdentifier(Identifier);
		return Inputs.FindByPredicate([&Normalized](const FInputSchema& Input)
		{
			return NormalizeInputIdentifier(Input.Name.ToString()) == Normalized;
		});
	}

	void FModuleSchema::FindInputsByIdentifier(const FString& Identifier, TArray<const FInputSchema*>& OutMatches) const
	{
		// Exact first, then the rest of the normalised matches, so a caller that takes the first entry
		// gets what FindInputByIdentifier would have given it.
		for (const FInputSchema& Input : Inputs)
		{
			if (Input.Name.ToString() == Identifier)
			{
				OutMatches.Add(&Input);
			}
		}

		const FString Normalized = NormalizeInputIdentifier(Identifier);
		for (const FInputSchema& Input : Inputs)
		{
			if (Input.Name.ToString() != Identifier
				&& NormalizeInputIdentifier(Input.Name.ToString()) == Normalized)
			{
				OutMatches.Add(&Input);
			}
		}
	}

	const FInputInfo* FModuleInfo::FindInput(FName Name) const
	{
		return Inputs.FindByPredicate([Name](const FInputInfo& Input) { return Input.Name == Name; });
	}

	const FScriptStackInfo* FEmitterInfo::FindStack(FName ScriptName) const
	{
		return Stacks.FindByPredicate([ScriptName](const FScriptStackInfo& Stack) { return Stack.ScriptName == ScriptName; });
	}

	// -------------------------------------------------------------------------------------------
	// System lifecycle
	// -------------------------------------------------------------------------------------------

	UNiagaraSystem* FNiagaraAdapter::AcquireSystem(const FString& PackagePath, const FString& AssetName,
		bool& bOutCreated, TArray<FString>& OutErrors)
	{
		bOutCreated = false;
		const FString PackageName = PackagePath / AssetName;

		if (FPackageName::DoesPackageExist(PackageName))
		{
			// R9. CreateNiagaraSystem does no collision handling at all; a partially loaded package
			// later trips ValidatePackage's appError inside SavePackage and kills the process. Loading
			// fully first is what makes regeneration -- the normal case -- survivable.
			UPackage* Package = LoadPackage(nullptr, *PackageName, LOAD_None);
			if (Package == nullptr)
			{
				OutErrors.Add(FString::Printf(TEXT("Package '%s' exists on disk but could not be loaded."), *PackageName));
				return nullptr;
			}
			Package->FullyLoad();

			if (UNiagaraSystem* Existing = FindObject<UNiagaraSystem>(Package, *AssetName))
			{
				// Reusing the object, not recreating it, is what keeps the 4.5 identity contract:
				// every level actor, blueprint and sequencer reference survives regeneration.
				return Existing;
			}

			OutErrors.Add(FString::Printf(
				TEXT("Package '%s' exists but does not contain a Niagara System named '%s'. Refusing to overwrite it."),
				*PackageName, *AssetName));
			return nullptr;
		}

		// Unsaved builds and previews also own their asset identity. A second build must edit
		// that object instead of constructing another UObject with the same package/name.
		// /Temp callers own probe lifetimes and may intentionally recreate their fixed names.
		if (UPackage* Package = !PackageName.StartsWith(TEXT("/Temp/")) ? FindPackage(nullptr, *PackageName) : nullptr)
		{
			if (UNiagaraSystem* Existing = FindObject<UNiagaraSystem>(Package, *AssetName))
			{
				return Existing;
			}
			if (FindObject<UObject>(Package, *AssetName) != nullptr)
			{
				OutErrors.Add(FString::Printf(TEXT("'%s' already names a non-system object in memory."), *PackageName));
				return nullptr;
			}
		}

		FNiagaraExternalEditContext Context;
		UNiagaraSystem* System = UNiagaraExternalEditUtilities::CreateNiagaraSystem(AssetName, PackagePath, nullptr, Context);
		Drain(Context, OutErrors);

		if (System == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("Failed to create Niagara System '%s' at '%s'."), *AssetName, *PackagePath));
			return nullptr;
		}

		bOutCreated = true;
		return System;
	}

	namespace
	{
		// Both are array priorities. Removing our own entry reveals the current
		// underlying setting, including updates made by other owners in the meantime.
#if UE_VERSION_OLDER_THAN(5, 8, 0)
		constexpr EConsoleVariableFlags TraversalPriority = ECVF_SetByPreview;
#else
		constexpr EConsoleVariableFlags TraversalPriority = ECVF_SetByTemp;
#endif
		const FName TraversalTag(TEXT("DreamFX.TraversalCacheOff"));
	}

	FNiagaraAdapter::FTraversalCacheOffScope::FTraversalCacheOffScope()
	{
		Variable = IConsoleManager::Get().FindConsoleVariable(TEXT("fx.Niagara.EnableTraversalCache"), false);
		if (!Variable) { return; }
		SavedValue = Variable->GetInt();
		if (SavedValue == 0) { return; } // Disabled externally or by an outer scope.
		PriorSetBy = uint32(Variable->GetFlags() & ECVF_SetByMask);
		if (PriorSetBy <= uint32(TraversalPriority))
		{
			Variable->Set(0, TraversalPriority, TraversalTag);
		}
		else
		{
			// An explicit console value outranks temporary overrides. These
			// higher priorities are single-value slots on the supported engines.
			Variable->Set(0, EConsoleVariableFlags(PriorSetBy));
		}
	}

	FNiagaraAdapter::FTraversalCacheOffScope::~FTraversalCacheOffScope()
	{
		if (!Variable || SavedValue == 0) { return; }
		if (PriorSetBy <= uint32(TraversalPriority))
		{
			Variable->Unset(TraversalPriority, TraversalTag);
		}
		else if (Variable->GetInt() == 0 && uint32(Variable->GetFlags() & ECVF_SetByMask) == PriorSetBy)
		{
			Variable->Set(SavedValue, EConsoleVariableFlags(PriorSetBy));
		}
	}

	FNiagaraAdapter::FReadScope::FReadScope(UNiagaraSystem* InSystem)
		: System(InSystem)
	{
		// Nested scopes on one system are harmless and the inner one simply defers to the outer: only
		// the scope that created the context removes it.
		if (System != nullptr && !GSharedContexts.Contains(System))
		{
			checkf(!GWriteScopedSystems.Contains(System),
				TEXT("DreamFX: opening a read scope on a system that already has a write scope open. ")
				TEXT("TNiagaraViewModelManager refuses a second live view model for one system."));

			++GStats.ContextsBuilt;
			GSharedContexts.Add(System, MakeShared<FNiagaraExternalEditContext>(System));
			GReadScopedSystems.Add(System);
			bOwns = true;
		}
	}

	FNiagaraAdapter::FReadScope::~FReadScope()
	{
		if (bOwns)
		{
			GSharedContexts.Remove(System);
			GReadScopedSystems.Remove(System);
		}
	}

	FNiagaraAdapter::FWriteScope::FWriteScope(UNiagaraSystem* InSystem)
		: System(InSystem)
	{
		if (System != nullptr && GWriteScopeEnabled && !GWriteScopedSystems.Contains(System))
		{
			checkf(!GReadScopedSystems.Contains(System),
				TEXT("DreamFX: opening a write scope inside a read scope on the same system. The read ")
				TEXT("scope's view model would go stale at the first structural write."));

			// Only the enabling flag is set here. The epoch's context is built on first use, so a
			// scope that turns out to write nothing costs nothing.
			GWriteScopedSystems.Add(System);
			bOwns = true;
		}
	}

	FNiagaraAdapter::FWriteScope::~FWriteScope()
	{
		if (bOwns)
		{
			GSharedContexts.Remove(System);
			GWriteScopedSystems.Remove(System);
		}
	}

	void FNiagaraAdapter::EndStructuralEpoch(UNiagaraSystem* System)
	{
		// Counting here is what separates the callers who ask for this -- the generator's retry of a
		// refused write, and a switch write when -RebuildOnSwitch restores the old behaviour -- from
		// the Add/Remove operations.
		++GStats.StaticSwitchCalls;

		// Unconditional, unlike the automatic drop above. The caller is asking for a context that
		// reflects a change the engine did not refresh synchronously -- the inline edit conditions
		// that gate other inputs with no schema flag anyone can see. A fresh view model is the only
		// thing that sees them.
		DropSharedContext(System);
	}

	void FNiagaraAdapter::OnStaticSwitchWritten(const FStackAddress& ModuleAddress)
	{
		// A pin default written straight onto the module node tells the live edit context nothing --
		// not that a whole set of sibling inputs just came into existence, nor that others went. The
		// engine's own external write path answered that by refreshing the owning module item, and
		// that is what happens here: the module's stack entry is rebuilt from the graph, so later calls
		// in the epoch read the inputs the switch now reveals.
		//
		// The alternative is dropping the whole context, and that was what this did for as long as
		// switches went by pin: one view model per switch write, 383 of them on NS_Magic_Explosion, each
		// rebuilding every emitter's stacks. Anything that cannot be resolved -- no shared context, a
		// stack the lookup does not address (event handlers, simulation stages), an engine without
		// the external edit API -- still drops it, and -RebuildOnSwitch makes that unconditional.
		UNiagaraSystem* System = ModuleAddress.System;
		if (!GRebuildContextOnSwitch && System != nullptr)
		{
			const TSharedPtr<FNiagaraExternalEditContext>* Shared = GSharedContexts.Find(System);
			UNiagaraStackScriptItemGroup* Group = ResolveContextScriptGroup(
				Shared != nullptr ? Shared->Get() : nullptr, ModuleAddress);
			if (UNiagaraStackModuleItem* Module = Group != nullptr
				? StackLookup::FindModuleItem(*Group, ModuleAddress.ModuleName) : nullptr)
			{
				FOpTimer Timer(TEXT("~module refresh (static switch)"));
				++GStats.StaticSwitchCalls;
				++GStats.StaticSwitchRefreshedInPlace;
				Module->RefreshChildren();
				return;
			}
		}
		EndStructuralEpoch(System);
	}

	void FNiagaraAdapter::SetWriteScopeEnabled(bool bEnabled)
	{
		GWriteScopeEnabled = bEnabled;
	}

	void FNiagaraAdapter::SetRebuildContextOnStructural(bool bEnabled)
	{
		GRebuildContextOnStructural = bEnabled;
	}

	void FNiagaraAdapter::SetRebuildContextOnSwitch(bool bEnabled)
	{
		GRebuildContextOnSwitch = bEnabled;
	}

	void FNiagaraAdapter::SetBatchAddRefresh(bool bEnabled)
	{
		GBatchAddRefresh = bEnabled;
	}

	void FNiagaraAdapter::SetClearStackByGraph(bool bEnabled)
	{
		GClearStackByGraph = bEnabled;
	}

	bool FNiagaraAdapter::IsBatchAddRefreshEnabled()
	{
		return GBatchAddRefresh;
	}

	void FNiagaraAdapter::ResetStats()
	{
		GStats = FAdapterStats();
		GOpSeconds.Reset();
		GOpCounts.Reset();
#if DREAMFX_HAS_NIAGARA_FAST_EDIT
		// The accumulator is part of the MoonEngine addition, so the probe that gates the fast-edit
		// calls has to gate the counters they feed too. Forcing the define off on MoonEngine does not
		// catch this: the declaration is still in the header there, so it compiles either way. Only a
		// build against an engine that genuinely lacks it fails, which is what found this.
		FNiagaraExternalEditStepStats::Reset();
#endif
	}

	void FNiagaraAdapter::ReportOperationTimings()
	{
		if (GOpSeconds.Num() == 0)
		{
			return;
		}

		TArray<TPair<FString, double>> Sorted;
		for (const TPair<FString, double>& Entry : GOpSeconds)
		{
			Sorted.Add(Entry);
		}
		Sorted.Sort([](const TPair<FString, double>& A, const TPair<FString, double>& B)
		{
			return A.Value > B.Value;
		});

		double Total = 0.0;
		for (const TPair<FString, double>& Entry : Sorted)
		{
			Total += Entry.Value;
		}

		UE_LOG(LogDreamFX, Display, TEXT("=== adapter time by operation (%.1f s accounted) ==="), Total);
		for (const TPair<FString, double>& Entry : Sorted)
		{
			const int32 Count = GOpCounts.FindRef(Entry.Key);
			UE_LOG(LogDreamFX, Display, TEXT("  %8.2f s  %5.1f%%  %6d x  %7.2f ms each  %s"),
				Entry.Value,
				Total > 0.0 ? 100.0 * Entry.Value / Total : 0.0,
				Count,
				Count > 0 ? (Entry.Value * 1000.0 / Count) : 0.0,
				*Entry.Key);
		}

		// The engine-side step accumulators (SETINPUT / SETLOCAL / INIT / REFRESHALL) — the
		// breakdown INSIDE the operations above, from the same run.
#if DREAMFX_HAS_NIAGARA_FAST_EDIT
		TArray<FString> EngineSteps;
		FNiagaraExternalEditStepStats::BuildReport(EngineSteps);
		if (EngineSteps.Num() > 0)
		{
			UE_LOG(LogDreamFX, Display, TEXT("=== engine external-edit steps ==="));
			for (const FString& Line : EngineSteps)
			{
				UE_LOG(LogDreamFX, Display, TEXT("  %s"), *Line);
			}
		}
#endif
	}

	FString FNiagaraAdapter::ReportStats()
	{
		return FString::Printf(
			TEXT("adapter: %d view model(s) built, %d structural (%d static switch, %d of them by module refresh, %d refreshed in place) ")
			TEXT("+ %d value call(s), %d epoch boundary(ies), %d stray compile(s) aborted"),
			GStats.ContextsBuilt, GStats.StructuralCalls, GStats.StaticSwitchCalls,
			GStats.StaticSwitchRefreshedInPlace, GStats.RefreshedInPlaceCalls, GStats.ValueCalls, GStats.EpochBoundaries,
			GStats.StrayCompilesAborted);
	}

	bool FNiagaraAdapter::SaveSystem(UNiagaraSystem* System, TArray<FString>& OutErrors)
	{
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot save a null system."));
			return false;
		}

		UPackage* Package = System->GetOutermost();
		Package->MarkPackageDirty();

		const FString FileName = FPackageName::LongPackageNameToFilename(
			Package->GetName(), FPackageName::GetAssetPackageExtension());

		// Every save DreamFX makes of a generated system ends up here -- the build's own, Adopt's, the
		// bridge's -- so this is the one place to say that it is not the author saving. The event it
		// raises is synchronous, inside SavePackage, so the scope covers exactly this call.
		const FPullOnSave::FSelfSaveScope SelfSave;

		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		// FSavePackageArgs::Error defaults to GError, which turns a failed save (a sharing violation when
		// another editor writes the same asset, a read-only file...) into a fatal error that kills the
		// editor. Route it through GWarn so the failure comes back as a build error instead.
		SaveArgs.Error = GWarn;

		if (!UPackage::SavePackage(Package, System, *FileName, SaveArgs))
		{
			OutErrors.Add(FString::Printf(TEXT("SavePackage failed for '%s'."), *FileName));
			return false;
		}
		return true;
	}

	// -------------------------------------------------------------------------------------------
	// Topology reads
	// -------------------------------------------------------------------------------------------

	bool FNiagaraAdapter::GetEmitterNames(UNiagaraSystem* System, TArray<FName>& OutNames, TArray<FString>& OutErrors)
	{
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot read emitters from a null system."));
			return false;
		}

		FEditContext ContextHolder(System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_SystemSummary Summary;
		UNiagaraExternalEditUtilities::GetSystemSummary(System, Summary, Context);

		for (const FNiagaraExt_EmitterSummary& Emitter : Summary.Emitters)
		{
			OutNames.Add(Emitter.EmitterName);
		}
		return Drain(Context, OutErrors);
	}

	namespace
	{
		FParameterDefault::EMode FromNiagaraDefaultMode(ENiagaraDefaultMode Mode)
		{
			switch (Mode)
			{
			case ENiagaraDefaultMode::Value:   return FParameterDefault::EMode::Value;
			case ENiagaraDefaultMode::Binding: return FParameterDefault::EMode::Binding;
			case ENiagaraDefaultMode::Custom:  return FParameterDefault::EMode::Custom;
			default:                           return FParameterDefault::EMode::Fail;
			}
		}

		ENiagaraDefaultMode ToNiagaraDefaultMode(FParameterDefault::EMode Mode)
		{
			switch (Mode)
			{
			case FParameterDefault::EMode::Value:   return ENiagaraDefaultMode::Value;
			case FParameterDefault::EMode::Binding: return ENiagaraDefaultMode::Binding;
			case FParameterDefault::EMode::Custom:  return ENiagaraDefaultMode::Custom;
			default:                                return ENiagaraDefaultMode::FailIfPreviouslyNotSet;
			}
		}
	}

	bool FNiagaraAdapter::ClearScriptStack(const FStackAddress& ScriptAddress, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("ClearScriptStack"));
		if (ScriptAddress.System && !ScriptAddress.EmitterName.IsNone())
		{
			for (FNiagaraEmitterHandle& Handle : ScriptAddress.System->GetEmitterHandles())
			{
				if (Handle.GetName() != ScriptAddress.EmitterName) { continue; }
				FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
				if (Data && Data->GetParent().Emitter)
				{
					// A declared DSL stack replaces the complete inherited block. Stock Niagara's
					// UI deletion guard prohibits removing inherited nodes. Clear against a temporary
					// detached view, then restore BOTH parent records so Niagara can merge subsequent
					// parent edits and recognize these nodes as local removals.
					DropSharedContext(ScriptAddress.System);
					const FVersionedNiagaraEmitter Parent = Data->VersionedParent;
					const FVersionedNiagaraEmitter Snapshot = Data->VersionedParentAtLastMerge;
					const bool bWasEnabled = Handle.GetIsEnabled();
					FGCObjectScopeGuard ParentGuard(Parent.Emitter);
					FGCObjectScopeGuard SnapshotGuard(Snapshot.Emitter);
					Data->VersionedParent = FVersionedNiagaraEmitter();
					Data->VersionedParentAtLastMerge = FVersionedNiagaraEmitter();
					Handle.SetIsEnabled(true, *ScriptAddress.System, false);
					ON_SCOPE_EXIT
					{
						DropSharedContext(ScriptAddress.System);
						Data->VersionedParent = Parent;
						Data->VersionedParentAtLastMerge = Snapshot;
						Handle.SetIsEnabled(bWasEnabled, *ScriptAddress.System, false);
					};
					return ClearScriptStack(ScriptAddress, OutErrors);
				}
				break;
			}
		}

#if DREAMFX_HAS_NIAGARA_FAST_EDIT
		// Same classification as RemoveModule: the engine refreshes the group it emptied before
		// returning, so the context still describes the system accurately.
		FEpochGuard Epoch(ScriptAddress.System, EStructuralKind::RefreshedInPlace);
		FEditContext ContextHolder(ScriptAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		UNiagaraExternalEditUtilities::ClearScriptStack(ToReference(ScriptAddress), Context);
		return Drain(Context, OutErrors);
#else
		// Stock engine: no single-call clear, so remove the modules one at a time. This is the exact
		// cost ClearScriptStack was added to remove -- the engine rebuilds the group after each
		// removal, n times to reach a state that is empty either way -- and it runs on four stacks of
		// every emitter of every asset. Correct, just slower.
		//
		// Back to front, because removing by name shifts nothing but removing by position would.
		//
		// Unless the whole stack goes in one cut first. Emptying a stack removes every node between
		// its input node and its output node -- the module calls and everything feeding their inputs,
		// the same nodes RemoveModuleFromStack's per-module traversal reaches -- and links the two ends
		// back together, then refreshes the group once. RemoveModuleFromStack and GetOrderedModuleNodes
		// are not exported; the walk below is GetEmitterInputNodeForStackNode's.
		{
			FEpochGuard Epoch(ScriptAddress.System, EStructuralKind::RefreshedInPlace);
			FEditContext ContextHolder(ScriptAddress.System);
			UNiagaraStackScriptItemGroup* Group = ResolveContextScriptGroup(&ContextHolder.Get(), ScriptAddress);
			UNiagaraNodeOutput* OutputNode = GClearStackByGraph && Group != nullptr ? Group->GetScriptOutputNode() : nullptr;
			if (OutputNode != nullptr)
			{
				if (ClearStackGraph(*OutputNode))
				{
					ScriptAddress.System->Modify();
					Group->RefreshChildren();
					FPropertyChangedEvent PropertyChangedEvent(nullptr, EPropertyChangeType::ValueSet);
					ScriptAddress.System->PostEditChangeProperty(PropertyChangedEvent);
					return true;
				}
			}
		}

		FScriptStackInfo Info;
		if (!GetScriptStackInfo(ScriptAddress, Info, OutErrors))
		{
			return false;
		}

		bool bOk = true;
		for (int32 Index = Info.Modules.Num() - 1; Index >= 0; --Index)
		{
			bOk &= RemoveModule(ScriptAddress.WithModule(Info.Modules[Index].ModuleName), OutErrors);
		}
		return bOk;
#endif
	}

	namespace
	{
		/** Defined further down, next to the other graph lookups. */
		UNiagaraGraph* GraphForAddress(const FStackAddress& Address);

		bool ReadGraphParameterDefaults(const UNiagaraGraph* Graph, TArray<FParameterDefault>& OutDefaults,
			TArray<FString>& OutErrors, bool bIncludeFail)
		{
			if (Graph == nullptr)
			{
				OutErrors.Add(TEXT("Emitter has no parameter graph, so its parameter defaults cannot be read."));
				return false;
			}
			for (const auto& Entry : Graph->GetAllMetaData())
			{
				const UNiagaraScriptVariable* Variable = Entry.Value;
				if (Variable == nullptr || (!bIncludeFail && Variable->DefaultMode == ENiagaraDefaultMode::FailIfPreviouslyNotSet))
				{
					continue;
				}
				FParameterDefault& Default = OutDefaults.AddDefaulted_GetRef();
				Default.Variable = Variable->Variable;
				Default.Mode = FromNiagaraDefaultMode(Variable->DefaultMode);
				Default.Binding = Variable->DefaultBinding.GetName();
				if (Default.Mode == FParameterDefault::EMode::Value)
				{
					FNiagaraExt_VariableValue Value;
					Value.Set(Default.Variable.GetType(), Variable->GetDefaultValueVariant());
					FromVariableValue(Value, Default.Value);
				}
			}
			return true;
		}
	}

	bool FNiagaraAdapter::GetParameterDefaults(const UNiagaraEmitter* Emitter, const FGuid& Version,
		TArray<FParameterDefault>& OutDefaults, TArray<FString>& OutErrors, bool bIncludeFail)
	{
		const FVersionedNiagaraEmitterData* Data = Emitter ? Emitter->GetEmitterData(Version) : nullptr;
		const UNiagaraScriptSource* Source = Data ? Cast<UNiagaraScriptSource>(Data->GraphSource) : nullptr;
		return ReadGraphParameterDefaults(Source ? Source->NodeGraph.Get() : nullptr, OutDefaults, OutErrors, bIncludeFail);
	}

	bool FNiagaraAdapter::GetParameterDefaults(const FStackAddress& EmitterAddress,
		TArray<FParameterDefault>& OutDefaults, TArray<FString>& OutErrors, bool bIncludeFail)
	{
		FOpTimer OpTimer(TEXT("read: GetParameterDefaults"));

#if !DREAMFX_HAS_NIAGARA_FAST_EDIT
		// Script-variable metadata is public even on stock engines. Read without creating a view
		// model or refreshing the graph: native inheritance needs the untouched parent defaults
		// before child link writes change their modes.
		return ReadGraphParameterDefaults(GraphForAddress(EmitterAddress), OutDefaults, OutErrors, bIncludeFail);
#else
		FEditContext ContextHolder(EmitterAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();

		TArray<FNiagaraExt_ParameterDefault> Defaults;
		UNiagaraExternalEditUtilities::GetEmitterParameterDefaults(ToReference(EmitterAddress), Defaults, Context);

		for (const FNiagaraExt_ParameterDefault& Entry : Defaults)
		{
			FParameterDefault& Out = OutDefaults.AddDefaulted_GetRef();
			Out.Variable = FNiagaraVariableBase(Entry.Variable.Type, Entry.Variable.Name);
			Out.Mode = FromNiagaraDefaultMode(Entry.Mode);
			Out.Binding = Entry.Binding;
			if (Out.Mode == FParameterDefault::EMode::Value)
			{
				FromVariableValue(Entry.Value, Out.Value);
			}
		}
		// The fast external reader deliberately omits Fail for export. Native snapshots retain
		// those modes too: a new child link must not silently make a required prior write optional.
		if (bIncludeFail)
		{
			if (const UNiagaraGraph* Graph = GraphForAddress(EmitterAddress))
			{
				for (const auto& Entry : Graph->GetAllMetaData())
				{
					const UNiagaraScriptVariable* Variable = Entry.Value;
					if (Variable != nullptr && Variable->DefaultMode == ENiagaraDefaultMode::FailIfPreviouslyNotSet)
					{
						FParameterDefault& Default = OutDefaults.AddDefaulted_GetRef();
						Default.Variable = Variable->Variable;
						Default.Mode = FParameterDefault::EMode::Fail;
					}
				}
			}
		}
		return Drain(Context, OutErrors);
#endif
	}

	bool FNiagaraAdapter::SetParameterDefault(const FStackAddress& EmitterAddress,
		const FParameterDefault& Default, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("SetParameterDefault"));

#if !DREAMFX_HAS_NIAGARA_FAST_EDIT
		// Stock engine: written straight onto the graph's script variable.
		//
		// This used to be a no-op, on the grounds that UNiagaraGraph::AddParameter is the way in and
		// carries no export macro here. AddParameter is the way to *create* a parameter; it is not
		// the way to reach one that exists. And by the time defaults are written the parameter does
		// exist -- a link write is what creates it, which is the whole reason the generator writes
		// defaults after the stacks. GetScriptVariable is exported, and DefaultMode, DefaultBinding
		// and SetDefaultValueData are all public on what it returns.
		UNiagaraGraph* Graph = GraphForAddress(EmitterAddress);
		if (Graph == nullptr)
		{
			return true;
		}

		UNiagaraScriptVariable* ScriptVariable = Graph->GetScriptVariable(Default.Variable.GetName());
		if (ScriptVariable == nullptr)
		{
			// Nothing created the parameter, so nothing reads it either. Still not an error: a source
			// whose reads are all of stock attributes legitimately reaches here.
			return true;
		}

		ScriptVariable->Modify();
		ScriptVariable->DefaultMode = ToNiagaraDefaultMode(Default.Mode);

		if (Default.Mode == FParameterDefault::EMode::Binding)
		{
			ScriptVariable->DefaultBinding.SetName(Default.Binding);
		}
		else if (Default.Mode == FParameterDefault::EMode::Value
			&& Default.Value.Mode == EInputValueMode::Literal
			&& Default.Value.LiteralBytes.Num() == Default.Variable.GetType().GetSize())
		{
			ScriptVariable->SetDefaultValueData(Default.Value.LiteralBytes.GetData());
		}

		Graph->NotifyGraphChanged();
		return true;
#else
		// Structural: this creates the graph parameter when it is not there, and changes which pins
		// the map-get node carries. Nothing in the engine refreshes for it, so the epoch ends.
		FEpochGuard Epoch(EmitterAddress.System);
		FEditContext ContextHolder(EmitterAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();

		FNiagaraExt_ParameterDefault Entry;
		Entry.Variable.Name = Default.Variable.GetName();
		Entry.Variable.Type = Default.Variable.GetType();
		Entry.Mode = ToNiagaraDefaultMode(Default.Mode);
		Entry.Binding = Default.Binding;
		if (Default.Mode == FParameterDefault::EMode::Value && Default.Value.IsSet()
			&& !ToVariableValue(Default.Value, Default.Variable.GetType(), Entry.Value, OutErrors))
		{
			return false;
		}

		UNiagaraExternalEditUtilities::SetEmitterParameterDefault(ToReference(EmitterAddress), Entry, Context);
		return Drain(Context, OutErrors);
#endif
	}

	bool FNiagaraAdapter::SetParameterDefaults(const FStackAddress& EmitterAddress,
		TArrayView<const FParameterDefault> Defaults, TArray<FString>& OutErrors)
	{
		if (Defaults.IsEmpty())
		{
			return true;
		}

#if !DREAMFX_HAS_NIAGARA_FAST_EDIT
		// Same graph write as the single version, once per entry. No context and no epoch: these
		// address the emitter's graph rather than an item in its stack, so there is no view model to
		// invalidate.
		bool bWroteAny = false;
		for (const FParameterDefault& Default : Defaults)
		{
			TArray<FString> EntryErrors;
			if (SetParameterDefault(EmitterAddress, Default, EntryErrors))
			{
				bWroteAny = true;
			}
			else
			{
				OutErrors.Append(EntryErrors);
			}
		}
		if (bWroteAny)
		{
			if (UNiagaraGraph* Graph = GraphForAddress(EmitterAddress))
			{
				Graph->NotifyGraphChanged();
			}
		}
		return OutErrors.IsEmpty();
#else

		FOpTimer OpTimer(TEXT("SetParameterDefaults"));

		// One epoch and one context for the whole batch. Each write is still structural, but none of
		// these read the stack -- they address the emitter's graph, not an item in it -- so a view
		// model left stale between two of them describes nothing either of them looks at. The caller
		// writes one of these per parameter its links touched, which on a 24-emitter system is several
		// hundred, and paying a context rebuild for each was most of the cost of having them at all.
		FEpochGuard Epoch(EmitterAddress.System);
		FEditContext ContextHolder(EmitterAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		const FNiagaraExt_StackItemReference Reference = ToReference(EmitterAddress);

		bool bOk = true;
		for (const FParameterDefault& Default : Defaults)
		{
			FNiagaraExt_ParameterDefault Entry;
			Entry.Variable.Name = Default.Variable.GetName();
			Entry.Variable.Type = Default.Variable.GetType();
			Entry.Mode = ToNiagaraDefaultMode(Default.Mode);
			Entry.Binding = Default.Binding;
			if (Default.Mode == FParameterDefault::EMode::Value && Default.Value.IsSet()
				&& !ToVariableValue(Default.Value, Default.Variable.GetType(), Entry.Value, OutErrors))
			{
				bOk = false;
				continue;
			}

			UNiagaraExternalEditUtilities::SetEmitterParameterDefault(Reference, Entry, Context);
		}

		return Drain(Context, OutErrors) && bOk;
#endif
	}

	bool FNiagaraAdapter::CleanUpStaleParameters(const FStackAddress& EmitterAddress, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("CleanUpStaleParameters"));

#if !DREAMFX_HAS_NIAGARA_FAST_EDIT
		// Stock engine: hygiene only. What survives is a rapid-iteration parameter for a module the
		// rebuilt stack no longer has -- it costs a little memory and shows up in the editor's
		// parameter list, and it does not change what the system simulates.
		return true;
#else
		// Structural: it removes parameters from the scripts the stack view models describe, so a
		// context built before it no longer matches what is there.
		FEpochGuard Epoch(EmitterAddress.System);
		FEditContext ContextHolder(EmitterAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		UNiagaraExternalEditUtilities::CleanUpStaleEmitterParameters(ToReference(EmitterAddress), Context);
		return Drain(Context, OutErrors);
#endif
	}

	bool FNiagaraAdapter::GetEmitterInfo(const FStackAddress& EmitterAddress, FEmitterInfo& OutInfo, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("read: GetEmitterInfo"));
		FEditContext ContextHolder(EmitterAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_EmitterTopology Topology;
		UNiagaraExternalEditUtilities::GetEmitterTopology(ToReference(EmitterAddress), Topology, Context);

		OutInfo.Name = Topology.EmitterName;
		OutInfo.bEnabled = Topology.bEnabled;

		const FNiagaraExt_ScriptStackTopology* Stacks[] =
		{
			&Topology.EmitterSpawnScript, &Topology.EmitterUpdateScript,
			&Topology.ParticleSpawnScript, &Topology.ParticleUpdateScript,
		};

		for (const FNiagaraExt_ScriptStackTopology* Stack : Stacks)
		{
			FScriptStackInfo StackInfo;
			StackInfo.ScriptName = Stack->ScriptName;
			for (const FNiagaraExt_ModuleTopology& Module : Stack->Modules)
			{
				FModuleInfo ModuleInfo;
				ModuleInfo.ModuleName = Module.ModuleName;
				ModuleInfo.bEnabled = Module.Enabled;
				ModuleInfo.Script = Module.ModuleScript;
				ModuleInfo.bIsSetParameters = Module.bIsSetParametersModule;
				for (const FNiagaraExt_StackInputTopology& Input : Module.Inputs)
				{
					FInputInfo InputInfo;
					InputInfo.Name = Input.Name;
					InputInfo.Type = Input.Type;
					InputInfo.bVisible = Input.bIsVisible;
					InputInfo.bEditable = Input.bIsEditable;
					InputInfo.bDynamic = Input.bIsDynamic;
					InputInfo.bStaticSwitch = Input.bIsStaticSwitch;
					ModuleInfo.Inputs.Add(MoveTemp(InputInfo));
				}
				StackInfo.Modules.Add(MoveTemp(ModuleInfo));
			}
			OutInfo.Stacks.Add(MoveTemp(StackInfo));
		}

		for (const FNiagaraExt_RendererRef& Renderer : Topology.Renderers)
		{
			FRendererInfo RendererInfo;
			RendererInfo.Index = Renderer.RendererIndex;
			RendererInfo.Class = Renderer.RendererClass.Get();
			OutInfo.Renderers.Add(RendererInfo);
		}

		return Drain(Context, OutErrors);
	}

	bool FNiagaraAdapter::GetScriptStackInfo(const FStackAddress& ScriptAddress, FScriptStackInfo& OutInfo, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("read: GetScriptStackInfo"));
		FEditContext ContextHolder(ScriptAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_ScriptStackTopology Topology;
		UNiagaraExternalEditUtilities::GetScriptStackTopology(ToReference(ScriptAddress), Topology, Context);

		OutInfo.ScriptName = Topology.ScriptName;
		for (const FNiagaraExt_ModuleTopology& Module : Topology.Modules)
		{
			FModuleInfo ModuleInfo;
			ModuleInfo.ModuleName = Module.ModuleName;
			ModuleInfo.bEnabled = Module.Enabled;
			ModuleInfo.Script = Module.ModuleScript;
			ModuleInfo.bIsSetParameters = Module.bIsSetParametersModule;
			for (const FNiagaraExt_StackInputTopology& Input : Module.Inputs)
			{
				FInputInfo InputInfo;
				InputInfo.Name = Input.Name;
				InputInfo.Type = Input.Type;
				InputInfo.bVisible = Input.bIsVisible;
				InputInfo.bEditable = Input.bIsEditable;
				InputInfo.bDynamic = Input.bIsDynamic;
				InputInfo.bStaticSwitch = Input.bIsStaticSwitch;
				ModuleInfo.Inputs.Add(MoveTemp(InputInfo));
			}
			OutInfo.Modules.Add(MoveTemp(ModuleInfo));
		}

		return Drain(Context, OutErrors);
	}

	bool FNiagaraAdapter::GetModuleInfo(const FStackAddress& ModuleAddress, FModuleInfo& OutInfo, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("read: GetModuleInfo"));
		FEditContext ContextHolder(ModuleAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_ModuleTopology Topology;
		UNiagaraExternalEditUtilities::GetModuleTopology(ToReference(ModuleAddress), Topology, Context);

		OutInfo.ModuleName = Topology.ModuleName;
		OutInfo.bEnabled = Topology.Enabled;
		OutInfo.Script = Topology.ModuleScript;
		OutInfo.bIsSetParameters = Topology.bIsSetParametersModule;
		for (const FNiagaraExt_StackInputTopology& Input : Topology.Inputs)
		{
			FInputInfo InputInfo;
			InputInfo.Name = Input.Name;
			InputInfo.Type = Input.Type;
			InputInfo.bVisible = Input.bIsVisible;
			InputInfo.bEditable = Input.bIsEditable;
			InputInfo.bDynamic = Input.bIsDynamic;
			InputInfo.bStaticSwitch = Input.bIsStaticSwitch;
			OutInfo.Inputs.Add(MoveTemp(InputInfo));
		}

		return Drain(Context, OutErrors);
	}

	bool FNiagaraAdapter::GetUserVariables(UNiagaraSystem* System, TArray<FUserVariableInfo>& OutVariables, TArray<FString>& OutErrors)
	{
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot read user variables from a null system."));
			return false;
		}

		FEditContext ContextHolder(System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_UserVariables Variables;
		UNiagaraExternalEditUtilities::GetUserVariables(System, Variables, Context);

		for (const FNiagaraExt_UserVariable& Variable : Variables.UserVariables)
		{
			FUserVariableInfo Info;
			// Names come back namespace-qualified ("User.SparkCount") even though the write took a
			// bare name. Callers must compare on the qualified form.
			Info.Name = Variable.Name;
			Info.Type = Variable.Type;
			Info.Description = Variable.Description.ToString();
			FromVariableValue(Variable.DefaultValue, Info.DefaultValue);
			OutVariables.Add(MoveTemp(Info));
		}

		return Drain(Context, OutErrors);
	}

	// -------------------------------------------------------------------------------------------
	// Structural writes
	// -------------------------------------------------------------------------------------------

	bool FNiagaraAdapter::AddUserVariable(UNiagaraSystem* System, FName Name, const FNiagaraTypeDefinition& Type,
		const FString& Description, const FInputValue& DefaultValue, TArray<FString>& OutErrors)
	{
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot add a user variable to a null system."));
			return false;
		}

		FEpochGuard Epoch(System);
		FEditContext ContextHolder(System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();

		FNiagaraExt_UserVariable Variable;
		Variable.Name = Name;
		Variable.Type = Type;
		Variable.Description = FText::FromString(Description);

		if (DefaultValue.IsSet() && !ToVariableValue(DefaultValue, Type, Variable.DefaultValue, OutErrors))
		{
			return false;
		}

#if UE_VERSION_OLDER_THAN(5, 9, 0)
		UNiagaraExternalEditUtilities::AddUserVariable(System, Variable, Context);
		if (!Drain(Context, OutErrors))
		{
			return false;
		}
#else
		// UE 5.9's AddUserVariable returns an error instead of silently skipping when no default
		// value is supplied (e.g., bare DI<DynamicMesh> parameters). Let those fall through to
		// Exposed.AddParameter below, which initializes data interfaces directly.
		if (DefaultValue.IsSet())
		{
			UNiagaraExternalEditUtilities::AddUserVariable(System, Variable, Context);
			if (!Drain(Context, OutErrors))
			{
				return false;
			}
		}
#endif

		// Stock 5.8.1's AddUserVariable returns without adding anything when the declaration
		// carries no default value: the parameter, its type and its description silently dropped
		// (the Moon engine patches a synthetic default in; an installed build cannot be patched).
		// A bare `DI<T>` or description-only declaration is still a parameter, so when the engine
		// call left no entry behind, add it through the store's own public path: plain data
		// zero-fills, and bInitialize allocates a data interface instance against the store's
		// owner -- the very instance SetUserDataInterfaceProperties then writes into. Presence is
		// probed under both spellings because the exposed store is a user-redirection store:
		// callers hand it the bare name, the physical entry carries the `User.` prefix.
		FNiagaraParameterStore& Exposed = System->GetExposedParameters();
		const FNiagaraVariableBase Bare(Type, Name);
		const FNiagaraVariableBase Prefixed(Type, FName(*FString::Printf(TEXT("User.%s"), *Name.ToString())));
		if (Exposed.IndexOf(Bare) == INDEX_NONE && Exposed.IndexOf(Prefixed) == INDEX_NONE)
		{
			System->Modify();
			FNiagaraVariable Added(Type, Name);
			if (!Exposed.AddParameter(Added, /*bInitialize=*/true, /*bTriggerRebind=*/true))
			{
				OutErrors.Add(FString::Printf(
					TEXT("User parameter '%s' was refused by the engine's add path and by the parameter store."),
					*Name.ToString()));
				return false;
			}
			if (!Description.IsEmpty())
			{
				if (UNiagaraScriptVariable* ScriptVariable =
					FNiagaraEditorUtilities::UserParameters::GetScriptVariableForUserParameter(Added, *System))
				{
					ScriptVariable->Modify();
					ScriptVariable->Metadata.Description = FText::FromString(Description);
				}
			}
			FPropertyChangedEvent PropertyChangedEvent(nullptr, EPropertyChangeType::ValueSet);
			System->PostEditChangeProperty(PropertyChangedEvent);
		}
		return true;
	}

	bool FNiagaraAdapter::SetUserVariableOrganization(UNiagaraSystem* System,
		const TArray<FUserVariablePlacement>& Placements, TArray<FString>& OutErrors)
	{
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot organize user variables on a null system."));
			return false;
		}

		// Resolve every placement to its script variable before mutating anything, so one
		// dangling name fails the whole call and leaves the previous arrangement untouched.
		struct FResolvedPlacement
		{
			UNiagaraScriptVariable* Variable = nullptr;
			FString GroupPath;
			int32 SortPriority = 0;
			int32 PlanIndex = 0;
			int32 GroupOrdinal = 0;
		};
		TArray<FResolvedPlacement> Resolved;
		Resolved.Reserve(Placements.Num());

		for (int32 Index = 0; Index < Placements.Num(); ++Index)
		{
			const FUserVariablePlacement& Placement = Placements[Index];
			const FNiagaraVariable Variable(Placement.Type, Placement.Name);
			UNiagaraScriptVariable* ScriptVariable =
				FNiagaraEditorUtilities::UserParameters::GetScriptVariableForUserParameter(Variable, *System);
			if (ScriptVariable == nullptr)
			{
				OutErrors.Add(FString::Printf(TEXT("User parameter '%s' has no script variable to organize."),
					*Placement.Name.ToString()));
				return false;
			}
			Resolved.Add({ScriptVariable, Placement.GroupPath, Placement.SortPriority, Index});
		}

		// Two-level order, kept separate on purpose: groups come in plan first-appearance order,
		// and members come after their group's own members, ordered by SortPriority with plan
		// order breaking ties. Sorting group and member order in one composite key lets a member's
		// SortPriority compete with another group's placement, which scrambles the tree.
		TMap<FString, int32> GroupOrdinals;
		for (FResolvedPlacement& Placement : Resolved)
		{
			Placement.GroupOrdinal = GroupOrdinals.FindOrAdd(Placement.GroupPath, GroupOrdinals.Num());
		}
		Resolved.StableSort([](const FResolvedPlacement& Left, const FResolvedPlacement& Right)
		{
			if (Left.GroupOrdinal != Right.GroupOrdinal)
			{
				return Left.GroupOrdinal < Right.GroupOrdinal;
			}
			return Left.SortPriority < Right.SortPriority;
		});

		UNiagaraSystemEditorData* EditorData = Cast<UNiagaraSystemEditorData>(System->GetEditorData());
		if (EditorData == nullptr)
		{
			OutErrors.Add(TEXT("The system has no editor data to hold a user parameter hierarchy."));
			return false;
		}

		UHierarchyRoot* Root = EditorData->UserParameterHierarchy;
		if (Root == nullptr)
		{
			Root = NewObject<UHierarchyRoot>(EditorData, TEXT("UserParameterHierarchy"));
			EditorData->UserParameterHierarchy = Root;
		}

		EditorData->Modify();
		Root->Modify();
		// The plan is the whole truth about organization, so the tree rebuilds from scratch:
		// hand-made arrangement in the editor does not survive a rebuild, exactly like every
		// other property the source owns.
		Root->EmptyAllData();

		// UNiagaraHierarchyUserParameter carries no exported API in stock 5.8 -- its Initialize
		// and StaticClass are module-private -- so the leaf node is built through reflection:
		// look the class up, new it against the root, write its one UPROPERTY reference, and set
		// the guid identity the panel maps back to the variable. Exactly what the engine's own
		// Initialize does.
		UClass* UserParameterItemType = FindFirstObjectSafe<UClass>(TEXT("NiagaraHierarchyUserParameter"));
		const FObjectProperty* ReferenceProperty = UserParameterItemType
			? CastField<FObjectProperty>(UserParameterItemType->FindPropertyByName(TEXT("UserParameterScriptVariable")))
			: nullptr;
		if (UserParameterItemType == nullptr || ReferenceProperty == nullptr)
		{
			OutErrors.Add(TEXT("The engine exposes no UNiagaraHierarchyUserParameter class or its UserParameterScriptVariable property; user parameter groups cannot be written."));
			return false;
		}

		auto MakeParameterItem = [&Root, UserParameterItemType, ReferenceProperty](
			UNiagaraScriptVariable* ScriptVariable) -> UHierarchyElement*
		{
			UHierarchyItem* Item = NewObject<UHierarchyItem>(Root, UserParameterItemType, NAME_None);
			// Container form: Item is the owning object, not the property's memory address --
			// the plain SetObjectPropertyValue would overwrite the object header.
			ReferenceProperty->SetObjectPropertyValue_InContainer(Item, ScriptVariable);
			Item->SetIdentity(FHierarchyElementIdentity({ScriptVariable->Metadata.GetVariableGuid()}, {}));
			return Item;
		};

		auto FindOrCreateCategory = [&Root](UHierarchyElement* Parent, const FString& Segment) -> UHierarchyElement*
		{
			const FHierarchyElementIdentity Identity(TArray<FGuid>(), {FName(*Segment)});
			if (UHierarchyElement* Existing = Parent->FindChildWithIdentity(Identity))
			{
				return Existing;
			}
			UHierarchyCategory* Category = NewObject<UHierarchyCategory>(Root);
			Category->SetCategoryName(FName(*Segment));
			Category->SetIdentity(Identity);
			Parent->GetChildrenMutable().Add(Category);
			return Category;
		};

		for (const FResolvedPlacement& Placement : Resolved)
		{
			UHierarchyElement* Parent = Root;
			if (!Placement.GroupPath.IsEmpty())
			{
				// Nested groups compose with '|', so a single Group("A|B") attribute and a
				// Group("A") { Group("B") { ... } } nesting land in the same tree shape.
				TArray<FString> Segments;
				Placement.GroupPath.ParseIntoArray(Segments, TEXT("|"));
				for (FString& Segment : Segments)
				{
					Parent = FindOrCreateCategory(Parent, Segment);
				}
			}

			Parent->GetChildrenMutable().Add(MakeParameterItem(Placement.Variable));
		}

		return true;
	}

	bool FNiagaraAdapter::SetUserDataInterfaceProperties(UNiagaraSystem* System, FName Name,
		const FNiagaraTypeDefinition& Type, const FString& PropertiesJson, TArray<FString>& OutErrors)
	{
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot configure a user data interface on a null system."));
			return false;
		}
		if (PropertiesJson.IsEmpty())
		{
			return true;
		}

		FEpochGuard Epoch(System);

		FNiagaraParameterStore& UserParameters = System->GetExposedParameters();
		const FNiagaraVariable Parameter(Type, FName(*FString::Printf(TEXT("User.%s"), *Name.ToString())));
		UNiagaraDataInterface* Instance = UserParameters.GetDataInterface(Parameter);
		if (Instance == nullptr)
		{
			OutErrors.Add(FString::Printf(
				TEXT("User parameter '%s' has no data interface instance to configure -- it was not added, or was added as a different type."),
				*Parameter.GetName().ToString()));
			return false;
		}

		System->Modify();
		Instance->Modify();

		// NormalizeObjectReferences for the reason its own comment gives: 5.8.1 swapped the property
		// importer for one that rejects the `{"refPath": ...}` spelling the exporter still emits, and
		// one bad reference fails the whole blob rather than the one property.
		if (!UNiagaraExternalEditUtilities::GetPropertyProvider().SetObjectProperties(
			Instance, NormalizeObjectReferences(PropertiesJson)))
		{
			OutErrors.Add(FString::Printf(
				TEXT("Failed to apply the declared configuration to user data interface '%s' (%s)."),
				*Parameter.GetName().ToString(), *Instance->GetClass()->GetName()));
			return false;
		}

		// The store caches interface state for the runtime; without this the asset holds the new
		// configuration and the running system keeps the old one.
		UserParameters.OnInterfaceChange();
		return true;
	}

	bool FNiagaraAdapter::RemoveUserVariable(UNiagaraSystem* System, FName Name, const FNiagaraTypeDefinition& Type,
		TArray<FString>& OutErrors)
	{
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot remove a user variable from a null system."));
			return false;
		}

		FEpochGuard Epoch(System);
		FEditContext ContextHolder(System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_Variable Variable;
		Variable.Name = Name;
		Variable.Type = Type;
		UNiagaraExternalEditUtilities::RemoveUserVariable(System, Variable, Context);
		return Drain(Context, OutErrors);
	}

	bool FNiagaraAdapter::ReorderEmitters(UNiagaraSystem* System, const TArray<FName>& Order, TArray<FString>& OutErrors)
	{
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot reorder the emitters of a null system."));
			return false;
		}
		TArray<FNiagaraEmitterHandle>& Handles = System->GetEmitterHandles();
		TArray<int32> NewOrder;
		NewOrder.Reserve(Handles.Num());
		TArray<bool> Taken;
		Taken.Init(false, Handles.Num());
		for (const FName Name : Order)
		{
			const int32 Index = Handles.IndexOfByPredicate(
				[Name](const FNiagaraEmitterHandle& Handle) { return Handle.GetName() == Name; });
			if (Index != INDEX_NONE && !Taken[Index])
			{
				NewOrder.Add(Index);
				Taken[Index] = true;
			}
		}
		for (int32 Index = 0; Index < Handles.Num(); ++Index)
		{
			if (!Taken[Index])
			{
				NewOrder.Add(Index);
			}
		}
		bool bChanged = false;
		for (int32 Index = 0; Index < NewOrder.Num(); ++Index)
		{
			bChanged |= NewOrder[Index] != Index;
		}
		if (!bChanged)
		{
			return false;
		}

		// A view model built over the old order indexes handles by position, so it cannot outlive the move.
		DropSharedContext(System);
		FEpochGuard Epoch(System);
		System->Modify();
		TArray<FNiagaraEmitterHandle> Ordered;
		Ordered.Reserve(Handles.Num());
		for (const int32 Index : NewOrder)
		{
			Ordered.Add(Handles[Index]);
		}
		Handles = MoveTemp(Ordered);
		System->InvalidateCachedData();
		System->MarkPackageDirty();
		return true;
	}

	bool FNiagaraAdapter::AddEmitter(UNiagaraSystem* System, FName EmitterName, TArray<FString>& OutErrors)
	{
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot add an emitter to a null system."));
			return false;
		}

		// AddEmitter rejects a null template ("template emitter is null"), so there is no
		// create-from-nothing path. InitializeEmitter is the engine's own answer: it builds the four
		// script stacks. bAddDefaultModulesAndRenderers stays false so the DSL remains the sole
		// description of what the emitter contains.
		UNiagaraEmitter* Template = NewObject<UNiagaraEmitter>(
			GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UNiagaraEmitter::StaticClass(),
				TEXT("DreamFXTemplateEmitter")), RF_Transactional);
		UNiagaraEmitterFactoryNew::InitializeEmitter(Template, /*bAddDefaultModulesAndRenderers=*/false);

		if (!AddEmitterFromTemplate(System, Template, EmitterName, OutErrors))
		{
			return false;
		}

		// The factory's versioning bookkeeping leaves VersionedParent carrying a version guid with no
		// parent emitter -- state that reads as "inherits from something unnameable". A from-scratch
		// emitter inherits from nothing, and saying so exactly is what lets an asset-level comparison
		// treat parentage as data instead of as noise to normalise away.
		for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
		{
			if (Handle.GetName() == EmitterName)
			{
				if (FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData())
				{
					Data->RemoveParent();
				}
				break;
			}
		}
		return true;
	}

	bool FNiagaraAdapter::ResetEmitterFromParent(UNiagaraSystem* System, FName EmitterName,
		UNiagaraEmitter* Parent, const FGuid& ParentVersion, TArray<FString>& OutErrors)
	{
		if (!System || (Parent && (!Parent->bIsInheritable || !Parent->FindVersionData(ParentVersion))))
		{
			OutErrors.Add(TEXT("Cannot reset an emitter: invalid system or parent version."));
			return false;
		}
		// A view model created for the old instance must not outlive the replacement.
		DropSharedContext(System);
		FEpochGuard Epoch(System);
		System->Modify();
		const FName ObjectName = MakeUniqueObjectName(System, UNiagaraEmitter::StaticClass(), EmitterName);
		UNiagaraEmitter* Template = Parent;
		if (!Parent)
		{
			Template = NewObject<UNiagaraEmitter>(GetTransientPackage(), NAME_None, RF_Transactional);
			UNiagaraEmitterFactoryNew::InitializeEmitter(Template, false);
		}
		// Duplicate even a blank template, like Niagara's AddEmitterHandle. PostDuplicate
		// initializes runtime/stat state that InitializeEmitter alone does not populate.
		UNiagaraEmitter* Instance = UNiagaraEmitter::CreateWithParentAndOwner(
			FVersionedNiagaraEmitter(Template, Parent ? ParentVersion : Template->GetExposedVersion().VersionGuid),
			System, ObjectName, ~(RF_Public | RF_Standalone));
		if (!Parent) { Instance->GetLatestEmitterData()->RemoveParent(); }
		Instance->SetUniqueEmitterName(EmitterName.ToString());
		const FVersionedNiagaraEmitter Versioned(Instance, Instance->GetExposedVersion().VersionGuid);
		FNiagaraEmitterHandle* Existing = System->GetEmitterHandles().FindByPredicate(
			[EmitterName](const FNiagaraEmitterHandle& Handle) { return Handle.GetName() == EmitterName; });
		if (Existing)
		{
#if UE_VERSION_OLDER_THAN(5, 7, 0)
			Existing->GetInstance() = Versioned;
#else
			Existing->SetInstance(Versioned);
#endif
			Existing->SetEmitterMode(*System, ENiagaraEmitterMode::Standard);
			Existing->SetIsEnabled(true, *System, false);
		}
		else
		{
			FNiagaraEmitterHandle Handle(Versioned);
			System->AddEmitterHandleDirect(Handle);
		}
		System->InvalidateCachedData();
		System->MarkPackageDirty();
		return true;
	}

	bool FNiagaraAdapter::AddEmitterFromTemplate(UNiagaraSystem* System, UNiagaraEmitter* Template,
		FName EmitterName, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("AddEmitter"));
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot add an emitter to a null system."));
			return false;
		}
		if (Template == nullptr)
		{
			OutErrors.Add(TEXT("Cannot add an emitter from a null template."));
			return false;
		}

		// UNiagaraExternalEditUtilities::AddEmitter ends with SystemViewModel->RefreshAll().
		FEpochGuard Epoch(System, EStructuralKind::RefreshedInPlace);
		FEditContext ContextHolder(System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_EmitterTopology Topology;
		UNiagaraExternalEditUtilities::AddEmitter(Template, EmitterName, Topology, Context);

		if (!Drain(Context, OutErrors))
		{
			return false;
		}

		if (Topology.EmitterName != EmitterName)
		{
			// Niagara uniquifies clashing names. Silently accepting a renamed emitter would break R4's
			// stable-key rule and orphan every rapid iteration parameter, so this is fatal.
			OutErrors.Add(FString::Printf(
				TEXT("Emitter '%s' was renamed to '%s' by the system (name collision). Emitter names are stable keys and must be unique."),
				*EmitterName.ToString(), *Topology.EmitterName.ToString()));
			return false;
		}
		return true;
	}

	bool FNiagaraAdapter::RemoveEmitter(const FStackAddress& EmitterAddress, TArray<FString>& OutErrors)
	{
		FEpochGuard Epoch(EmitterAddress.System);
		FEditContext ContextHolder(EmitterAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();

		// A handle view model keeps a raw pointer into the system's emitter handle array. Removing an
		// emitter shrinks that array, and the engine's refresh afterwards retires the view model that
		// was last in line by asking it for its stack view model -- which, on an engine that defers
		// that stack until it is asked for, builds it then, from a handle that is no longer there:
		// delegates bound into destroyed memory, and a heap that is corrupt by the time anything else
		// touches it (long-lived process only; a fresh one tends to get away with it).
		//
		// Asking for that stack now, while its handle is alive, makes the later ask a plain lookup. The
		// context's own view model is not reachable from here, so the ask is a read of the last
		// emitter's first script, which resolves the stack the same way. A no-op where the stack is
		// built eagerly, and the read's errors are discarded: it is not the operation being reported.
		if (EmitterAddress.System != nullptr)
		{
			const TArray<FNiagaraEmitterHandle>& Handles = EmitterAddress.System->GetEmitterHandles();
			const bool bHasEmitter = Handles.ContainsByPredicate([&EmitterAddress](const FNiagaraEmitterHandle& Handle)
				{
					return Handle.GetName() == EmitterAddress.EmitterName;
				});
			if (bHasEmitter)
			{
				FNiagaraExt_ScriptStackTopology Resolved;
				UNiagaraExternalEditUtilities::GetScriptStackTopology(
					ToReference(FStackAddress(EmitterAddress.System).WithEmitter(Handles.Last().GetName()).WithScript(TEXT("EmitterSpawnScript"))),
					Resolved, Context);
				Context.Errors.Reset();
			}
		}

		UNiagaraExternalEditUtilities::RemoveEmitter(ToReference(EmitterAddress), Context);
		return Drain(Context, OutErrors);
	}

	bool FNiagaraAdapter::RenameEmitter(UNiagaraSystem* System, FName OldName, FName NewName, TArray<FString>& OutErrors)
	{
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot rename an emitter on a null system."));
			return false;
		}

		TArray<FString> Existing;
		FNiagaraEmitterHandle* Target = nullptr;
		for (FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
		{
			Existing.Add(Handle.GetName().ToString());
			if (Handle.GetName() == OldName)
			{
				Target = &Handle;
			}
			else if (Handle.GetName() == NewName)
			{
				OutErrors.Add(FString::Printf(
					TEXT("'%s' already has an emitter named '%s'. Emitter names are stable keys and must be unique."),
					*System->GetName(), *NewName.ToString()));
				return false;
			}
		}

		if (Target == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("'%s' has no emitter named '%s'. It has: %s"),
				*System->GetName(), *OldName.ToString(), *FString::Join(Existing, TEXT(", "))));
			return false;
		}

		// An emitter name is the key every stack address is written in terms of, so a rename ages every
		// cached entry even though nothing here goes through an edit context.
		FEpochGuard Epoch(System);

		System->Modify();
		Target->SetName(NewName, *System);

		if (Target->GetName() != NewName)
		{
			OutErrors.Add(FString::Printf(TEXT("Rename produced '%s' instead of '%s'."),
				*Target->GetName().ToString(), *NewName.ToString()));
			return false;
		}
		return true;
	}

	bool FNiagaraAdapter::AddModule(const FStackAddress& StackAddress, UNiagaraScript* ModuleAsset,
		FName& OutModuleName, TArray<FString>& OutErrors, bool bDeferStackRefresh)
	{
		FOpTimer OpTimer(TEXT("AddModule"));
		if (ModuleAsset == nullptr)
		{
			OutErrors.Add(TEXT("Cannot add a null module asset."));
			return false;
		}

		// UNiagaraExternalEditUtilities::AddModule calls ScriptItem->RefreshChildren() -- unless the
		// caller deferred that to a batch-closing RefreshScriptStack.
		FEpochGuard Epoch(StackAddress.System, EStructuralKind::RefreshedInPlace);
		FEditContext ContextHolder(StackAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_ModuleTopology Topology;

		// Only the name is read below, and filling the rest walks every input on the module to build
		// a topology nobody looks at -- 18 of this call's 62 ms. The generator learns a module's
		// inputs from the schema, not from what it just added.
#if DREAMFX_HAS_NIAGARA_FAST_EDIT
		UNiagaraExternalEditUtilities::AddModule(ToReference(StackAddress), ModuleAsset, Topology, Context,
			UNiagaraExternalEditUtilities::EModuleTopologyDetail::HeaderOnly, bDeferStackRefresh);
#else
		// Stock engine: the API has no deferred add, so a deferred one is MoonEngine's done here -- the
		// node goes into the graph and nothing else happens: no group refresh, no PostEditChangeProperty
		// (whose RefreshAll rebuilds every emitter's stack view models), no topology walk. The batch's
		// closing RefreshScriptStack pays the refresh and the broadcast once. An insert after a named
		// module, or a stack the lookup cannot resolve, takes the API's per-add path as before.
		if (bDeferStackRefresh && StackAddress.ModuleName.IsNone())
		{
			UNiagaraStackScriptItemGroup* Group = ResolveContextScriptGroup(&Context, StackAddress);
			if (UNiagaraNodeOutput* OutputNode = Group != nullptr ? Group->GetScriptOutputNode() : nullptr)
			{
				const FScopedTransaction Transaction(NSLOCTEXT("DreamFX", "AddModule", "DreamFX Add Module"));
				StackAddress.System->Modify();
				const FVersionedNiagaraScriptData* Latest = ModuleAsset->GetLatestScriptData();
				UNiagaraNodeFunctionCall* AddedNode = FNiagaraStackGraphUtilities::AddScriptModuleToStack(
					ModuleAsset, *OutputNode, INDEX_NONE, FString(), Latest != nullptr ? Latest->Version.VersionGuid : FGuid());
				if (AddedNode == nullptr)
				{
					OutErrors.Add(FString::Printf(TEXT("The stack refused module '%s'."), *ModuleAsset->GetName()));
					return false;
				}
				OutModuleName = FName(*AddedNode->GetFunctionName());
				return true;
			}
		}
		UNiagaraExternalEditUtilities::AddModule(ToReference(StackAddress), ModuleAsset, Topology, Context);
#endif

		OutModuleName = Topology.ModuleName;
		if (!Drain(Context, OutErrors))
		{
			return false;
		}
		if (OutModuleName == NAME_None)
		{
			OutErrors.Add(FString::Printf(TEXT("AddModule returned no module name for '%s'."), *ModuleAsset->GetName()));
			return false;
		}
		return true;
	}

	bool FNiagaraAdapter::RefreshScriptStack(const FStackAddress& StackAddress, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("RefreshScriptStack"));

#if !DREAMFX_HAS_NIAGARA_FAST_EDIT
		// Stock engine: what MoonEngine's RefreshScriptStack does, on exported members -- the group's
		// children rebuilt from the graph, then the one PostEditChangeProperty the deferred adds
		// skipped. If the stack does not resolve, its adds took the API's path and refreshed themselves.
		FEpochGuard Epoch(StackAddress.System, EStructuralKind::RefreshedInPlace);
		FEditContext ContextHolder(StackAddress.System);
		if (UNiagaraStackScriptItemGroup* Group = ResolveContextScriptGroup(&ContextHolder.Get(), StackAddress))
		{
			Group->RefreshChildren();
			FPropertyChangedEvent PropertyChangedEvent(nullptr, EPropertyChangeType::ValueSet);
			StackAddress.System->PostEditChangeProperty(PropertyChangedEvent);
		}
		return true;
#else
		// The refresh IS the in-place refresh a batch of deferred adds owes: after it the shared
		// context describes the stack again, so the epoch survives.
		FEpochGuard Epoch(StackAddress.System, EStructuralKind::RefreshedInPlace);
		FEditContext ContextHolder(StackAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		UNiagaraExternalEditUtilities::RefreshScriptStack(ToReference(StackAddress), Context);
		return Drain(Context, OutErrors);
#endif
	}

	bool FNiagaraAdapter::RemoveModule(const FStackAddress& ModuleAddress, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("RemoveModule"));

		// UNiagaraExternalEditUtilities::RemoveModule calls RefreshChildren() on the script it removed from.
		FEpochGuard Epoch(ModuleAddress.System, EStructuralKind::RefreshedInPlace);
		FEditContext ContextHolder(ModuleAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		UNiagaraExternalEditUtilities::RemoveModule(ToReference(ModuleAddress), Context);
		return Drain(Context, OutErrors);
	}

	bool FNiagaraAdapter::SetModuleEnabled(const FStackAddress& ModuleAddress, bool bEnabled, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("SetModuleEnabled"));

		// What the engine does is UNiagaraStackModuleItem::SetIsEnabledInternal: the node's enabled
		// state, the item's own flag, and a request for a deferred full refresh -- which a commandlet
		// never runs, so the context used to be dropped. The module's own refresh covers what that
		// request is for; a module the context has not seen yet needs nothing.
		UNiagaraStackModuleItem* Item = nullptr;
		const EModuleInContext Where = FindModuleInSharedContext(ModuleAddress, Item);

		bool bOk = false;
		{
			FEditContext ContextHolder(ModuleAddress.System);
			FNiagaraExternalEditContext& Context = ContextHolder.Get();
			UNiagaraExternalEditUtilities::SetModuleEnabled(ToReference(ModuleAddress), bEnabled, Context);
			bOk = Drain(Context, OutErrors);
		}

		if (Where == EModuleInContext::Present)
		{
			Item->RefreshChildren();
			EndEpoch(ModuleAddress.System, EStructuralKind::RefreshedInPlace);
		}
		else if (Where == EModuleInContext::Pending)
		{
			EndEpoch(ModuleAddress.System, EStructuralKind::RefreshedInPlace);
		}
		else
		{
			EndEpoch(ModuleAddress.System);
		}
		return bOk;
	}

	bool FNiagaraAdapter::AddSetParametersModule(const FStackAddress& StackAddress,
		const TArray<TTuple<FName, FNiagaraTypeDefinition, FInputValue>>& Entries,
		FName& OutModuleName, TArray<FString>& OutErrors, bool bDeferStackRefresh)
	{
		FOpTimer OpTimer(TEXT("AddSetParametersModule"));
		TArray<FNiagaraExt_SetParameterEntry> Parameters;
		Parameters.Reserve(Entries.Num());

		for (const TTuple<FName, FNiagaraTypeDefinition, FInputValue>& Entry : Entries)
		{
			FNiagaraExt_SetParameterEntry Parameter;
			Parameter.Variable.Name = Entry.Get<0>();
			Parameter.Variable.Type = Entry.Get<1>();

			const FInputValue& Value = Entry.Get<2>();
			// Non-literal entry values (dynamic input, HLSL, linked) cannot ride along on the create
			// call -- FNiagaraExt_SetParameterEntry only carries a plain variable value. The module is
			// created with a placeholder and the real value is written afterwards through SetInput,
			// which addresses the entry as an input on the Set Parameters module.
			if (Value.Mode == EInputValueMode::Literal || Value.Mode == EInputValueMode::Enum)
			{
				if (!ToVariableValue(Value, Entry.Get<1>(), Parameter.DefaultValue, OutErrors))
				{
					return false;
				}
			}

			Parameters.Add(MoveTemp(Parameter));
		}

		// UNiagaraExternalEditUtilities::AddSetParametersModule calls ScriptItem->RefreshChildren()
		// -- unless the caller deferred that to a batch-closing RefreshScriptStack.
		FEpochGuard Epoch(StackAddress.System, EStructuralKind::RefreshedInPlace);
		FEditContext ContextHolder(StackAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_ModuleTopology Topology;

		// Same as AddModule above: the name is all that is read.
#if DREAMFX_HAS_NIAGARA_FAST_EDIT
		UNiagaraExternalEditUtilities::AddSetParametersModule(ToReference(StackAddress), Parameters, Topology, Context,
			UNiagaraExternalEditUtilities::EModuleTopologyDetail::HeaderOnly, bDeferStackRefresh);
#else
		UNiagaraExternalEditUtilities::AddSetParametersModule(ToReference(StackAddress), Parameters, Topology, Context);
#endif

		OutModuleName = Topology.ModuleName;
		if (!Drain(Context, OutErrors))
		{
			return false;
		}
		if (OutModuleName == NAME_None)
		{
			OutErrors.Add(TEXT("AddSetParametersModule returned no module name."));
			return false;
		}

		// The value went in as bytes, but the engine stores it as a pin default *string*, and every
		// encoder it has for a float-bearing type rounds. Put the precision back, on the pins where
		// it was actually lost -- most values spell the same either way, and those never reach the
		// graph at all.
		RepairSetParameterPrecision(StackAddress.WithModule(OutModuleName), Entries);
		return true;
	}

	/**
	 * Rewrites the pin defaults AddSetParametersModule just wrote, for the entries whose value does
	 * not survive the engine's spelling of it. Best effort by design: a value that cannot be located
	 * keeps the engine's own string, which is what would have been there anyway, so there is nothing
	 * to fail and nothing to report.
	 */
	void FNiagaraAdapter::RepairSetParameterPrecision(const FStackAddress& ModuleAddress,
		const TArray<TTuple<FName, FNiagaraTypeDefinition, FInputValue>>& Entries)
	{
		const UEdGraphSchema_Niagara* Schema = GetDefault<UEdGraphSchema_Niagara>();
		if (Schema == nullptr)
		{
			return;
		}

		UNiagaraNodeFunctionCall* Node = nullptr; // resolved on the first entry that needs it
		for (const TTuple<FName, FNiagaraTypeDefinition, FInputValue>& Entry : Entries)
		{
			const FNiagaraTypeDefinition& Type = Entry.Get<1>();
			const FInputValue& Value = Entry.Get<2>();
			if (PinDefaultFloatCount(Type) == 0 || Value.Mode != EInputValueMode::Literal)
			{
				continue;
			}

			// What the engine wrote, reproduced rather than read back: the pin lookup is the expensive
			// half, and this tells us whether it is needed at all.
			FNiagaraVariable LocalValue(Type, NAME_None);
			LocalValue.AllocateData();
			if (Value.LiteralBytes.Num() != LocalValue.GetSizeInBytes())
			{
				continue;
			}
			LocalValue.SetData(Value.LiteralBytes.GetData());

			FString EngineDefault;
			FString Respelled;
			if (!Schema->TryGetPinDefaultValueFromNiagaraVariable(LocalValue, EngineDefault)
				|| !RespellPinDefaultLossless(Type, Value, EngineDefault, Respelled))
			{
				continue;
			}

			if (Node == nullptr)
			{
				Node = FindModuleNode(ModuleAddress);
				if (Node == nullptr)
				{
					return;
				}
			}

			// Same two homes as a static input write: the entry is an input on the assignment node,
			// and an assignment node is a function call node, so the same one call finds or builds it.
			const FNiagaraParameterHandle AliasedHandle(FName(*Node->GetFunctionName()), Entry.Get<0>());
			UEdGraphPin& OverridePin = FNiagaraStackGraphUtilities::GetOrCreateStackFunctionInputOverridePin(
				*Node, AliasedHandle, Type, FGuid(), FGuid());

			OverridePin.Modify();
			OverridePin.DefaultValue = Respelled;
			if (UNiagaraNode* OwningNode = Cast<UNiagaraNode>(OverridePin.GetOwningNode()))
			{
				OwningNode->MarkNodeRequiresSynchronization(TEXT("DreamFX pin default precision"),
					/*bRaiseGraphNeedsRecompile=*/true);
			}
		}
	}

	bool FNiagaraAdapter::AddRenderer(const FStackAddress& EmitterAddress, UClass* RendererClass,
		int32& OutRendererIndex, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("AddRenderer"));
		if (RendererClass == nullptr)
		{
			OutErrors.Add(TEXT("Cannot add a renderer with no class."));
			return false;
		}

		FEpochGuard Epoch(EmitterAddress.System);
		FEditContext ContextHolder(EmitterAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_RendererRef Ref;
		UNiagaraExternalEditUtilities::AddRenderer(ToReference(EmitterAddress), RendererClass, Ref, Context);

		OutRendererIndex = Ref.RendererIndex;
		if (!Drain(Context, OutErrors))
		{
			return false;
		}
		if (OutRendererIndex == INDEX_NONE)
		{
			OutErrors.Add(FString::Printf(TEXT("AddRenderer returned no index for '%s'."), *RendererClass->GetName()));
			return false;
		}
		return true;
	}

	bool FNiagaraAdapter::RemoveRenderer(const FStackAddress& RendererAddress, TArray<FString>& OutErrors)
	{
		FEpochGuard Epoch(RendererAddress.System);
		FEditContext ContextHolder(RendererAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		UNiagaraExternalEditUtilities::RemoveRenderer(ToReference(RendererAddress), Context);
		return Drain(Context, OutErrors);
	}

	// -------------------------------------------------------------------------------------------
	// Value writes
	// -------------------------------------------------------------------------------------------

	bool FNiagaraAdapter::SetInput(const FStackAddress& InputAddress, const FInputValue& Value, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("SetInput"));

		// Invariant guard: a linked value for a static switch must never
		// reach the API rail. SetLinkedParameterValue calls RemoveOverridePin unconditionally, the
		// override-pin finder returns the switch pin on the function call node before it looks
		// anywhere else, and the CastChecked on that pin's owner is an appError -- the process dies,
		// nothing is reported. Routing sends these through the pin path; if a caller gets here
		// anyway, refuse with words instead of forwarding. A legal source file must never be able
		// to kill the editor.
		if (Value.Mode == EInputValueMode::Linked && InputAddress.InputNameStack.Num() == 1)
		{
			if (UNiagaraNodeFunctionCall* GuardNode = FindModuleNode(InputAddress))
			{
				if (UNiagaraGraph* GuardGraph = GuardNode->GetCalledGraph())
				{
					const FName GuardInputName = InputAddress.InputNameStack[0];
					for (const FNiagaraVariable& SwitchVariable : GuardGraph->FindStaticSwitchInputs())
					{
						if (SwitchVariable.GetName().IsEqual(GuardInputName))
						{
							OutErrors.Add(FString::Printf(
								TEXT("'%s' is a static switch of '%s' and was handed a linked value on the API rail. That path terminates the process; the pin route must carry it. This is an internal routing error."),
								*GuardInputName.ToString(), *InputAddress.ModuleName.ToString()));
							return false;
						}
					}
				}
			}
		}

		FNiagaraExt_StackInputValue StackValue;
		if (!ToStackInputValue(Value, StackValue, OutErrors))
		{
			return false;
		}

		// The classification the write scope turns on. A dynamic input or a data interface is written
		// by creating a node, which gives the input children a later write may address, so it ends the
		// epoch. A literal, enum, link or HLSL expression lands on an entry that already exists and
		// leaves the shape of the stack alone -- and those are the overwhelming majority, which is
		// what makes the sharing worth having.
		//
		// A static switch is the case this cannot see: it changes which *other* inputs are visible,
		// and only the caller knows from the module schema that an input is one. The generator calls
		// EndStructuralEpoch for it.
		//
		// Inline edit conditions are the case nobody can see from the schema -- `UseLoopDelay` on
		// EmitterState is a plain NiagaraBool with no flag of any kind, yet writing it is what reveals
		// `DelayFirstLoopOnly` below it, and sharing across that write got the next one refused as
		// "hidden by static-switch / conditional logic". Ending the epoch after every bool write does
		// fix that, and was tried: it also collapsed the sharing this scope exists for, because most
		// bools gate nothing. Measured on NS_LevelUp_Descend_Root, 2789 input writes still built 2188
		// contexts -- a 22% share rate, for a mechanism whose whole point is not rebuilding.
		//
		// The generator's retry pass covers it instead, and covers it better: a write refused for any
		// reason is retried once the module's other inputs have landed, against a deliberately fresh
		// context. So the common case shares, and the rare gated case pays for one rebuild at the end
		// rather than every bool paying up front.
		// The two structural modes are not equally structural, which is why they are split here rather
		// than tested with one ||:
		//
		//   * a dynamic input is written by UNiagaraStackFunctionInput::SetDynamicInput, which ends in
		//     RefreshChildren() -- the sub-inputs a later write addresses exist by the time this
		//     returns, so the context is still accurate;
		//   * a data interface is written by SetDataInterfaceValueExternal, which edits a *placeholder*
		//     owned by the system view model's FNiagaraPlaceholderDataInterfaceManager. That manager
		//     caches one placeholder per (emitter, function call, input) and syncs it to the override
		//     pin from its OnChanged handler. Keeping it alive across a whole build was tried, and
		//     produced a system whose data channel reads compiled to a single namespace entry.
		const bool bStructural = Value.Mode == EInputValueMode::DynamicInput
			|| Value.Mode == EInputValueMode::DataInterface;

		bool bResult = false;
		{
			FEditContext ContextHolder(InputAddress.System);
			FNiagaraExternalEditContext& Context = ContextHolder.Get();
			UNiagaraExternalEditUtilities::SetStackInputData(ToReference(InputAddress), StackValue, Context);
			bResult = Drain(Context, OutErrors);
		}

		// After the holder is gone, so the context is not destroyed while it still points at one.
		if (bStructural)
		{
			EndEpoch(InputAddress.System, Value.Mode == EInputValueMode::DynamicInput
				? EStructuralKind::RefreshedInPlace
				: EStructuralKind::Unrefreshed);
		}
		else
		{
			++GStats.ValueCalls;
		}
		return bResult;
	}

	namespace
	{
		/**
		 * The stacks ResetInputs can reach: the two system stacks and the four main emitter stacks.
		 *
		 * Anything else sharing a usage with another stack -- an event handler, a simulation stage --
		 * would resolve to whichever came first, because the walk keys on usage and not on usage id.
		 * Refusing them by name is the honest answer; the caller rebuilds that stack instead.
		 */
		bool IsMainStackUsage(ENiagaraScriptUsage Usage)
		{
			switch (Usage)
			{
			case ENiagaraScriptUsage::SystemSpawnScript:
			case ENiagaraScriptUsage::SystemUpdateScript:
			case ENiagaraScriptUsage::EmitterSpawnScript:
			case ENiagaraScriptUsage::EmitterUpdateScript:
			case ENiagaraScriptUsage::ParticleSpawnScript:
			case ENiagaraScriptUsage::ParticleUpdateScript:
				return true;
			default:
				return false;
			}
		}

		/** An input address in the words an error needs: where it points, outermost first. */
		FString DescribeInputAddress(const FStackAddress& Address)
		{
			FString Path = Address.EmitterName.IsNone()
				? FString(TEXT("system"))
				: FString::Printf(TEXT("emitter '%s'"), *Address.EmitterName.ToString());
			Path += FString::Printf(TEXT(" %s module '%s'"), *Address.ScriptName.ToString(),
				*Address.ModuleName.ToString());
			for (int32 Index = 0; Index < Address.InputNameStack.Num(); ++Index)
			{
				Path += FString::Printf(TEXT("%s'%s'"), Index == 0 ? TEXT(" input ") : TEXT(" > "),
					*Address.InputNameStack[Index].ToString());
			}
			return Path;
		}

		/**
		 * Whether a name is an inline edit condition on this module: a bool the stack draws as the
		 * checkbox beside the input it gates, which has no stack input of its own to reset.
		 */
		bool IsInlineEditCondition(UNiagaraStackEntry& ModuleItem, FName InputName)
		{
			TArray<UNiagaraStackFunctionInput*> Inputs;
			StackLookup::CollectInputs(&ModuleItem, Inputs);
			for (UNiagaraStackFunctionInput* Input : Inputs)
			{
				if (!Input->GetShowEditConditionInline())
				{
					continue;
				}
				const TOptional<FNiagaraVariable> Variable = Input->GetEditConditionVariable();
				if (Variable.IsSet() && Variable->GetName() == InputName)
				{
					return true;
				}
			}
			return false;
		}

		/**
		 * The stack input an address names, against a live view model.
		 *
		 * This is FNiagaraExt_StackItemReference::GetInput written out, because on the stock 5.8 install
		 * neither it nor the external edit context's view model is exported: name 0 resolves against the
		 * module's flattened inputs, and each name after it drills into the chain of the dynamic input
		 * the previous one found.
		 *
		 * @param OutModule  the module item the input belongs to, for the caller's containment walk
		 * @param OutWhy     the reason, when this returns null
		 */
		UNiagaraStackFunctionInput* ResolveStackInput(FNiagaraSystemViewModel& ViewModel,
			const FStackAddress& Address, UNiagaraStackModuleItem*& OutModule, FString& OutWhy)
		{
			OutModule = nullptr;
			if (Address.ScriptName.IsNone() || Address.ModuleName.IsNone() || Address.InputNameStack.IsEmpty())
			{
				OutWhy = TEXT("the address needs a script name, a module name and at least one input name");
				return nullptr;
			}

			ENiagaraScriptUsage Usage;
			if (!StackLookup::ScriptUsageFromName(Address.ScriptName, Usage))
			{
				OutWhy = FString::Printf(TEXT("'%s' is not a script usage"), *Address.ScriptName.ToString());
				return nullptr;
			}
			if (!IsMainStackUsage(Usage))
			{
				OutWhy = FString::Printf(
					TEXT("not supported for this stack: '%s' is not one of the two system stacks or the four main emitter stacks"),
					*Address.ScriptName.ToString());
				return nullptr;
			}

			if (StackLookup::GetStackRoot(ViewModel, Address.EmitterName) == nullptr)
			{
				OutWhy = Address.EmitterName.IsNone()
					? FString(TEXT("the system has no stack to search"))
					: FString::Printf(TEXT("emitter '%s' was not found"), *Address.EmitterName.ToString());
				return nullptr;
			}

			UNiagaraStackScriptItemGroup* Group = StackLookup::FindScriptGroup(ViewModel, Address.EmitterName, Usage);
			if (Group == nullptr)
			{
				OutWhy = FString::Printf(TEXT("%s has no %s stack"),
					Address.EmitterName.IsNone() ? TEXT("the system") : *FString::Printf(TEXT("emitter '%s'"), *Address.EmitterName.ToString()),
					*Address.ScriptName.ToString());
				return nullptr;
			}

			UNiagaraStackModuleItem* Module = StackLookup::FindModuleItem(*Group, Address.ModuleName);
			if (Module == nullptr)
			{
				OutWhy = FString::Printf(TEXT("module '%s' was not found in that stack"), *Address.ModuleName.ToString());
				return nullptr;
			}

			UNiagaraStackEntry* SearchRoot = Module;
			UNiagaraStackFunctionInput* Found = nullptr;
			for (int32 Index = 0; Index < Address.InputNameStack.Num(); ++Index)
			{
				if (Index > 0 && Found->GetValueMode() != UNiagaraStackFunctionInput::EValueMode::Dynamic)
				{
					OutWhy = FString::Printf(TEXT("input '%s' is not a dynamic input, so it exposes no chain to reach '%s' through"),
						*Address.InputNameStack[Index - 1].ToString(), *Address.InputNameStack[Index].ToString());
					return nullptr;
				}

				Found = StackLookup::FindInputByName(SearchRoot, Address.InputNameStack[Index]);
				if (Found == nullptr)
				{
					OutWhy = Index == 0 && Address.InputNameStack.Num() == 1
						&& IsInlineEditCondition(*Module, Address.InputNameStack[0])
						? FString::Printf(TEXT("'%s' is an inline edit condition, which has no stack input of its own to reset"),
							*Address.InputNameStack[0].ToString())
						: FString::Printf(TEXT("input '%s' was not found"), *Address.InputNameStack[Index].ToString());
					return nullptr;
				}
				SearchRoot = Found;
			}

			OutModule = Module;
			return Found;
		}

		/**
		 * The names of the module inputs hanging off a static switch.
		 *
		 * Read before the switch is reset, while they are the inputs the current branch shows. Inputs of a
		 * dynamic input inside the branch are left out: they belong to that dynamic input's node and go with it.
		 */
		void CollectRevealedInputNames(UNiagaraStackFunctionInput& Switch, UNiagaraStackModuleItem& Module,
			TArray<FName>& OutNames)
		{
			TArray<UNiagaraStackFunctionInput*> Revealed;
			StackLookup::CollectDescendants<UNiagaraStackFunctionInput>(&Switch, Revealed, /*bStopAtT=*/false);
			for (const UNiagaraStackFunctionInput* Child : Revealed)
			{
				if (&Child->GetInputFunctionCallNode() == &Module.GetModuleNode())
				{
					OutNames.AddUnique(Child->GetInputParameterHandle().GetName());
				}
			}
		}

		/**
		 * Removes the rapid iteration constants of captured inputs the module no longer shows.
		 *
		 * Resetting a static switch hides the inputs it had revealed -- the entries stay in the stack, flagged
		 * hidden -- and the engine leaves their constants in the scripts; the reset arrow does the same. A
		 * freshly added module never materialised constants for inputs its switches hide, so an incremental
		 * build that kept them would differ from a full one in state nothing reads.
		 *
		 * The engine's own stale-constant cleanup is not exported, so this matches the constants by the name
		 * they carry, `Constants.<emitter>.<module>.<input>` (the system scripts leave the emitter out). A
		 * constant is removed only when both its module and its input name match, which keeps a change to
		 * that spelling from deleting anything it should not: the worst it can do is leave a constant behind.
		 * It looks in every script of the owner rather than working out which one a usage maps to.
		 */
		void DropVanishedConstants(UNiagaraSystem& System, FName EmitterName, UNiagaraStackModuleItem& Module,
			TArrayView<const FName> Captured)
		{
			TArray<UNiagaraStackFunctionInput*> Remaining;
			StackLookup::CollectInputs(&Module, Remaining);
			TSet<FName> Vanished(Captured);
			for (const UNiagaraStackFunctionInput* Input : Remaining)
			{
				if (!Input->GetIsHidden())
				{
					Vanished.Remove(Input->GetInputParameterHandle().GetName());
				}
			}
			if (Vanished.IsEmpty())
			{
				return;
			}

			TArray<UNiagaraScript*> Scripts;
			if (EmitterName.IsNone())
			{
				Scripts.Add(System.GetSystemSpawnScript());
				Scripts.Add(System.GetSystemUpdateScript());
			}
			else
			{
				for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
				{
					if (Handle.GetName() == EmitterName && Handle.GetEmitterData() != nullptr)
					{
						Handle.GetEmitterData()->GetScripts(Scripts, /*bCompilableOnly=*/false);
					}
				}
			}

			const FString FunctionName = Module.GetModuleNode().GetFunctionName();
			const int32 ModuleSegment = EmitterName.IsNone() ? 1 : 2;
			for (UNiagaraScript* Script : Scripts)
			{
				if (Script == nullptr)
				{
					continue;
				}

				TArray<FNiagaraVariableBase> Stale;
				for (const FNiagaraVariableWithOffset& Constant : Script->RapidIterationParameters.ReadParameterVariables())
				{
					TArray<FString> Segments;
					Constant.GetName().ToString().ParseIntoArray(Segments, TEXT("."));
					if (Segments.Num() > ModuleSegment + 1 && Segments[0] == TEXT("Constants") && Segments[ModuleSegment] == FunctionName)
					{
						const FString InputName = FString::Join(
							TArrayView<FString>(Segments).Slice(ModuleSegment + 1, Segments.Num() - ModuleSegment - 1), TEXT("."));
						if (Vanished.Contains(FName(*InputName)))
						{
							Stale.Add(Constant);
						}
					}
				}

				for (const FNiagaraVariableBase& Constant : Stale)
				{
					Script->Modify();
					Script->RapidIterationParameters.RemoveParameter(Constant);
				}
			}
		}

		/**
		 * How deep every input under an entry sits, counting the inputs that contain it.
		 *
		 * Unlike the flat lookup this walks through dynamic inputs too, so the chain inputs of a dynamic
		 * input come out deeper than the dynamic input, and the inputs a static switch reveals deeper than
		 * the switch. That is the order a reset batch has to run in.
		 */
		void MapInputDepths(UNiagaraStackEntry& Entry, int32 Depth, TMap<const UNiagaraStackFunctionInput*, int32>& OutDepths)
		{
			TArray<UNiagaraStackEntry*> Children;
			Entry.GetUnfilteredChildren(Children);
			for (UNiagaraStackEntry* Child : Children)
			{
				if (const UNiagaraStackFunctionInput* Input = Cast<UNiagaraStackFunctionInput>(Child))
				{
					OutDepths.Add(Input, Depth + 1);
					MapInputDepths(*Child, Depth + 1, OutDepths);
				}
				else
				{
					MapInputDepths(*Child, Depth, OutDepths);
				}
			}
		}
	}

	bool FNiagaraAdapter::ResetInputs(UNiagaraSystem* System, TArrayView<const FStackAddress> InputAddresses,
		TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("ResetInputs"));
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot reset inputs on a null system."));
			return false;
		}
		if (InputAddresses.IsEmpty())
		{
			return true;
		}

		// A reset is a write, and the read scope's view model would be left describing the old graph.
		// Building a second one beside it is the very thing the scopes exist to avoid.
		if (GReadScopedSystems.Contains(System))
		{
			OutErrors.Add(TEXT("Cannot reset inputs while a read scope is open on the system: a reset writes."));
			return false;
		}

		bool bAddressesBelong = true;
		for (const FStackAddress& Address : InputAddresses)
		{
			if (Address.System != nullptr && Address.System != System)
			{
				OutErrors.Add(FString::Printf(TEXT("Cannot reset an input of module '%s': the address belongs to a different system."),
					*Address.ModuleName.ToString()));
				bAddressesBelong = false;
			}
		}
		if (!bAddressesBelong)
		{
			return false;
		}

		// The reset changes the graph behind whatever context a write scope is keeping, so the epoch ends
		// when this call does. The context goes now as well, before the view model below exists: the
		// engine tolerates two view models on one system, but the scope's would be left holding a stack
		// that this call is about to change underneath it.
		FEpochGuard Epoch(System);
		DropSharedContext(System);

		++GStats.ContextsBuilt;
		TSharedPtr<FNiagaraSystemViewModel> ViewModel;
		{
			HoldCompileDebt(System);
			FOpTimer Timer(TEXT("~context build (view model)"));
			ViewModel = StackLookup::CreateSystemViewModel(*System);
		}

		// Resolve everything first. A bad address then costs nothing but its error, and the resolution
		// is also where the containment depth comes from: one walk per module, however many of its
		// inputs are named.
		struct FPlannedReset
		{
			int32 AddressIndex = INDEX_NONE;
			int32 Depth = 0;
		};
		TArray<FPlannedReset> Plan;
		TMap<const UNiagaraStackModuleItem*, TMap<const UNiagaraStackFunctionInput*, int32>> DepthsByModule;
		bool bAllResolved = true;
		for (int32 AddressIndex = 0; AddressIndex < InputAddresses.Num(); ++AddressIndex)
		{
			const FStackAddress& Address = InputAddresses[AddressIndex];
			UNiagaraStackModuleItem* Module = nullptr;
			FString Why;
			const UNiagaraStackFunctionInput* Input = ResolveStackInput(*ViewModel, Address, Module, Why);
			if (Input == nullptr)
			{
				OutErrors.Add(FString::Printf(TEXT("Cannot reset %s: %s."), *DescribeInputAddress(Address), *Why));
				bAllResolved = false;
				continue;
			}

			TMap<const UNiagaraStackFunctionInput*, int32>* Depths = DepthsByModule.Find(Module);
			if (Depths == nullptr)
			{
				Depths = &DepthsByModule.Add(Module);
				MapInputDepths(*Module, 0, *Depths);
			}
			Plan.Add({ AddressIndex, Depths->FindRef(Input) });
		}
		if (!bAllResolved)
		{
			return false;
		}

		Plan.StableSort([](const FPlannedReset& Left, const FPlannedReset& Right) { return Left.Depth > Right.Depth; });

		bool bSucceeded = true;
		for (const FPlannedReset& Step : Plan)
		{
			const FStackAddress& Address = InputAddresses[Step.AddressIndex];

			// Again, against the stack as the resets so far left it: an entry one of them removed has to
			// come back as an error here rather than as a pointer into a refreshed hierarchy.
			UNiagaraStackModuleItem* Module = nullptr;
			FString Why;
			UNiagaraStackFunctionInput* Input = ResolveStackInput(*ViewModel, Address, Module, Why);
			if (Input == nullptr)
			{
				OutErrors.Add(FString::Printf(TEXT("Cannot reset %s: an earlier reset in this batch changed the stack and it no longer resolves (%s)."),
					*DescribeInputAddress(Address), *Why));
				bSucceeded = false;
				continue;
			}

			// The engine's CanReset compares an object-asset input's nodes with == where every other
			// mode compares with !=, in 5.6 and 5.8 alike, so the answer is inverted and neither yes nor
			// no says whether the value is overridden.
			if (Input->GetValueMode() == UNiagaraStackFunctionInput::EValueMode::ObjectAsset)
			{
				OutErrors.Add(FString::Printf(TEXT("Cannot reset %s: it holds an object asset, and the engine's CanReset cannot tell whether one is overridden."),
					*DescribeInputAddress(Address)));
				bSucceeded = false;
				continue;
			}

			if (!Input->CanReset())
			{
				// Already at its default, or a module that declares none. The engine does not tell the two
				// apart and leaves such an input alone itself.
				continue;
			}

			// A switch hides what it had revealed, so those inputs are noted while they are still shown.
			TArray<FName> RevealedNames;
			const bool bIsSwitch = Input->IsStaticParameter();
			if (bIsSwitch)
			{
				CollectRevealedInputNames(*Input, *Module, RevealedNames);
			}

			Input->Reset();

			if (bIsSwitch)
			{
				// The engine refreshes what a switch gates on a tick that a commandlet never runs, so the
				// module is refreshed here: the entries the switch gated are hidden or gone, and the later
				// resolutions in this batch see the shape the module now has.
				Module->RefreshChildren();
				DropVanishedConstants(*System, Address.EmitterName, *Module, RevealedNames);
			}

			// Read back through a fresh resolution: a refresh may have replaced the entry itself.
			Input = ResolveStackInput(*ViewModel, Address, Module, Why);
			if (Input == nullptr || Input->CanReset())
			{
				OutErrors.Add(FString::Printf(TEXT("Cannot reset %s: it %s after the reset."), *DescribeInputAddress(Address),
					Input == nullptr ? TEXT("could not be read back") : TEXT("still differs from its default")));
				bSucceeded = false;
			}
		}
		return bSucceeded;
	}

	bool FNiagaraAdapter::SetRendererProperties(const FStackAddress& RendererAddress, const FString& PropertiesJson,
		TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("SetRendererProperties"));
		if (PropertiesJson.IsEmpty())
		{
			return true;
		}

		// `MeshBindings = ["User.X", ...]` on a mesh renderer: entry i of `Meshes` takes its mesh from a
		// user parameter instead of an asset (FNiagaraMeshRendererMeshProperties::MeshParameterBinding,
		// e.g. a Dynamic Mesh data interface written by a simulation). It is not a property of the renderer,
		// so it is pulled out here and applied after the ordinary properties. The binding's type is read off
		// the system's own user parameter -- a type definition is process-local and cannot travel as JSON.
		FString EffectiveJson = PropertiesJson;
		TArray<FString> MeshBindings;
		bool bHasMeshBindings = false;
		{
			TSharedPtr<FJsonObject> Root;
			const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(PropertiesJson);
			if (FJsonSerializer::Deserialize(Reader, Root) && Root.IsValid() && Root->HasField(TEXT("MeshBindings")))
			{
				bHasMeshBindings = true;
				for (const TSharedPtr<FJsonValue>& Value : Root->GetArrayField(TEXT("MeshBindings")))
				{
					MeshBindings.Add(Value.IsValid() ? Value->AsString() : FString());
				}
				Root->RemoveField(TEXT("MeshBindings"));
				EffectiveJson.Reset();
				const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&EffectiveJson);
				FJsonSerializer::Serialize(Root.ToSharedRef(), Writer);
			}
		}

		// A renderer is addressed by index and its properties add no stack entries, so this is a value
		// write: the epoch survives it.
		++GStats.ValueCalls;
		bool bOk = true;
		{
			FEditContext ContextHolder(RendererAddress.System);
			FNiagaraExternalEditContext& Context = ContextHolder.Get();
			FNiagaraExt_RendererData Data;
			Data.PropertyValues = NormalizeObjectReferences(EffectiveJson);
			UNiagaraExternalEditUtilities::SetRendererData(ToReference(RendererAddress), Data, Context);
			bOk = Drain(Context, OutErrors);
		}
		if (bOk && bHasMeshBindings)
		{
			bOk = ApplyMeshBindings(RendererAddress, MeshBindings, OutErrors);
		}
		return bOk;
	}

	bool FNiagaraAdapter::ApplyMeshBindings(const FStackAddress& RendererAddress, const TArray<FString>& Bindings,
		TArray<FString>& OutErrors)
	{
		FNiagaraEmitterHandle* Handle = nullptr;
		UNiagaraRendererProperties* Renderer = nullptr;
		{
			// ResolveRenderer lives in the anonymous namespace below; inline the lookup here.
			if (RendererAddress.System != nullptr)
			{
				for (FNiagaraEmitterHandle& Candidate : RendererAddress.System->GetEmitterHandles())
				{
					if (Candidate.GetName() != RendererAddress.EmitterName)
					{
						continue;
					}
					Handle = &Candidate;
					if (FVersionedNiagaraEmitterData* Data = Candidate.GetEmitterData())
					{
						const TArray<UNiagaraRendererProperties*>& Renderers = Data->GetRenderers();
						Renderer = Renderers.IsValidIndex(RendererAddress.RendererIndex) ? Renderers[RendererAddress.RendererIndex] : nullptr;
					}
					break;
				}
			}
		}
		UNiagaraMeshRendererProperties* MeshRenderer = Cast<UNiagaraMeshRendererProperties>(Renderer);
		if (MeshRenderer == nullptr)
		{
			OutErrors.Add(TEXT("MeshBindings is only meaningful on a MeshRenderer."));
			return false;
		}
		if (Bindings.Num() > MeshRenderer->Meshes.Num())
		{
			OutErrors.Add(FString::Printf(TEXT("MeshBindings has %d entries but Meshes has only %d; give every bound entry a Meshes slot (an empty string is fine)."),
				Bindings.Num(), MeshRenderer->Meshes.Num()));
			return false;
		}

		TArray<FNiagaraVariable> UserParameters;
		RendererAddress.System->GetExposedParameters().GetUserParameters(UserParameters);

		MeshRenderer->Modify();
		for (int32 Index = 0; Index < Bindings.Num(); ++Index)
		{
			FNiagaraParameterBinding& Binding = MeshRenderer->Meshes[Index].MeshParameterBinding;
			const FString& Name = Bindings[Index];
			if (Name.IsEmpty())
			{
				Binding.ResolvedParameter = FNiagaraVariableBase();
				Binding.AliasedParameter = FNiagaraVariableBase();
				continue;
			}
			const FString Bare = Name.StartsWith(TEXT("User.")) ? Name.RightChop(5) : Name;
			const FNiagaraVariable* Found = UserParameters.FindByPredicate([&Bare](const FNiagaraVariable& Variable)
			{
				FString VariableName = Variable.GetName().ToString();
				if (VariableName.StartsWith(TEXT("User.")))
				{
					VariableName.RightChopInline(5);
				}
				return VariableName.Equals(Bare, ESearchCase::IgnoreCase);
			});
			if (Found == nullptr)
			{
				OutErrors.Add(FString::Printf(TEXT("MeshBindings[%d] names '%s', which is not a user parameter of this system. Declare it in Properties first."),
					Index, *Name));
				return false;
			}
			const FNiagaraVariableBase Variable(Found->GetType(), FName(*(TEXT("User.") + Bare)));
			Binding.AliasedParameter = Variable;
			Binding.ResolvedParameter = Variable;
		}
		FPropertyChangedEvent Event(UNiagaraMeshRendererProperties::StaticClass()->FindPropertyByName(TEXT("Meshes")));
		MeshRenderer->PostEditChangeProperty(Event);
		return true;
	}

	namespace
	{
		/** The renderer at RendererIndex on the addressed emitter, or null. */
		UNiagaraRendererProperties* ResolveRenderer(const FStackAddress& Address, FNiagaraEmitterHandle*& OutHandle)
		{
			OutHandle = nullptr;
			if (Address.System == nullptr)
			{
				return nullptr;
			}

			for (FNiagaraEmitterHandle& Handle : Address.System->GetEmitterHandles())
			{
				if (Handle.GetName() != Address.EmitterName)
				{
					continue;
				}
				OutHandle = &Handle;
				FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
				if (Data == nullptr)
				{
					return nullptr;
				}
				const TArray<UNiagaraRendererProperties*>& Renderers = Data->GetRenderers();
				return Renderers.IsValidIndex(Address.RendererIndex) ? Renderers[Address.RendererIndex] : nullptr;
			}
			return nullptr;
		}

		/** Finds the FNiagaraVariableAttributeBinding property a DSL binding name refers to. */
		FStructProperty* FindBindingProperty(const UClass* RendererClass, const FString& BindingName)
		{
			const FString WithSuffix = BindingName.EndsWith(TEXT("Binding"), ESearchCase::IgnoreCase)
				? BindingName
				: BindingName + TEXT("Binding");

			for (TFieldIterator<FStructProperty> It(RendererClass); It; ++It)
			{
				if (It->Struct != FNiagaraVariableAttributeBinding::StaticStruct())
				{
					continue;
				}
				const FString PropertyName = It->GetName();
				if (PropertyName.Equals(WithSuffix, ESearchCase::IgnoreCase)
					|| PropertyName.Equals(BindingName, ESearchCase::IgnoreCase))
				{
					return *It;
				}
			}
			return nullptr;
		}
	}

	bool FNiagaraAdapter::EnsureRendererMaterial(const FStackAddress& RendererAddress,
		FString& OutAppliedMaterial, bool& bOutStillMissing, TArray<FString>& OutErrors)
	{
		OutAppliedMaterial.Reset();
		bOutStillMissing = false;

		FNiagaraEmitterHandle* Handle = nullptr;
		UNiagaraRendererProperties* Renderer = ResolveRenderer(RendererAddress, Handle);
		if (Renderer == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("Could not resolve renderer %d on emitter '%s'."),
				RendererAddress.RendererIndex, *RendererAddress.EmitterName.ToString()));
			return false;
		}

		FObjectProperty* MaterialProperty = FindFProperty<FObjectProperty>(Renderer->GetClass(), TEXT("Material"));
		if (MaterialProperty == nullptr)
		{
			// Mesh renderers take their materials from the mesh; light and component renderers have
			// none at all. Nothing to do, and nothing wrong.
			return true;
		}

		if (MaterialProperty->GetObjectPropertyValue_InContainer(Renderer) != nullptr)
		{
			return true;
		}

		// Mirrors the paths the engine itself assigns. Kept as a table rather than derived, because
		// the engine derives nothing either -- these are literals in NiagaraSystemViewModel.
		struct FDefaultMaterial
		{
			const TCHAR* ClassName;
			const TCHAR* AssetPath;
		};
		static const FDefaultMaterial Defaults[] =
		{
			{ TEXT("NiagaraSpriteRendererProperties"), TEXT("/Niagara/DefaultAssets/DefaultSpriteMaterial.DefaultSpriteMaterial") },
			{ TEXT("NiagaraRibbonRendererProperties"), TEXT("/Niagara/DefaultAssets/DefaultRIbbonMaterial.DefaultRIbbonMaterial") },
			{ TEXT("NiagaraDecalRendererProperties"),  TEXT("/Niagara/DefaultAssets/DefaultDecalMaterial.DefaultDecalMaterial") },
		};

		const FString ClassName = Renderer->GetClass()->GetName();
		for (const FDefaultMaterial& Default : Defaults)
		{
			if (ClassName != Default.ClassName)
			{
				continue;
			}

			UObject* Material = LoadObject<UObject>(nullptr, Default.AssetPath);
			if (Material == nullptr)
			{
				OutErrors.Add(FString::Printf(TEXT("Could not load the default material '%s'."), Default.AssetPath));
				bOutStillMissing = true;
				return false;
			}

			Renderer->Modify();
			MaterialProperty->SetObjectPropertyValue_InContainer(Renderer, Material);

			FPropertyChangedEvent PropertyChangedEvent(MaterialProperty, EPropertyChangeType::ValueSet);
			Renderer->PostEditChangeProperty(PropertyChangedEvent);

			OutAppliedMaterial = Default.AssetPath;
			return true;
		}

		bOutStillMissing = true;
		return true;
	}

	void FNiagaraAdapter::ListRendererBindings(const UClass* RendererClass, TArray<FString>& OutNames)
	{
		if (RendererClass == nullptr)
		{
			return;
		}
		for (TFieldIterator<FStructProperty> It(RendererClass); It; ++It)
		{
			if (It->Struct != FNiagaraVariableAttributeBinding::StaticStruct())
			{
				continue;
			}
			FString Name = It->GetName();
			Name.RemoveFromEnd(TEXT("Binding"), ESearchCase::CaseSensitive);
			OutNames.Add(Name);
		}
		OutNames.Sort();
	}

	bool FNiagaraAdapter::GetRendererBindings(const FStackAddress& RendererAddress,
		TArray<TPair<FString, FName>>& OutBindings, TArray<FString>& OutErrors)
	{
		FNiagaraEmitterHandle* Handle = nullptr;
		const UNiagaraRendererProperties* Renderer = ResolveRenderer(RendererAddress, Handle);
		if (Renderer == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("Could not resolve renderer %d on emitter '%s'."),
				RendererAddress.RendererIndex, *RendererAddress.EmitterName.ToString()));
			return false;
		}

		for (TFieldIterator<FStructProperty> It(Renderer->GetClass()); It; ++It)
		{
			if (It->Struct != FNiagaraVariableAttributeBinding::StaticStruct())
			{
				continue;
			}

			const FNiagaraVariableAttributeBinding* Binding =
				It->ContainerPtrToValuePtr<FNiagaraVariableAttributeBinding>(Renderer);

			FString Name = It->GetName();
			Name.RemoveFromEnd(TEXT("Binding"), ESearchCase::CaseSensitive);
			OutBindings.Emplace(Name, Binding->GetParamMapBindableVariable().GetName());
		}

		return true;
	}

	static auto BindingOwner(const FVersionedNiagaraEmitter& Instance)
	{
#if UE_VERSION_OLDER_THAN(5, 7, 0)
		return Instance;
#else
		return Instance.ToBase();
#endif
	}

	bool FNiagaraAdapter::SetRendererBinding(const FStackAddress& RendererAddress, const FString& BindingName,
		FName TargetParameter, TArray<FString>& OutErrors)
	{
		FNiagaraEmitterHandle* Handle = nullptr;
		UNiagaraRendererProperties* Renderer = ResolveRenderer(RendererAddress, Handle);
		if (Renderer == nullptr || Handle == nullptr)
		{
			OutErrors.Add(FString::Printf(
				TEXT("Could not resolve renderer %d on emitter '%s'."),
				RendererAddress.RendererIndex, *RendererAddress.EmitterName.ToString()));
			return false;
		}

		FStructProperty* BindingProperty = FindBindingProperty(Renderer->GetClass(), BindingName);
		if (BindingProperty == nullptr)
		{
			TArray<FString> Available;
			ListRendererBindings(Renderer->GetClass(), Available);
			OutErrors.Add(FString::Printf(
				TEXT("%s has no attribute binding named '%s'. Available bindings: %s"),
				*Renderer->GetClass()->GetName(), *BindingName,
				Available.Num() > 0 ? *FString::Join(Available, TEXT(", ")) : TEXT("(none)")));
			return false;
		}

		Renderer->Modify();

		FNiagaraVariableAttributeBinding* Binding =
			BindingProperty->ContainerPtrToValuePtr<FNiagaraVariableAttributeBinding>(Renderer);
		Binding->SetValue(TargetParameter, BindingOwner(Handle->GetInstance()), Renderer->GetCurrentSourceMode());

		// The renderer caches derived state off its bindings; without this the change is invisible to
		// the compiled system until something else happens to trigger a refresh.
		FPropertyChangedEvent PropertyChangedEvent(BindingProperty, EPropertyChangeType::ValueSet);
		Renderer->PostEditChangeProperty(PropertyChangedEvent);
		return true;
	}

	bool FNiagaraAdapter::SetEmitterProperties(const FStackAddress& EmitterAddress, const FString& PropertiesJson,
		TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("SetEmitterProperties"));
		if (PropertiesJson.IsEmpty())
		{
			return true;
		}

		// Structural: SimTarget lives in here, and moving an emitter between CPU and GPU changes which
		// script stacks it has at all.
		FEpochGuard Epoch(EmitterAddress.System);
		FEditContext ContextHolder(EmitterAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_EmitterData Data;
		Data.PropertyValues = NormalizeObjectReferences(PropertiesJson);
		UNiagaraExternalEditUtilities::SetEmitterData(ToReference(EmitterAddress), Data, Context);
		return Drain(Context, OutErrors);
	}

	bool FNiagaraAdapter::SetSystemProperties(UNiagaraSystem* System, const FString& PropertiesJson, TArray<FString>& OutErrors)
	{
		if (System == nullptr || PropertiesJson.IsEmpty())
		{
			return System != nullptr;
		}

		FEpochGuard Epoch(System);
		FEditContext ContextHolder(System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_SystemData Data;
		Data.PropertyValues = NormalizeObjectReferences(PropertiesJson);
#if !UE_VERSION_OLDER_THAN(5, 9, 0)
		// UE 5.9's SetSystemData validates EditCondition against the object's pre-call state:
		//   1) FixedTickDeltaTime fails while bFixedTickDelta is false;
		//   2) FixedBounds fails on the same call that flips bFixedBounds from false to true.
		// Apply the toggle flags first, then the remaining JSON, and write an inactive
		// FixedTickDeltaTime directly via reflection so authored values round-trip losslessly.
		// RandomSeed also has EditConditionHides on bDeterminism. An inactive
		// stored seed must survive a round trip even when the provider hides it.
		TOptional<int32> DeferredSeed;
		bool bHasDeferredFixedTickDeltaTime = false;
		float DeferredFixedTickDeltaTime = 0.0f;
		bool bHasDeferredFixedBounds = false;
		FBox DeferredFixedBounds(ForceInit);
		{
			TSharedPtr<FJsonObject> Parsed;
			const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Data.PropertyValues);
			if (FJsonSerializer::Deserialize(Reader, Parsed) && Parsed.IsValid())
			{
				TSharedRef<FJsonObject> Toggles = MakeShared<FJsonObject>();
				bool bVal = false;
				bool bDeterminism = System->NeedsDeterminism();
				if (Parsed->TryGetBoolField(TEXT("bDeterminism"), bDeterminism))
				{
					Toggles->SetBoolField(TEXT("bDeterminism"), bDeterminism);
					Parsed->RemoveField(TEXT("bDeterminism"));
				}
				if (!bDeterminism && Parsed->HasField(TEXT("RandomSeed")))
				{
					double Seed = 0;
					if (!Parsed->HasTypedField<EJson::Number>(TEXT("RandomSeed"))
						|| !Parsed->TryGetNumberField(TEXT("RandomSeed"), Seed) || !FMath::IsFinite(Seed)
						|| Seed < MIN_int32 || Seed > MAX_int32 || int32(Seed) != Seed)
					{
						OutErrors.Add(TEXT("RandomSeed must be a signed 32-bit integer."));
						return false;
					}
					DeferredSeed = int32(Seed);
					Parsed->RemoveField(TEXT("RandomSeed"));
				}
				bool bEffectiveFixedBounds = System->bFixedBounds != 0;
				if (Parsed->TryGetBoolField(TEXT("bFixedBounds"), bVal))
				{
					bEffectiveFixedBounds = bVal;
					Toggles->SetBoolField(TEXT("bFixedBounds"), bVal);
					Parsed->RemoveField(TEXT("bFixedBounds"));
				}
				const TSharedPtr<FJsonObject>* BoundsObj = nullptr;
				if (!bEffectiveFixedBounds && Parsed->TryGetObjectField(TEXT("FixedBounds"), BoundsObj) && BoundsObj && BoundsObj->IsValid())
				{
					const TSharedPtr<FJsonObject>* MinObj = nullptr;
					const TSharedPtr<FJsonObject>* MaxObj = nullptr;
					if ((*BoundsObj)->TryGetObjectField(TEXT("Min"), MinObj) && (*BoundsObj)->TryGetObjectField(TEXT("Max"), MaxObj))
					{
						bHasDeferredFixedBounds = true;
						DeferredFixedBounds.Min = FVector((*MinObj)->GetNumberField(TEXT("X")), (*MinObj)->GetNumberField(TEXT("Y")), (*MinObj)->GetNumberField(TEXT("Z")));
						DeferredFixedBounds.Max = FVector((*MaxObj)->GetNumberField(TEXT("X")), (*MaxObj)->GetNumberField(TEXT("Y")), (*MaxObj)->GetNumberField(TEXT("Z")));
						double IsValidNum = 1.0;
						(*BoundsObj)->TryGetNumberField(TEXT("IsValid"), IsValidNum);
						DeferredFixedBounds.IsValid = IsValidNum != 0.0 ? 1 : 0;
						Parsed->RemoveField(TEXT("FixedBounds"));
					}
				}
				bool bEffectiveFixedTickDelta = System->HasFixedTickDelta();
				if (Parsed->TryGetBoolField(TEXT("bFixedTickDelta"), bVal))
				{
					bEffectiveFixedTickDelta = bVal;
					Toggles->SetBoolField(TEXT("bFixedTickDelta"), bVal);
					Parsed->RemoveField(TEXT("bFixedTickDelta"));
				}
				double TickDeltaValue = 0.0;
				if (!bEffectiveFixedTickDelta && Parsed->TryGetNumberField(TEXT("FixedTickDeltaTime"), TickDeltaValue))
				{
					bHasDeferredFixedTickDeltaTime = true;
					DeferredFixedTickDeltaTime = static_cast<float>(TickDeltaValue);
					Parsed->RemoveField(TEXT("FixedTickDeltaTime"));
				}

				if (Toggles->Values.Num() > 0)
				{
					FNiagaraExt_SystemData ToggleData;
					const TSharedRef<TJsonWriter<>> ToggleWriter = TJsonWriterFactory<>::Create(&ToggleData.PropertyValues);
					FJsonSerializer::Serialize(Toggles, ToggleWriter);
					UNiagaraExternalEditUtilities::SetSystemData(System, ToggleData, Context);
					if (!Drain(Context, OutErrors))
					{
						return false;
					}
				}

				Data.PropertyValues.Reset();
				if (Parsed->Values.Num() > 0)
				{
					const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Data.PropertyValues);
					FJsonSerializer::Serialize(Parsed.ToSharedRef(), Writer);
				}
			}
		}
		if (!Data.PropertyValues.IsEmpty())
		{
			UNiagaraExternalEditUtilities::SetSystemData(System, Data, Context);
			if (!Drain(Context, OutErrors))
			{
				return false;
			}
		}
		if (DeferredSeed.IsSet() && System->GetRandomSeed() != DeferredSeed.GetValue())
		{
			const auto* Seed = FindFProperty<FIntProperty>(UNiagaraSystem::StaticClass(), TEXT("RandomSeed"));
			if (!Seed || System->NeedsDeterminism())
			{
				OutErrors.Add(TEXT("Cannot preserve inactive RandomSeed on this system."));
				return false;
			}
			System->Modify();
			Seed->SetPropertyValue_InContainer(System, DeferredSeed.GetValue());
			if (System->GetRandomSeed() != DeferredSeed.GetValue())
			{
				OutErrors.Add(TEXT("Inactive RandomSeed did not survive the native write."));
				return false;
			}
		}
		if (bHasDeferredFixedBounds)
		{
			System->Modify();
			System->SetFixedBounds(DeferredFixedBounds);
		}
		if (bHasDeferredFixedTickDeltaTime)
		{
			if (FFloatProperty* Prop = FindFProperty<FFloatProperty>(UNiagaraSystem::StaticClass(), TEXT("FixedTickDeltaTime")))
			{
				System->Modify();
				Prop->SetPropertyValue_InContainer(System, DeferredFixedTickDeltaTime);
			}
		}
		return true;
#else
		UNiagaraExternalEditUtilities::SetSystemData(System, Data, Context);
		return Drain(Context, OutErrors);
#endif
	}

	// -------------------------------------------------------------------------------------------
	// Value reads
	// -------------------------------------------------------------------------------------------

	bool FNiagaraAdapter::GetInput(const FStackAddress& InputAddress, FInputValue& OutValue, TArray<FString>& OutErrors)
	{
		FEditContext ContextHolder(InputAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_StackInputValue StackValue;
		UNiagaraExternalEditUtilities::GetStackInputData(ToReference(InputAddress), StackValue, Context);
		FromStackInputValue(StackValue, OutValue);
		return Drain(Context, OutErrors);
	}

	bool FNiagaraAdapter::GetRendererProperties(const FStackAddress& RendererAddress, FString& OutJson, TArray<FString>& OutErrors)
	{
		FEditContext ContextHolder(RendererAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_RendererData Data;
		UNiagaraExternalEditUtilities::GetRendererData(ToReference(RendererAddress), Data, Context);
		OutJson = Data.PropertyValues;
		return Drain(Context, OutErrors);
	}

	bool FNiagaraAdapter::GetEmitterProperties(const FStackAddress& EmitterAddress, FString& OutJson, TArray<FString>& OutErrors)
	{
		FEditContext ContextHolder(EmitterAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_EmitterData Data;
		UNiagaraExternalEditUtilities::GetEmitterData(ToReference(EmitterAddress), Data, Context);
		OutJson = Data.PropertyValues;
		return Drain(Context, OutErrors);
	}

	bool FNiagaraAdapter::GetSystemProperties(UNiagaraSystem* System, FString& OutJson, TArray<FString>& OutErrors)
	{
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot read properties from a null system."));
			return false;
		}

		FEditContext ContextHolder(System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_SystemData Data;
		UNiagaraExternalEditUtilities::GetSystemData(System, Data, Context);
		OutJson = Data.PropertyValues;
		return Drain(Context, OutErrors);
	}

	bool FNiagaraAdapter::GetModuleInputValues(const FStackAddress& ModuleAddress,
		TArray<TTuple<FName, FInputValue>>& OutValues, TArray<FString>& OutErrors)
	{
		FEditContext ContextHolder(ModuleAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_ModuleInputValues Values;
		UNiagaraExternalEditUtilities::GetModuleInputValues(ToReference(ModuleAddress), Values, Context);

		for (const FNiagaraExt_StackInputValueEntry& Entry : Values.Inputs)
		{
			FInputValue Value;
			FromStackInputValue(Entry.Value, Value);
			OutValues.Emplace(Entry.Name, MoveTemp(Value));
		}

		return Drain(Context, OutErrors);
	}

	bool FNiagaraAdapter::GetDynamicInputChildren(const FStackAddress& InputAddress,
		TArray<FDynamicInputChild>& OutChildren, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("read: GetDynamicInputChildren"));
		FEditContext ContextHolder(InputAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_DynamicInputChainRef ChainRef;
		UNiagaraExternalEditUtilities::GetDynamicInputChain(ToReference(InputAddress), ChainRef, Context);

		if (Context.HasErrors())
		{
			return Drain(Context, OutErrors);
		}

		const FNiagaraExt_DynamicInputChain& Chain = ChainRef.Get();
		for (const FNiagaraExt_DynamicInputChainRef& ChildRef : Chain.Inputs)
		{
			const FNiagaraExt_DynamicInputChain& Child = ChildRef.Get();

			FDynamicInputChild Out;
			Out.Name = Child.Name;
			Out.Type = Child.Type;
			Out.bVisible = Child.bIsVisible;
			Out.bEditable = Child.bIsEditable;
			Out.bStaticSwitch = Child.bIsStaticSwitch;
			OutChildren.Add(MoveTemp(Out));
		}
		return Drain(Context, OutErrors);
	}

	// -------------------------------------------------------------------------------------------
	// Schema
	// -------------------------------------------------------------------------------------------

	namespace
	{
		void CopySchema(const FNiagaraExt_ModuleSchema& In, FModuleSchema& Out)
		{
			for (const FNiagaraExt_StackInputSchema& Input : In.Inputs)
			{
				FInputSchema Schema;
				Schema.Name = Input.Name;
				Schema.Type = Input.Type;
				Schema.Category = Input.Category.ToString();
				Schema.Description = Input.MetaData.Description.ToString();
				Schema.bSupportsExpressions = Input.bSupportsExpressions;
				// FNiagaraExt_StackInputSchema carries no static-switch flag, and the one on
				// FNiagaraVariableMetaData is deprecated (the live flag moved to UNiagaraScriptVariable).
				// Only FNiagaraExt_StackInputTopology::bIsStaticSwitch reports it, which is why R5's
				// two-pass lowering must add the module first and read topology back, not pre-plan from
				// the schema alone.
				Schema.bIsStaticSwitch = false;
				Out.Inputs.Add(MoveTemp(Schema));
			}

			// The output is what says where a dynamic input may be plugged in, and therefore what type
			// of host the E4-1 probe has to build in order to see the live chain.
			for (const FNiagaraExt_Variable& Output : In.Outputs)
			{
				FInputSchema Schema;
				Schema.Name = Output.Name;
				Schema.Type = Output.Type;
				Out.Outputs.Add(MoveTemp(Schema));
			}
		}
	}

	bool FNiagaraAdapter::GetModuleSchema(const UNiagaraScript* ModuleAsset, FModuleSchema& OutSchema, TArray<FString>& OutErrors)
	{
		if (ModuleAsset == nullptr)
		{
			OutErrors.Add(TEXT("Cannot read the schema of a null module asset."));
			return false;
		}

		FNiagaraExternalEditContext Context;
		FNiagaraExt_ModuleSchema Schema;
		UNiagaraExternalEditUtilities::GetModuleSchema(ModuleAsset, Schema, Context);
		CopySchema(Schema, OutSchema);
		return Drain(Context, OutErrors);
	}

	bool FNiagaraAdapter::GetInputSchema(const FStackAddress& InputAddress, FInputSchema& OutSchema, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("read: GetInputSchema"));
		FEditContext ContextHolder(InputAddress.System);
		FNiagaraExternalEditContext& Context = ContextHolder.Get();
		FNiagaraExt_StackInputSchema Schema;
		UNiagaraExternalEditUtilities::GetStackInputSchema(ToReference(InputAddress), Schema, Context);

		OutSchema.Name = Schema.Name;
		OutSchema.Type = Schema.Type;
		OutSchema.Category = Schema.Category.ToString();
		OutSchema.Description = Schema.MetaData.Description.ToString();
		OutSchema.bSupportsExpressions = Schema.bSupportsExpressions;
		return Drain(Context, OutErrors);
	}

	bool FNiagaraAdapter::GetDynamicInputSchema(const UNiagaraScript* Asset, FModuleSchema& OutSchema, TArray<FString>& OutErrors)
	{
		if (Asset == nullptr)
		{
			OutErrors.Add(TEXT("Cannot read the schema of a null dynamic input asset."));
			return false;
		}

		FNiagaraExternalEditContext Context;
		FNiagaraExt_DynamicInputSchema Schema;
		UNiagaraExternalEditUtilities::GetDynamicInputSchema(Asset, Schema, Context);
		CopySchema(Schema, OutSchema);
		return Drain(Context, OutErrors);
	}

	void FNiagaraAdapter::GetAvailableDynamicInputs(const FNiagaraTypeDefinition& Type, TArray<UNiagaraScript*>& OutScripts)
	{
		FNiagaraExternalEditContext Context;
		UNiagaraExternalEditUtilities::GetAvailableDynamicInputs(Type, OutScripts, Context);
	}

	// -------------------------------------------------------------------------------------------
	// Compile + diagnostics
	// -------------------------------------------------------------------------------------------

	FNiagaraAdapter::FCompileSuppressionScope::FCompileSuppressionScope(UNiagaraSystem* InSystem)
		: System(InSystem)
	{
#if DREAMFX_HAS_NIAGARA_FAST_EDIT
		if (System != nullptr && !System->GetSuppressCompileRequests())
		{
			bOwns = true;
			System->SetSuppressCompileRequests(true);
			// The debt closes the guarded launch sites immediately -- RefreshAll and auto-compile ask
			// HasOutstandingCompilationRequests before compiling -- so the window starts quiet instead
			// of starting with one stray launch.
			System->DeferRequestCompile();
		}
#else
		// Stock engine: no switch to refuse RequestCompile, so the scope keeps a request pending
		// instead, which shuts the guarded launch sites, and aborts what the unguarded ones launch
		// (HoldCompileDebt). Without it every edit relaunched the system's compile -- 260 of them,
		// 8.3 s, on the worst system in this tree -- and the order of those launches decided the
		// constants of hidden inputs.
		if (System != nullptr && !GCompileDebtSystems.Contains(System))
		{
			bOwns = true;
			GCompileDebtSystems.Add(System);
			HoldCompileDebt(System, /*bAbortStray=*/false);
		}
#endif
	}

	FNiagaraAdapter::FCompileSuppressionScope::~FCompileSuppressionScope()
	{
#if DREAMFX_HAS_NIAGARA_FAST_EDIT
		if (bOwns)
		{
			System->SetSuppressCompileRequests(false);
		}
#else
		if (bOwns)
		{
			// One last check: whatever the window's final calls launched is aborted, and the request
			// left pending is the debt the caller's compile pays.
			HoldCompileDebt(System);
			GCompileDebtSystems.Remove(System);
		}
#endif
	}

	void FNiagaraAdapter::RequestCompileAsync(UNiagaraSystem* System, bool bForce)
	{
		if (System == nullptr)
		{
			return;
		}
		UE_LOG(LogDreamFX, Verbose, TEXT("PHASE RequestCompile begin '%s'"), *System->GetName());
		System->RequestCompile(bForce);
		UE_LOG(LogDreamFX, Verbose, TEXT("PHASE RequestCompile issued '%s'"), *System->GetName());
	}

	bool FNiagaraAdapter::PumpCompile(UNiagaraSystem* System)
	{
		if (System == nullptr)
		{
			return true;
		}
		// Completion is judged by the outstanding-work queries, not by this call's return value:
		// QueryCompileComplete returns false both mid-flight and when nothing was ever active.
		System->PollForCompilationComplete(/*bFlushRequestCompile=*/false);
		return !System->HasActiveCompilations() && !System->NeedsRequestCompile();
	}

	/**
	 * Re-resolves every renderer's attribute bindings against the emitter that now has attributes.
	 *
	 * A binding carries a derived flag, bBindingExistsOnSource, which is what the renderer consults
	 * before it will read the attribute at all -- CacheValues sets it from CanObtainParticleAttribute,
	 * and it starts false. The engine's own editor gets it for free because every property edit ends
	 * in UpdateSourceModeDerivates; a built asset never edits a property, so its bindings stay false
	 * and the renderer silently falls back to defaults. Particles.Color unread is a white particle,
	 * which is how NS_Spawn_Teleport_Root's runes came back white with an export that round-trips
	 * byte for byte -- the flag is derived state, so it is in no export and no L1/L2/L3 check sees it.
	 *
	 * It has to run after compilation: CanObtainParticleAttribute answers from the compiled
	 * attribute set, so the same call before WaitForCompilationComplete would set every flag false.
	 *
	 * The system-level entry is the one to call, not the per-renderer UpdateSourceModeDerivates that
	 * does the work: that one is protected, and this one is what the engine itself calls after a
	 * compile (NiagaraSystem.cpp, post-compile) -- it walks the emitters and hands each renderer the
	 * data set it should resolve against, which is more than the loop here would have done.
	 */
	void FNiagaraAdapter::RefreshRendererBindings(UNiagaraSystem* System)
	{
		if (System == nullptr)
		{
			return;
		}

		System->CacheFromCompiledData();
		UE_LOG(LogDreamFX, Verbose, TEXT("Re-resolved renderer bindings on '%s'"), *System->GetName());
	}

	void FNiagaraAdapter::InvalidateCachedCompileIds(UNiagaraSystem* System)
	{
		if (System == nullptr)
		{
			return;
		}

		// One system-scope graph (both system stacks share it) plus one graph per emitter. The graph
		// entries themselves are unexported, so the invalidation goes through any node on the graph:
		// MarkNodeRequiresSynchronization with bRaiseGraphNeedsRecompile raises the graph's change id,
		// which is exactly the bit the cached-compile-id fast path keys on.
		TArray<UNiagaraGraph*> Graphs;
		if (UNiagaraScript* SystemScript = System->GetSystemSpawnScript())
		{
			if (UNiagaraScriptSource* Source = Cast<UNiagaraScriptSource>(SystemScript->GetLatestSource()))
			{
				Graphs.AddUnique(Source->NodeGraph);
			}
		}
		for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
		{
			const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
			if (Data == nullptr)
			{
				continue;
			}
			if (UNiagaraScriptSource* Source = Cast<UNiagaraScriptSource>(Data->GraphSource))
			{
				Graphs.AddUnique(Source->NodeGraph);
			}
		}

		for (UNiagaraGraph* Graph : Graphs)
		{
			if (Graph == nullptr)
			{
				continue;
			}
			for (UEdGraphNode* GraphNode : Graph->Nodes)
			{
				if (UNiagaraNode* Node = Cast<UNiagaraNode>(GraphNode))
				{
					Node->MarkNodeRequiresSynchronization(TEXT("DreamFX build: re-derive compile id from live graph"),
						/*bRaiseGraphNeedsRecompile=*/true);
					break; // one node dirties the whole graph; the rest add nothing
				}
			}
		}
	}

	bool FNiagaraAdapter::VerifyCompiledStateCurrent(UNiagaraSystem* System, TArray<FString>& OutStaleScripts,
		FCompileValidationReport* Report)
	{
		if (System == nullptr)
		{
			OutStaleScripts.Add(TEXT("No system to verify"));
			return false;
		}

		TArray<TTuple<FString, UNiagaraScript*>> Scripts;
		TSet<UNiagaraScript*> RequiresCpuByteCode;
		Scripts.Emplace(TEXT("SystemSpawn"), System->GetSystemSpawnScript());
		Scripts.Emplace(TEXT("SystemUpdate"), System->GetSystemUpdateScript());
		RequiresCpuByteCode.Add(System->GetSystemSpawnScript());
		RequiresCpuByteCode.Add(System->GetSystemUpdateScript());
		for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
		{
			// A disabled emitter's scripts are legitimately left however they were.
			if (!Handle.GetIsEnabled())
			{
				continue;
			}
			const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
			if (Data == nullptr)
			{
				continue;
			}
			TArray<UNiagaraScript*> EmitterScripts;
			Data->GetScripts(EmitterScripts, /*bCompilableOnly=*/true);
			for (UNiagaraScript* Script : EmitterScripts)
			{
				Scripts.Emplace(Handle.GetName().ToString(), Script);
				if (Data->SimTarget == ENiagaraSimTarget::CPUSim)
				{
					RequiresCpuByteCode.Add(Script);
				}
			}
		}

		for (const TTuple<FString, UNiagaraScript*>& Entry : Scripts)
		{
			UNiagaraScript* Script = Entry.Get<1>();
			// AreScriptAndSourceSynchronized recomputes the compile id from the live graphs and
			// compares it to the id the stored VM was compiled under -- the same judgement a compile
			// request makes, asked after the fact.
			if (Script == nullptr)
			{
				if (Report) { Report->RecordExecutable(Entry.Get<0>(), Script, RequiresCpuByteCode.Contains(Script), false); }
				OutStaleScripts.Add(Entry.Get<0>() + TEXT("/missing script"));
				continue;
			}
			const bool bHasExecutable = Script->GetVMExecutableDataCompilationId().IsValid()
				&& (!RequiresCpuByteCode.Contains(Script) || Script->GetVMExecutableData().HasByteCode());
			const bool bCurrent = bHasExecutable && Script->AreScriptAndSourceSynchronized();
			if (Report) { Report->RecordExecutable(Entry.Get<0>(), Script, RequiresCpuByteCode.Contains(Script), bCurrent); }
			if (!bCurrent)
			{
				OutStaleScripts.Add(FString::Printf(TEXT("%s/%s"), *Entry.Get<0>(), *Script->GetName()));
			}
		}
		return OutStaleScripts.Num() == 0;
	}

	bool FNiagaraAdapter::GetEmitterParent(const FStackAddress& EmitterAddress, FString& OutParentPath,
		FGuid& OutParentVersion, TArray<FString>& OutErrors)
	{
		OutParentPath.Reset();
		OutParentVersion.Invalidate();

		if (EmitterAddress.System == nullptr || EmitterAddress.EmitterName.IsNone())
		{
			OutErrors.Add(TEXT("Cannot read the parent of an unaddressed emitter."));
			return false;
		}

		for (const FNiagaraEmitterHandle& Handle : EmitterAddress.System->GetEmitterHandles())
		{
			if (Handle.GetName() != EmitterAddress.EmitterName)
			{
				continue;
			}
			if (const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData())
			{
				const FVersionedNiagaraEmitter Parent = Data->GetParent();
				if (Parent.Emitter != nullptr)
				{
					OutParentPath = Parent.Emitter->GetPathName();
					OutParentVersion = Parent.Version;
				}
			}
			return true;
		}

		OutErrors.Add(FString::Printf(TEXT("'%s' has no emitter named '%s'."),
			*EmitterAddress.System->GetName(), *EmitterAddress.EmitterName.ToString()));
		return false;
	}

	namespace
	{
		constexpr const TCHAR* SelfReferenceScheme = TEXT("dfxself://");

		/** Whether a character can appear inside an object path or a self-reference token. */
		bool IsObjectPathChar(TCHAR Character)
		{
			return FChar::IsAlnum(Character) || Character == TEXT('_') || Character == TEXT('.')
				|| Character == TEXT(':') || Character == TEXT('/') || Character == TEXT('-')
				|| Character == TEXT('+');
		}

		/** The emitter handle whose live instance object carries the given subobject name. */
		const FNiagaraEmitterHandle* HandleForInstanceName(UNiagaraSystem* System, const FString& InstanceName)
		{
			for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
			{
				const FVersionedNiagaraEmitter Instance = Handle.GetInstance();
				if (Instance.Emitter != nullptr && Instance.Emitter->GetName() == InstanceName)
				{
					return &Handle;
				}
			}
			return nullptr;
		}

		/** The emitter handle by its stable stack name. */
		const FNiagaraEmitterHandle* HandleForName(UNiagaraSystem* System, const FString& HandleName)
		{
			for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
			{
				if (Handle.GetName().ToString() == HandleName)
				{
					return &Handle;
				}
			}
			return nullptr;
		}
	}

	bool FNiagaraAdapter::ContainsSelfReferenceToken(const FString& Json)
	{
		return Json.Contains(SelfReferenceScheme);
	}

	bool FNiagaraAdapter::TranslateSelfReferences(UNiagaraSystem* System, const FString& Json, FString& OutJson)
	{
		if (System == nullptr)
		{
			return false;
		}
		const FString Needle = System->GetOutermost()->GetName() + TEXT(".");

		FString Result;
		Result.Reserve(Json.Len());
		int32 Cursor = 0;
		while (true)
		{
			const int32 Found = Json.Find(Needle, ESearchCase::CaseSensitive, ESearchDir::FromStart, Cursor);
			if (Found == INDEX_NONE)
			{
				Result += Json.Mid(Cursor);
				break;
			}
			Result += Json.Mid(Cursor, Found - Cursor);

			int32 End = Found;
			while (End < Json.Len() && IsObjectPathChar(Json[End]))
			{
				++End;
			}
			const FString Path = Json.Mid(Found, End - Found);

			// <Package>.<Asset>:<EmitterInstance>[.<Renderer>] -- anything else is not a shape this
			// can name symbolically, and the caller falls back to the drop-and-gap it always did.
			FString Subobjects;
			if (!Path.Split(TEXT(":"), nullptr, &Subobjects))
			{
				return false;
			}
			TArray<FString> Segments;
			Subobjects.ParseIntoArray(Segments, TEXT("."));

			const FNiagaraEmitterHandle* Handle = Segments.Num() >= 1
				? HandleForInstanceName(System, Segments[0]) : nullptr;
			if (Handle == nullptr)
			{
				return false;
			}
			const FString HandleName = Handle->GetName().ToString();

			// A handle name outside the token's own character set cannot be carried; refuse rather
			// than write a token the other side would mis-parse.
			for (TCHAR Character : HandleName)
			{
				if (!FChar::IsAlnum(Character) && Character != TEXT('_'))
				{
					return false;
				}
			}

			if (Segments.Num() == 1)
			{
				Result += FString::Printf(TEXT("%semitter/%s"), SelfReferenceScheme, *HandleName);
			}
			else if (Segments.Num() == 2)
			{
				int32 RendererIndex = INDEX_NONE;
				if (const FVersionedNiagaraEmitterData* Data = Handle->GetEmitterData())
				{
					int32 Index = 0;
					Data->ForEachRenderer([&](UNiagaraRendererProperties* Renderer)
					{
						if (Renderer != nullptr && Renderer->GetName() == Segments[1])
						{
							RendererIndex = Index;
						}
						++Index;
					});
				}
				if (RendererIndex == INDEX_NONE)
				{
					return false;
				}
				Result += FString::Printf(TEXT("%srenderer/%s/%d"), SelfReferenceScheme, *HandleName, RendererIndex);
			}
			else
			{
				return false;
			}

			Cursor = End;
		}

		OutJson = MoveTemp(Result);
		return true;
	}

	bool FNiagaraAdapter::ResolveSelfReferenceTokens(UNiagaraSystem* System, const FString& Json,
		FString& OutJson, TArray<FString>& OutErrors)
	{
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot resolve self-references without a system."));
			return false;
		}

		FString Result;
		Result.Reserve(Json.Len());
		int32 Cursor = 0;
		const int32 SchemeLen = FCString::Strlen(SelfReferenceScheme);
		while (true)
		{
			const int32 Found = Json.Find(SelfReferenceScheme, ESearchCase::CaseSensitive, ESearchDir::FromStart, Cursor);
			if (Found == INDEX_NONE)
			{
				Result += Json.Mid(Cursor);
				break;
			}
			Result += Json.Mid(Cursor, Found - Cursor);

			int32 End = Found + SchemeLen;
			while (End < Json.Len() && (FChar::IsAlnum(Json[End]) || Json[End] == TEXT('_') || Json[End] == TEXT('/')))
			{
				++End;
			}
			const FString Token = Json.Mid(Found + SchemeLen, End - Found - SchemeLen);

			TArray<FString> Parts;
			Token.ParseIntoArray(Parts, TEXT("/"));

			const FNiagaraEmitterHandle* Handle = Parts.Num() >= 2 ? HandleForName(System, Parts[1]) : nullptr;
			if (Handle == nullptr || Handle->GetInstance().Emitter == nullptr)
			{
				OutErrors.Add(FString::Printf(
					TEXT("Self-reference '%s%s' names an emitter this system does not have."),
					SelfReferenceScheme, *Token));
				return false;
			}

			if (Parts.Num() == 2 && Parts[0] == TEXT("emitter"))
			{
				Result += Handle->GetInstance().Emitter->GetPathName();
			}
			else if (Parts.Num() == 3 && Parts[0] == TEXT("renderer"))
			{
				const int32 WantedIndex = FCString::Atoi(*Parts[2]);
				UNiagaraRendererProperties* Target = nullptr;
				if (const FVersionedNiagaraEmitterData* Data = Handle->GetEmitterData())
				{
					int32 Index = 0;
					Data->ForEachRenderer([&](UNiagaraRendererProperties* Renderer)
					{
						if (Index == WantedIndex)
						{
							Target = Renderer;
						}
						++Index;
					});
				}
				if (Target == nullptr)
				{
					OutErrors.Add(FString::Printf(
						TEXT("Self-reference '%s%s' names renderer %d on '%s', which has no renderer at that index yet. Renderer references resolve after every renderer is added -- a caller seeing this resolved too early."),
						SelfReferenceScheme, *Token, WantedIndex, *Parts[1]));
					return false;
				}
				Result += Target->GetPathName();
			}
			else
			{
				OutErrors.Add(FString::Printf(TEXT("Unrecognised self-reference '%s%s'."),
					SelfReferenceScheme, *Token));
				return false;
			}

			Cursor = End;
		}

		OutJson = MoveTemp(Result);
		return true;
	}

	bool FNiagaraAdapter::GetEmitterEventHandlers(const FStackAddress& EmitterAddress,
		TArray<FEventHandlerSummary>& OutHandlers, TArray<FString>& OutErrors)
	{
		OutHandlers.Reset();
		if (EmitterAddress.System == nullptr || EmitterAddress.EmitterName.IsNone())
		{
			OutErrors.Add(TEXT("Cannot read event handlers of an unaddressed emitter."));
			return false;
		}

		for (const FNiagaraEmitterHandle& Handle : EmitterAddress.System->GetEmitterHandles())
		{
			if (Handle.GetName() != EmitterAddress.EmitterName)
			{
				continue;
			}
			const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
			if (Data == nullptr)
			{
				return true;
			}
			for (const FNiagaraEventScriptProperties& Event : Data->EventHandlerScriptProps)
			{
				FEventHandlerSummary& Summary = OutHandlers.AddDefaulted_GetRef();
				Summary.bScriptMissing = Event.Script == nullptr
					|| Event.Script->GetUsage() != ENiagaraScriptUsage::ParticleEventScript;
				Summary.UsageId = Event.Script ? Event.Script->GetUsageId() : FGuid();
				Summary.SourceEventName = Event.SourceEventName;
				Summary.SpawnNumber = static_cast<int32>(Event.SpawnNumber);
				Summary.MaxEventsPerFrame = static_cast<int32>(Event.MaxEventsPerFrame);
				Summary.bUpdateAttributeInitialValues = Event.UpdateAttributeInitialValues;
				Summary.bRandomSpawnNumber = Event.bRandomSpawnNumber;
				Summary.MinSpawnNumber = static_cast<int32>(Event.MinSpawnNumber);
				Summary.ExecutionMode = StaticEnum<EScriptExecutionMode>()
					? StaticEnum<EScriptExecutionMode>()->GetNameStringByValue(static_cast<int64>(Event.ExecutionMode))
					: FString::FromInt(static_cast<int32>(Event.ExecutionMode));

				// The stored id is the source emitter's HANDLE guid. The name is the identity that
				// survives a rebuild, so it is what any representation of this must speak in.
				for (const FNiagaraEmitterHandle& Source : EmitterAddress.System->GetEmitterHandles())
				{
					if (Source.GetId() == Event.SourceEmitterID)
					{
						Summary.SourceEmitterName = Source.GetName().ToString();
						break;
					}
				}
				if (Summary.SourceEmitterName.IsEmpty())
				{
					Summary.SourceEmitterName = Event.SourceEmitterID.IsValid()
						? FString::Printf(TEXT("<unresolved %s>"), *Event.SourceEmitterID.ToString())
						: TEXT("<none>");
				}
			}
			return true;
		}

		OutErrors.Add(FString::Printf(TEXT("'%s' has no emitter named '%s'."),
			*EmitterAddress.System->GetName(), *EmitterAddress.EmitterName.ToString()));
		return false;
	}

	namespace
	{
		/**
		 * One FName UPROPERTY off a struct whose accessor is protected, as a string; empty for None.
		 *
		 * Reflection rather than a patched export because the field is data, not behaviour: an
		 * engine that renames it says so by returning nothing, and the caller reports a gap instead
		 * of failing to link.
		 */
		FString ReadProtectedName(const void* Container, const UScriptStruct* Struct, const TCHAR* PropertyName)
		{
			const FNameProperty* Property = Struct != nullptr
				? CastField<FNameProperty>(Struct->FindPropertyByName(PropertyName)) : nullptr;
			if (Property == nullptr)
			{
				return FString();
			}
			const FName Value = Property->GetPropertyValue_InContainer(Container);
			return Value.IsNone() ? FString() : Value.ToString();
		}

		void SummarizeSimulationStage(const UNiagaraSimulationStageBase& Stage,
			FNiagaraAdapter::FSimulationStageSummary& Summary)
		{
			Summary.StageName = Stage.SimulationStageName;
			Summary.StageClassName = Stage.GetClass()->GetName();
			Summary.bEnabled = Stage.bEnabled != 0;
			Summary.bScriptMissing = Stage.Script == nullptr;
			Summary.ScriptUsageId = Stage.Script != nullptr ? Stage.Script->GetUsageId() : FGuid();

			const UNiagaraSimulationStageGeneric* Generic = Cast<UNiagaraSimulationStageGeneric>(&Stage);
			if (Generic == nullptr)
			{
				return;
			}
			Summary.bIsGeneric = true;
			// StaticEnum<ENiagaraIterationSource> has no exported specialization; the enum object
			// itself is reachable by path, which is all a name lookup needs. It is declared in
			// NiagaraCore (NiagaraCore.h), not the Niagara module its consumers live in.
			if (const UEnum* SourceEnum = FindObject<UEnum>(nullptr, TEXT("/Script/NiagaraCore.ENiagaraIterationSource")))
			{
				Summary.IterationSourceName = SourceEnum->GetNameStringByValue(
					static_cast<int64>(Generic->IterationSource));
			}
			// Declared in NiagaraShader (NiagaraScriptBase.h), a third module for a third enum.
			if (const UEnum* BehaviorEnum = FindObject<UEnum>(nullptr, TEXT("/Script/NiagaraShader.ENiagaraSimStageExecuteBehavior")))
			{
				Summary.ExecuteBehaviorName = BehaviorEnum->GetNameStringByValue(
					static_cast<int64>(Generic->ExecuteBehavior));
			}
			// NAME_None prints as the string "None", which an emptiness check happily passes and a
			// Stage header then binds a data interface literally named None. Unbound = empty here.
			const FName BoundVariableName = Generic->DataInterface.BoundVariable.GetName();
			Summary.DataInterfaceBindingName = BoundVariableName.IsNone()
				? FString() : BoundVariableName.ToString();
			// The name is the whole story. The binding's stored TYPE is not read back on purpose:
			// on authored content the serialized type handle resolves to an unrelated type in any
			// later session (GroomRods' PressureGrid binding reads as Vector4f here) and the assets
			// simulate correctly anyway -- the engine resolves the iteration grid by name at
			// compile time and never consults the stored type.

			// The count is a binding-with-value: a plain number in every corpus asset, but a
			// parameter can drive it, in which case the number here would be a lie. The Has check
			// first -- the getter *asserts* on an empty default array, and the raw CDO ships one
			// (its constructor-time seeding is skipped), which took the whole commandlet down.
			//
			// A binding can ALSO ride on top of a default (Ninja's Solve Pressure holds default 6
			// and binds Emitter.OVERRIDE.PressureSolveIterations); the default alone would export
			// as an innocent 6, so the bound state travels as its own flag.
			//
			// The ALIASED half is the one that travels: it spells the emitter as `Emitter`, while
			// the resolved half spells it as the emitter's unique name, which a mirror under a
			// different name could not reuse.
			const FName IterationsAlias = Generic->NumIterations.AliasedParameter.GetName();
			const FName IterationsResolved = Generic->NumIterations.ResolvedParameter.GetName();
			Summary.bNumIterationsBound = !IterationsAlias.IsNone() || !IterationsResolved.IsNone();
			Summary.NumIterationsBindingName = !IterationsAlias.IsNone() ? IterationsAlias.ToString()
				: (!IterationsResolved.IsNone() ? IterationsResolved.ToString() : FString());

			// RootName, not GetName(). GetName() is CachedDisplayName -- recomputed by CacheValues
			// from the emitter, and empty on an asset nobody has cached this session -- while
			// RootName is the stored, authored spelling and the one SetValue takes back unchanged
			// (SetValue strips the namespace it recognises, so a stored RootName is already that
			// function's fixed point). Protected, hence the reflected read.
			Summary.EnabledBindingName = ReadProtectedName(
				&Generic->EnabledBinding, FNiagaraVariableAttributeBinding::StaticStruct(), TEXT("RootName"));
			if (!Generic->NumIterations.HasDefaultValueEditorOnly())
			{
				Summary.NumIterationsText = FString();
			}
			else if (Generic->NumIterations.GetDefaultValueEditorOnly().Num() == sizeof(int32))
			{
				const TConstArrayView<uint8> IterationBytes = Generic->NumIterations.GetDefaultValueEditorOnly();
				int32 Iterations = 0;
				FMemory::Memcpy(&Iterations, IterationBytes.GetData(), sizeof(int32));
				Summary.NumIterationsText = LexToString(Iterations);
			}
			else
			{
				Summary.NumIterationsText = TEXT("<bound>");
			}

			FSimulationStageExecutionSettings& Execution = Summary.Execution;
			Execution.DisablePartialParticleUpdate = Generic->bDisablePartialParticleUpdate != 0;
			Execution.ParticleIterationStateEnabled = Generic->bParticleIterationStateEnabled != 0;
			Execution.ParticleIterationStateBinding = ReadProtectedName(
				&Generic->ParticleIterationStateBinding, FNiagaraVariableAttributeBinding::StaticStruct(), TEXT("RootName"));
			Execution.ParticleIterationStateRange = Generic->ParticleIterationStateRange;
			Execution.GpuDispatchForceLinear = Generic->bGpuDispatchForceLinear != 0;
			Execution.OverrideGpuDispatchNumThreads = Generic->bOverrideGpuDispatchNumThreads != 0;
			if (const UEnum* Dispatch = FindObject<UEnum>(nullptr, TEXT("/Script/NiagaraShader.ENiagaraGpuDispatchType")))
			{
				Execution.DirectDispatchType = Dispatch->GetNameStringByValue(static_cast<int64>(Generic->DirectDispatchType));
			}
			if (const UEnum* Elements = FindObject<UEnum>(nullptr, TEXT("/Script/NiagaraShader.ENiagaraDirectDispatchElementType")))
			{
				Execution.DirectDispatchElementType = Elements->GetNameStringByValue(static_cast<int64>(Generic->DirectDispatchElementType));
			}
			auto ReadIntegerBinding = [](const FNiagaraParameterBindingWithValue& Binding, FStageIntegerBinding& Out)
			{
				Out = FStageIntegerBinding();
				if (Binding.HasDefaultValueEditorOnly() && Binding.GetDefaultValueEditorOnly().Num() == sizeof(int32))
				{
					int32 Value;
					FMemory::Memcpy(&Value, Binding.GetDefaultValueEditorOnly().GetData(), sizeof(Value));
					Out.Value = Value;
				}
				const FName Name = !Binding.AliasedParameter.GetName().IsNone()
					? Binding.AliasedParameter.GetName() : Binding.ResolvedParameter.GetName();
				Out.Binding = Name.IsNone() ? FString() : Name.ToString();
			};
			ReadIntegerBinding(Generic->ElementCountX, Execution.ElementCountX);
			ReadIntegerBinding(Generic->ElementCountY, Execution.ElementCountY);
			ReadIntegerBinding(Generic->ElementCountZ, Execution.ElementCountZ);
			ReadIntegerBinding(Generic->OverrideGpuDispatchNumThreadsX, Execution.OverrideGpuDispatchNumThreadsX);
			ReadIntegerBinding(Generic->OverrideGpuDispatchNumThreadsY, Execution.OverrideGpuDispatchNumThreadsY);
			ReadIntegerBinding(Generic->OverrideGpuDispatchNumThreadsZ, Execution.OverrideGpuDispatchNumThreadsZ);
		}
	}

	bool FNiagaraAdapter::GetEmitterSimulationStages(const FStackAddress& EmitterAddress,
		TArray<FSimulationStageSummary>& OutStages, TArray<FString>& OutErrors)
	{
		OutStages.Reset();
		if (EmitterAddress.System == nullptr || EmitterAddress.EmitterName.IsNone())
		{
			OutErrors.Add(TEXT("Cannot read simulation stages of an unaddressed emitter."));
			return false;
		}

		for (const FNiagaraEmitterHandle& Handle : EmitterAddress.System->GetEmitterHandles())
		{
			if (Handle.GetName() != EmitterAddress.EmitterName)
			{
				continue;
			}
			const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
			if (Data == nullptr)
			{
				return true;
			}
			for (const UNiagaraSimulationStageBase* Stage : Data->GetSimulationStages())
			{
				if (Stage == nullptr)
				{
					continue;
				}
				SummarizeSimulationStage(*Stage, OutStages.AddDefaulted_GetRef());
			}
			return true;
		}

		OutErrors.Add(FString::Printf(TEXT("'%s' has no emitter named '%s'."),
			*EmitterAddress.System->GetName(), *EmitterAddress.EmitterName.ToString()));
		return false;
	}

	void FNiagaraAdapter::GetSimulationStageDefaults(FSimulationStageSummary& OutDefaults)
	{
		// The suppression baseline for the decompiler's Stage headers: what a freshly added stage
		// actually holds, not a hand-written table of what the defaults are believed to be (the
		// switch-suppression case is the record of what a wrong baseline costs). A transient
		// instance rather than the CDO, and measurably so: the CDO's NumIterations binding carries
		// no default bytes -- construction-time seeding skips it -- while every stage the write
		// side creates is seeded. The baseline must be what stages ARE.
		UNiagaraSimulationStageGeneric* Fresh = NewObject<UNiagaraSimulationStageGeneric>(GetTransientPackage());
		SummarizeSimulationStage(*Fresh, OutDefaults);
	}

	namespace
	{
		// Defined further down with the other graph lookups; the event machinery below runs first in
		// the file for the same reason the pin-default repair did.
		UNiagaraGraph* GraphForAddress(const FStackAddress& Address);

		/**
		 * FGraphSurgeon's CreateAndFinalizeNode, with one addition it cannot have: a property step
		 * between creation and pin allocation. UNiagaraNodeOutput derives its pins from `Outputs`, so
		 * a node whose properties are set after AllocateDefaultPins allocates the wrong pins. Local
		 * rather than shared because the surgeon is the `.dfm` layer and the adapter must not depend
		 * upward on it -- the recipe is four public calls, and the note in the surgeon says where
		 * each came from.
		 */
		UNiagaraNode* CreateGraphNodeWithProperties(UNiagaraGraph& Graph, UClass* NodeClass,
			TFunctionRef<bool(UNiagaraNode&)> InitializeProperties)
		{
			if (NodeClass == nullptr || !NodeClass->IsChildOf(UNiagaraNode::StaticClass()))
			{
				return nullptr;
			}
			UNiagaraNode* Node = NewObject<UNiagaraNode>(&Graph, NodeClass, NAME_None, RF_Transactional);
			if (Node == nullptr)
			{
				return nullptr;
			}
			if (Graph.HasAnyFlags(RF_Transient))
			{
				Node->SetFlags(RF_Transient);
			}
			Graph.AddNode(Node, /*bFromUI=*/false, /*bSelectNewNode=*/false);
			Node->CreateNewGuid();
			if (!InitializeProperties(*Node))
			{
				Graph.RemoveNode(Node);
				return nullptr;
			}
			Node->PostPlacedNewNode();
			if (Node->Pins.Num() == 0)
			{
				Node->AllocateDefaultPins();
			}
			return Node;
		}

		/** Writes one FNiagaraVariable-typed UPROPERTY by reflection. */
		bool SetVariableProperty(UNiagaraNode& Node, const TCHAR* PropertyName, const FNiagaraVariable& Value)
		{
			FStructProperty* Property = CastField<FStructProperty>(
				Node.GetClass()->FindPropertyByName(PropertyName));
			if (Property == nullptr || Property->Struct != FNiagaraVariable::StaticStruct())
			{
				return false;
			}
			Property->CopyCompleteValue(Property->ContainerPtrToValuePtr<void>(&Node), &Value);
			return true;
		}

		/** The graph's output node with the given usage and usage id, found by reflection. */
		UNiagaraNode* FindUsageOutputNode(UNiagaraGraph& Graph, ENiagaraScriptUsage Usage, const FGuid& UsageId)
		{
			for (UEdGraphNode* GraphNode : Graph.Nodes)
			{
				if (GraphNode == nullptr || GraphNode->GetClass()->GetName() != TEXT("NiagaraNodeOutput"))
				{
					continue;
				}
				const FProperty* TypeProperty = GraphNode->GetClass()->FindPropertyByName(TEXT("ScriptType"));
				const FStructProperty* IdProperty = CastField<FStructProperty>(
					GraphNode->GetClass()->FindPropertyByName(TEXT("ScriptTypeId")));
				if (TypeProperty == nullptr || IdProperty == nullptr)
				{
					continue;
				}
				int64 UsageValue = 0;
				if (const FEnumProperty* AsEnum = CastField<FEnumProperty>(TypeProperty))
				{
					UsageValue = AsEnum->GetUnderlyingProperty()->GetSignedIntPropertyValue(
						AsEnum->ContainerPtrToValuePtr<void>(GraphNode));
				}
				else if (const FByteProperty* AsByte = CastField<FByteProperty>(TypeProperty))
				{
					UsageValue = AsByte->GetPropertyValue_InContainer(GraphNode);
				}
				if (UsageValue == static_cast<int64>(Usage)
					&& *IdProperty->ContainerPtrToValuePtr<FGuid>(GraphNode) == UsageId)
				{
					return Cast<UNiagaraNode>(GraphNode);
				}
			}
			return nullptr;
		}

		/** The graph's event output node with the given usage id, found by reflection. */
		UNiagaraNode* FindEventOutputNode(UNiagaraGraph& Graph, const FGuid& UsageId)
		{
			return FindUsageOutputNode(Graph, ENiagaraScriptUsage::ParticleEventScript, UsageId);
		}

		/** Rewrites an output node's usage id in place; the node class is unexported, so reflection. */
		bool SetOutputNodeUsageId(UNiagaraNode& OutputNode, const FGuid& NewId)
		{
			FStructProperty* IdProperty = CastField<FStructProperty>(
				OutputNode.GetClass()->FindPropertyByName(TEXT("ScriptTypeId")));
			if (IdProperty == nullptr)
			{
				return false;
			}
			OutputNode.Modify();
			*IdProperty->ContainerPtrToValuePtr<FGuid>(&OutputNode) = NewId;
			return true;
		}

		/** The node's first pin of the given direction whose type is a parameter map. */
		UEdGraphPin* FindParameterMapPin(UNiagaraNode& Node, EEdGraphPinDirection Direction)
		{
			const UEdGraphSchema_Niagara* Schema = GetDefault<UEdGraphSchema_Niagara>();
			for (UEdGraphPin* Pin : Node.Pins)
			{
				if (Pin != nullptr && Pin->Direction == Direction && Schema != nullptr
					&& Schema->PinToTypeDefinition(Pin) == FNiagaraTypeDefinition::GetParameterMapDef())
				{
					return Pin;
				}
			}
			return nullptr;
		}

		/**
		 * Finds -- or builds -- the graph output node for (Usage, UsageId), fed a parameter map by
		 * an input node. The graph half of FNiagaraStackGraphUtilities::ResetGraphForOutput
		 * (unexported), shared by the event and simulation stage stacks: the output node is reused
		 * when a previous build made one; the engine's version recreates the input node every call
		 * and leaves the old one dangling, so this one reuses a still-wired input too.
		 */
		UNiagaraNode* EnsureUsageOutputNode(UNiagaraGraph& Graph, ENiagaraScriptUsage Usage,
			const FGuid& UsageId, TArray<FString>& OutErrors)
		{
			Graph.Modify();
			UNiagaraNode* OutputNode = FindUsageOutputNode(Graph, Usage, UsageId);

			if (OutputNode == nullptr)
			{
				// The spelling comes from the same enum table the API's own ScriptName resolution
				// uses, so an upstream rename cannot desynchronise the two.
				const UEnum* UsageEnum = StaticEnum<ENiagaraScriptUsage>();
				const FString UsageName = UsageEnum != nullptr
					? UsageEnum->GetNameStringByValue(static_cast<int64>(Usage)) : FString();
				UClass* OutputClass = FindObject<UClass>(nullptr, TEXT("/Script/NiagaraEditor.NiagaraNodeOutput"));
				OutputNode = CreateGraphNodeWithProperties(Graph, OutputClass,
					[&UsageName, &UsageId](UNiagaraNode& Node)
				{
					FProperty* TypeProperty = Node.GetClass()->FindPropertyByName(TEXT("ScriptType"));
					FStructProperty* IdProperty = CastField<FStructProperty>(
						Node.GetClass()->FindPropertyByName(TEXT("ScriptTypeId")));
					FArrayProperty* OutputsProperty = CastField<FArrayProperty>(
						Node.GetClass()->FindPropertyByName(TEXT("Outputs")));
					if (TypeProperty == nullptr || IdProperty == nullptr || OutputsProperty == nullptr
						|| UsageName.IsEmpty())
					{
						return false;
					}

					TypeProperty->ImportText_Direct(*UsageName,
						TypeProperty->ContainerPtrToValuePtr<void>(&Node), &Node, PPF_None);
					*IdProperty->ContainerPtrToValuePtr<FGuid>(&Node) = UsageId;

					FScriptArrayHelper Outputs(OutputsProperty,
						OutputsProperty->ContainerPtrToValuePtr<void>(&Node));
					const int32 Index = Outputs.AddValue();
					const FNiagaraVariable OutVariable(FNiagaraTypeDefinition::GetParameterMapDef(), TEXT("Out"));
					OutputsProperty->Inner->CopyCompleteValue(Outputs.GetRawPtr(Index), &OutVariable);
					return true;
				});
				if (OutputNode == nullptr)
				{
					OutErrors.Add(TEXT("Could not build the stack's output node (NiagaraNodeOutput unreachable or its shape changed)."));
					return nullptr;
				}
			}

			UEdGraphPin* OutputInPin = FindParameterMapPin(*OutputNode, EGPD_Input);
			if (OutputInPin == nullptr)
			{
				OutErrors.Add(TEXT("The stack's output node has no parameter map input pin."));
				return nullptr;
			}

			if (OutputInPin->LinkedTo.Num() == 0)
			{
				UClass* InputClass = FindObject<UClass>(nullptr, TEXT("/Script/NiagaraEditor.NiagaraNodeInput"));
				UNiagaraNode* InputNode = CreateGraphNodeWithProperties(Graph, InputClass, [](UNiagaraNode& Node)
				{
					if (!SetVariableProperty(Node, TEXT("Input"),
						FNiagaraVariable(FNiagaraTypeDefinition::GetParameterMapDef(), TEXT("InputMap"))))
					{
						return false;
					}
					FProperty* UsageProperty = Node.GetClass()->FindPropertyByName(TEXT("Usage"));
					if (UsageProperty == nullptr)
					{
						return false;
					}
					UsageProperty->ImportText_Direct(TEXT("Parameter"),
						UsageProperty->ContainerPtrToValuePtr<void>(&Node), &Node, PPF_None);
					return true;
				});
				UEdGraphPin* InputOutPin = InputNode != nullptr
					? FindParameterMapPin(*InputNode, EGPD_Output) : nullptr;
				if (InputOutPin == nullptr)
				{
					OutErrors.Add(TEXT("Could not build the stack's input node."));
					return nullptr;
				}
				OutputInPin->MakeLinkTo(InputOutPin);
			}
			return OutputNode;
		}

		/** Never borrow a slot if either half of another handler could already occupy it. */
		bool ValidateEventGraph(const FVersionedNiagaraEmitterData& Data, const UNiagaraGraph& Graph,
			TArray<FString>& OutErrors)
		{
			TSet<FGuid> Remaining;
			for (const FNiagaraEventScriptProperties& Event : Data.EventHandlerScriptProps)
			{
				if (!Event.Script || Event.Script->GetUsage() != ENiagaraScriptUsage::ParticleEventScript
					|| Remaining.Contains(Event.Script->GetUsageId()))
				{
					OutErrors.Add(TEXT("Missing, invalid or duplicate event script identity."));
					return false;
				}
				Remaining.Add(Event.Script->GetUsageId());
			}
			for (const UEdGraphNode* Node : Graph.Nodes)
			{
				const UNiagaraNodeOutput* Output = Cast<UNiagaraNodeOutput>(Node);
				if (Output && Output->GetUsage() == ENiagaraScriptUsage::ParticleEventScript
					&& !Remaining.Remove(Output->GetUsageId()))
				{
					OutErrors.Add(TEXT("Event output has no unique script: ") + Output->GetUsageId().ToString());
					return false;
				}
			}
			if (!Remaining.IsEmpty())
			{
				OutErrors.Add(TEXT("An event script has no matching graph output."));
				return false;
			}
			return true;
		}

		/** Remove only the discarded scripts and nodes that feed no retained output. */
		void RemoveEventScripts(UNiagaraSystem& System, const FVersionedNiagaraEmitter& Instance,
			UNiagaraGraph& Graph, const TSet<FGuid>& UsageIds)
		{
			auto GatherUpstream = [&Graph](UEdGraphNode* Start, TSet<UEdGraphNode*>& Visited)
			{
				TArray<UEdGraphNode*> Pending = { Start };
				while (!Pending.IsEmpty())
				{
					UEdGraphNode* Node = Pending.Pop(EAllowShrinking::No);
					if (Node == nullptr || Node->GetGraph() != &Graph || Visited.Contains(Node)) { continue; }
					Visited.Add(Node);
					for (const UEdGraphPin* Pin : Node->Pins)
					{
						if (Pin == nullptr || Pin->Direction != EGPD_Input) { continue; }
						for (const UEdGraphPin* Link : Pin->LinkedTo)
						{
							if (Link != nullptr) { Pending.Add(Link->GetOwningNode()); }
						}
					}
				}
			};
			TSet<UEdGraphNode*> EventNodes;
			for (UEdGraphNode* Node : Graph.Nodes)
			{
				if (const UNiagaraNodeOutput* Output = Cast<UNiagaraNodeOutput>(Node);
					Output && Output->GetUsage() == ENiagaraScriptUsage::ParticleEventScript
					&& UsageIds.Contains(Output->GetUsageId()))
				{
					GatherUpstream(Node, EventNodes);
				}
			}
			// A parameter input or dynamic input graph can feed more than one output. Keep any
			// event dependency still referenced by a node outside the group being replaced.
			TSet<UEdGraphNode*> RetainedNodes;
			for (UEdGraphNode* Node : Graph.Nodes)
			{
				if (!EventNodes.Contains(Node)) { GatherUpstream(Node, RetainedNodes); }
			}

			DropSharedContext(&System);
			Graph.Modify();
			for (const FGuid& UsageId : UsageIds)
			{
				Instance.Emitter->RemoveEventHandlerByUsageId(UsageId, Instance.Version);
			}
			for (UEdGraphNode* Node : EventNodes)
			{
				if (!RetainedNodes.Contains(Node)) { Graph.RemoveNode(Node); }
			}
		}

		bool ResolveEventProperties(UNiagaraSystem* System, const FEventHandlerSpec& Spec,
			FNiagaraEventScriptProperties& Properties, TArray<FString>& OutErrors)
		{
			// The source is a HANDLE GUID in the asset, and only sometimes a name the document can still
			// answer with. A handler whose source emitter was deleted -- or one carried into a duplicated
			// system without its id being remapped, which is how several systems here came to share one
			// stale id -- has no emitter left to name. The decompiler says so in the two tokens below, and
			// the writer has to take them back: refusing them means the reader produced a token the writer
			// rejects, and the text can never be rebuilt (see Docs/tools/write-back-coverage.md 3.3).
			// Both are round-tripped verbatim, so the asset keeps exactly the id it had:
			//   `<none>`            the invalid id, which Niagara reads as "the same emitter"
			//                       (NiagaraEmitterInstanceImpl.cpp:419, NiagaraSystem.cpp:2239)
			//   `<unresolved GUID>` the id the asset already holds, kept as-is even though nothing matches
			//                       it -- a warning is where that belongs, not a refused build.
			FGuid SourceEmitterID;
			bool bSourceFromToken = false;
			if (Spec.Source == TEXT("<none>"))
			{
				SourceEmitterID = FGuid();
				bSourceFromToken = true;
			}
			else if (Spec.Source.StartsWith(TEXT("<unresolved ")) && Spec.Source.EndsWith(TEXT(">")))
			{
				static const TCHAR* const UnresolvedPrefix = TEXT("<unresolved ");
				const int32 PrefixLength = FCString::Strlen(UnresolvedPrefix);
				bSourceFromToken = FGuid::Parse(
					Spec.Source.Mid(PrefixLength, Spec.Source.Len() - PrefixLength - 1), SourceEmitterID);
			}

			if (!bSourceFromToken)
			{
				const FName SourceName(*Spec.Source);
				const FNiagaraEmitterHandle* Source = System->GetEmitterHandles().FindByPredicate(
					[SourceName](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetName() == SourceName; });
				if (Source == nullptr)
				{
					OutErrors.Add(FString::Printf(
						TEXT("Event source emitter '%s' does not exist (yet). Handlers must be added after every emitter."),
						*Spec.Source));
					return false;
				}

				SourceEmitterID = Source->GetId();
			}

			const UEnum* ModeEnum = StaticEnum<EScriptExecutionMode>();
			const int64 ModeValue = Spec.Mode.IsEmpty()
				? static_cast<int64>(EScriptExecutionMode::EveryParticle)
				: (ModeEnum != nullptr ? ModeEnum->GetValueByNameString(Spec.Mode) : INDEX_NONE);
			if (ModeValue == INDEX_NONE)
			{
				OutErrors.Add(FString::Printf(TEXT("'%s' is not an event execution mode. Valid: EveryParticle, SpawnedParticles."),
					*Spec.Mode));
				return false;
			}

			Properties.ExecutionMode = static_cast<EScriptExecutionMode>(ModeValue);
			Properties.SpawnNumber = static_cast<uint32>(FMath::Max(0, Spec.SpawnNumber));
			Properties.SourceEmitterID = SourceEmitterID;
			Properties.SourceEventName = FName(*Spec.Event);
			if (Spec.MaxEventsPerFrame.IsSet())
			{
				Properties.MaxEventsPerFrame = static_cast<uint32>(FMath::Max(0, Spec.MaxEventsPerFrame.GetValue()));
			}
			if (Spec.UpdateAttributeInitialValues.IsSet())
			{
				Properties.UpdateAttributeInitialValues = Spec.UpdateAttributeInitialValues.GetValue();
			}
			if (Spec.RandomSpawnNumber.IsSet())
			{
				Properties.bRandomSpawnNumber = Spec.RandomSpawnNumber.GetValue();
			}
			if (Spec.MinSpawnNumber.IsSet())
			{
				Properties.MinSpawnNumber = static_cast<uint32>(FMath::Max(0, Spec.MinSpawnNumber.GetValue()));
			}

			return true;
		}
	}

	bool FNiagaraAdapter::ValidateEventScripts(const FVersionedNiagaraEmitterData& Data, FString& OutError)
	{
		if (Data.EventHandlerScriptProps.IsEmpty()) { return true; }
		const auto* Source = Cast<UNiagaraScriptSource>(Data.GraphSource);
		if (!Source || !Source->NodeGraph)
		{
			OutError = TEXT("Missing event script graph.");
			return false;
		}
		TArray<FString> Errors;
		if (ValidateEventGraph(Data, *Source->NodeGraph, Errors)) { return true; }
		OutError = FString::Join(Errors, TEXT(" | "));
		return false;
	}

	bool FNiagaraAdapter::ReorderModules(const FStackAddress& Address, const TArray<FString>& Previous,
		const TArray<FModuleMove>& Requested, TArray<FString>& OutErrors)
	{
		auto Refuse = [&OutErrors](const FString& Why)
		{
			OutErrors.Add(TEXT("Module reorder requires a full rebuild. ") + Why);
			return false;
		};
		ENiagaraScriptUsage Usage;
		UNiagaraGraph* Graph = GraphForAddress(Address);
		if (!Graph || Address.EmitterName.IsNone() || Requested.Num() != Previous.Num() || Previous.Num() < 2
			|| !StackLookup::ScriptUsageFromName(Address.ScriptName, Usage)
			|| Usage == ENiagaraScriptUsage::ParticleEventScript || Usage == ENiagaraScriptUsage::ParticleSimulationStageScript)
		{
			return Refuse(TEXT("Expected a complete ordinary emitter stack."));
		}
		UNiagaraNodeOutput* Output = nullptr;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			UNiagaraNodeOutput* Candidate = Cast<UNiagaraNodeOutput>(Node);
			if (!Candidate || !UNiagaraScript::IsEquivalentUsage(Candidate->GetUsage(), Usage)) { continue; }
			if (Output || Candidate->GetUsageId().IsValid()) { return Refuse(TEXT("Ambiguous stack output.")); }
			Output = Candidate;
		}
		if (!Output) { return Refuse(TEXT("Missing stack output.")); }
		FScriptStackInfo Live;
		if (!GetScriptStackInfo(Address, Live, OutErrors) || Live.Modules.Num() != Previous.Num())
		{
			return Refuse(TEXT("The live call count changed."));
		}

		// A group is a call and, optionally, the private map-set node containing its
		// literal overrides. Shared map edges or connected input subgraphs are not
		// movable here. No links are changed until the entire chain is accounted for.
		struct FGroup { UEdGraphPin* In; UEdGraphPin* Out; };
		TMap<FName, FGroup> Groups;
		auto Upstream = [](UEdGraphPin* Pin) -> UEdGraphPin*
		{
			if (!Pin || Pin->LinkedTo.Num() != 1) { return nullptr; }
			UEdGraphPin* Peer = Pin->LinkedTo[0];
			return Peer && Peer->LinkedTo.Num() == 1 && Peer->LinkedTo[0] == Pin ? Peer : nullptr;
		};
		auto IsLinear = [](UNiagaraNode& Node, UEdGraphPin* In, UEdGraphPin* Out)
		{
			if (!In || !Out || Out != FindParameterMapPin(Node, EGPD_Output)) { return false; }
			for (UEdGraphPin* Pin : Node.Pins)
			{
				if (Pin && Pin != In && Pin != Out && !Pin->LinkedTo.IsEmpty()) { return false; }
			}
			return true;
		};

		UEdGraphPin* End = FindParameterMapPin(*Output, EGPD_Input);
		UEdGraphPin* Cursor = End;
		for (int32 Index = Previous.Num() - 1; Index >= 0; --Index)
		{
			UEdGraphPin* Out = Upstream(Cursor);
			auto* Call = Out ? Cast<UNiagaraNodeFunctionCall>(Out->GetOwningNode()) : nullptr;
			const FName Name(*Previous[Index]);
			const FModuleMove* Target = Requested.FindByPredicate([Name](const FModuleMove& Move) { return Move.Name == Name; });
			if (!Call || Call->GetGraph() != Graph || !Target || !Target->Script || Groups.Contains(Name)
				|| Call->GetFunctionName() != Previous[Index] || Call->FunctionScript != Target->Script
				|| Live.Modules[Index].ModuleName != Name || Live.Modules[Index].bEnabled != Target->bEnabled)
			{
				return Refuse(TEXT("The live call or its enabled state no longer matches ") + Previous[Index]);
			}
			if (Target->Script->IsVersioningEnabled())
			{
				const auto* Latest = Target->Script->GetLatestScriptData();
				if (!Latest || Call->SelectedScriptVersion != (Target->PinnedVersion.IsValid()
					? Target->PinnedVersion : Latest->Version.VersionGuid))
				{
					return Refuse(TEXT("The script version changed on ") + Previous[Index]);
				}
			}
			UEdGraphPin* In = FindParameterMapPin(*Call, EGPD_Input);
			if (!IsLinear(*Call, In, Out)) { return Refuse(TEXT("A module has shared or linked inputs.")); }
			UEdGraphPin* Link = Upstream(In);
			auto* Overrides = Link ? Cast<UNiagaraNode>(Link->GetOwningNode()) : nullptr;
			if (Overrides && Overrides->GetClass()->GetFName() == TEXT("NiagaraNodeParameterMapSet"))
			{
				In = FindParameterMapPin(*Overrides, EGPD_Input);
				if (Overrides->GetGraph() != Graph || !IsLinear(*Overrides, In, Link))
				{
					return Refuse(TEXT("A module override has shared or linked inputs."));
				}
			}
			Groups.Add(Name, FGroup{ In, Out });
			Cursor = In;
		}
		UEdGraphPin* Start = Upstream(Cursor);
		if (!Start || !Cast<UNiagaraNodeInput>(Start->GetOwningNode()) || Start->GetOwningNode()->GetGraph() != Graph)
		{
			return Refuse(TEXT("The parameter map is not a single private chain."));
		}

		FEpochGuard Epoch(Address.System);
		DropSharedContext(Address.System);
		Address.System->Modify();
		Graph->Modify();
		for (const auto& Pair : Groups)
		{
			UEdGraphPin* In = Pair.Value.In;
			In->BreakLinkTo(In->LinkedTo[0]);
		}
		End->BreakLinkTo(End->LinkedTo[0]);
		UEdGraphPin* Tail = Start;
		for (const FModuleMove& Move : Requested)
		{
			const FGroup& Group = Groups.FindChecked(Move.Name);
			Tail->MakeLinkTo(Group.In);
			Tail = Group.Out;
		}
		Tail->MakeLinkTo(End);
		Tail = Start;
		for (const FModuleMove& Move : Requested)
		{
			const FGroup& Group = Groups.FindChecked(Move.Name);
			if (Upstream(Group.In) != Tail) { return Refuse(TEXT("The new module chain did not connect.")); }
			Tail = Group.Out;
		}
		if (Upstream(End) != Tail) { return Refuse(TEXT("The new module chain did not reach its output.")); }
		Output->MarkNodeRequiresSynchronization(TEXT("DreamFX module order"), true);
		return true;
	}

	bool FNiagaraAdapter::AddEventHandler(const FStackAddress& EmitterAddress,
		const FEventHandlerSpec& Spec, TArray<FString>& OutErrors)
	{
		return ReconcileEventHandlers(EmitterAddress, { Spec }, false, OutErrors);
	}

	bool FNiagaraAdapter::ReconcileEventHandlers(const FStackAddress& EmitterAddress,
		const TArray<FEventHandlerSpec>& Specs, bool bKeepStacks, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("ReconcileEventHandlers"));
		UNiagaraSystem* System = EmitterAddress.System;
		const FNiagaraEmitterHandle* Receiver = System
			? HandleForName(System, EmitterAddress.EmitterName.ToString()) : nullptr;
		if (!Receiver || !Receiver->GetEmitterData())
		{
			OutErrors.Add(TEXT("Cannot resolve the receiving emitter."));
			return false;
		}
		const FVersionedNiagaraEmitter Instance = Receiver->GetInstance();
		FVersionedNiagaraEmitterData* Data = Instance.GetEmitterData();
		if (Specs.IsEmpty() && Data->EventHandlerScriptProps.IsEmpty()) { return true; }
		UNiagaraGraph* Graph = GraphForAddress(EmitterAddress);
		if (!Graph)
		{
			OutErrors.Add(TEXT("The event receiver has no editable graph."));
			return false;
		}
		if (!ValidateEventGraph(*Data, *Graph, OutErrors)) { return false; }

		TArray<FNiagaraEventScriptProperties> Next;
		TSet<FGuid> Remove;
		for (const FNiagaraEventScriptProperties& Existing : Data->EventHandlerScriptProps)
		{
			Remove.Add(Existing.Script->GetUsageId());
		}
		TSet<FGuid> Seen;
		for (const FEventHandlerSpec& Spec : Specs)
		{
			const FGuid Id = Spec.UsageId;
			if (Seen.Contains(Id) || (Specs.Num() > 1 && !Id.IsValid()))
			{
				OutErrors.Add(TEXT("Multiple handlers require distinct nonzero script ids."));
				return false;
			}
			Seen.Add(Id);
			FNiagaraEventScriptProperties& Properties = Next.AddDefaulted_GetRef();
			if (!ResolveEventProperties(System, Spec, Properties, OutErrors)) { return false; }
			if (bKeepStacks)
			{
				const FNiagaraEventScriptProperties* Existing = Data->EventHandlerScriptProps.FindByPredicate(
					[Id](const FNiagaraEventScriptProperties& Candidate) { return Candidate.Script->GetUsageId() == Id; });
				if (!Existing)
				{
					OutErrors.Add(TEXT("Cannot reuse missing event script ") + Id.ToString());
					return false;
				}
				// Keep the actual script, its rapid iteration store and compiled data set access.
				static_cast<FNiagaraEmitterScriptProperties&>(Properties) = *Existing;
				Remove.Remove(Id);
			}
		}

		FEpochGuard Epoch(System);
		DropSharedContext(System);
		System->Modify();
		Instance.Emitter->Modify();
		if (!Remove.IsEmpty()) { RemoveEventScripts(*System, Instance, *Graph, Remove); }
		if (bKeepStacks)
		{
			Data->EventHandlerScriptProps = MoveTemp(Next);
		}
		for (int32 Index = 0; Index < Specs.Num(); ++Index)
		{
			const FGuid Id = Specs[Index].UsageId;
			if (!bKeepStacks)
			{
				FNiagaraEventScriptProperties& Properties = Next[Index];
				Properties.Script = NewObject<UNiagaraScript>(Instance.Emitter,
					MakeUniqueObjectName(Instance.Emitter, UNiagaraScript::StaticClass(), TEXT("EventScript")),
					RF_Transactional);
				Properties.Script->SetUsage(ENiagaraScriptUsage::ParticleEventScript);
				Properties.Script->SetUsageId(Id);
				Properties.Script->SetLatestSource(Data->GraphSource);
				Instance.Emitter->AddEventHandler(Properties, Instance.Version);
			}
			UNiagaraNode* Output = EnsureUsageOutputNode(*Graph, ENiagaraScriptUsage::ParticleEventScript, Id, OutErrors);
			if (!Output) { return false; }
			Output->MarkNodeRequiresSynchronization(TEXT("DreamFX event group"), true);
		}
		return ValidateEventGraph(*Data, *Graph, OutErrors);
	}

	bool FNiagaraAdapter::RekeyEventHandler(const FStackAddress& EmitterAddress, FGuid From, FGuid To,
		TArray<FString>& OutErrors)
	{
		UNiagaraSystem* System = EmitterAddress.System;
		const FNiagaraEmitterHandle* Handle = System
			? HandleForName(System, EmitterAddress.EmitterName.ToString()) : nullptr;
		UNiagaraGraph* Graph = Handle ? GraphForAddress(EmitterAddress) : nullptr;
		const FVersionedNiagaraEmitterData* Data = Handle ? Handle->GetEmitterData() : nullptr;
		if (!Graph || !Data)
		{
			OutErrors.Add(TEXT("No event graph to focus."));
			return false;
		}
		if (!ValidateEventGraph(*Data, *Graph, OutErrors)) { return false; }
		UNiagaraScript* Script = nullptr;
		for (const FNiagaraEventScriptProperties& Event : Data->EventHandlerScriptProps)
		{
			if (Event.Script->GetUsageId() == From) { Script = Event.Script; }
			else if (Event.Script->GetUsageId() == To)
			{
				OutErrors.Add(TEXT("Event script id already in use: ") + To.ToString());
				return false;
			}
		}
		UNiagaraNode* Output = FindEventOutputNode(*Graph, From);
		if (!Script || !Output)
		{
			OutErrors.Add(TEXT("Cannot resolve event script and output ") + From.ToString());
			return false;
		}
		if (From == To) { return true; }
		FEpochGuard Epoch(System);
		DropSharedContext(System);
		if (!SetOutputNodeUsageId(*Output, To))
		{
			OutErrors.Add(TEXT("Cannot change the event output id."));
			return false;
		}
		Script->Modify();
		Script->SetUsageId(To);
		Output->MarkNodeRequiresSynchronization(TEXT("DreamFX event script id"), true);
		return true;
	}

	namespace
	{
		/**
		 * The declared type of a graph parameter, by name, off the graph's variable map. The map is
		 * a private UPROPERTY (VariableToScriptVariable), which reflection reads fine -- the same
		 * route FGraphSurgeon takes for it on the `.dfm` side.
		 */
		bool FindGraphVariableTypeByName(UNiagaraGraph& Graph, FName VariableName,
			FNiagaraTypeDefinition& OutType)
		{
			FMapProperty* MapProperty = CastField<FMapProperty>(
				Graph.GetClass()->FindPropertyByName(TEXT("VariableToScriptVariable")));
			if (MapProperty == nullptr
				|| CastField<FStructProperty>(MapProperty->KeyProp) == nullptr
				|| CastField<FStructProperty>(MapProperty->KeyProp)->Struct != FNiagaraVariable::StaticStruct())
			{
				return false;
			}
			FScriptMapHelper Map(MapProperty, MapProperty->ContainerPtrToValuePtr<void>(&Graph));
			for (FScriptMapHelper::FIterator It(Map); It; ++It)
			{
				const FNiagaraVariable* Key = reinterpret_cast<const FNiagaraVariable*>(
					Map.GetKeyPtr(It.GetInternalIndex()));
				if (Key != nullptr && Key->GetName() == VariableName)
				{
					OutType = Key->GetType();
					return true;
				}
			}
			return false;
		}

		/** The engine's usage-id convention for a stage: the merge id the stage was born with. */
		FGuid DurableStageId(const UNiagaraSimulationStageBase& Stage)
		{
			return Stage.GetMergeId();
		}
	}

	bool FNiagaraAdapter::BeginSimulationStageEdit(const FStackAddress& EmitterAddress,
		const UE::DreamFX::FSimulationStageSpec& Spec, int32 DeclarationIndex, TArray<FString>& OutErrors,
		FGuid* OutRestoreId)
	{
		FOpTimer OpTimer(TEXT("BeginSimulationStageEdit"));
		UNiagaraSystem* System = EmitterAddress.System;
		if (System == nullptr || EmitterAddress.EmitterName.IsNone() || Spec.Name.IsEmpty())
		{
			OutErrors.Add(TEXT("Cannot edit a simulation stage without a system, an emitter and a stage name."));
			return false;
		}

		const FNiagaraEmitterHandle* Handle = HandleForName(System, EmitterAddress.EmitterName.ToString());
		if (Handle == nullptr || Handle->GetInstance().Emitter == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("'%s' has no emitter named '%s' to host a simulation stage."),
				*System->GetName(), *EmitterAddress.EmitterName.ToString()));
			return false;
		}

		const FVersionedNiagaraEmitter Instance = Handle->GetInstance();
		UNiagaraEmitter* Emitter = Instance.Emitter;
		FVersionedNiagaraEmitterData* Data = Emitter->GetEmitterData(Instance.Version);
		UNiagaraGraph* Graph = GraphForAddress(EmitterAddress);
		if (Data == nullptr || Graph == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("Emitter '%s' has no reachable graph to host a stage stack."),
				*EmitterAddress.EmitterName.ToString()));
			return false;
		}

		FEpochGuard Epoch(System);
		System->Modify();
		Emitter->Modify();

		// The time slice: exactly one stage may sit on the zero usage id, and only between this
		// call and EndSimulationStageEdit. A leftover zero id from another stage is a broken slice,
		// not a state to silently adopt.
		const FName StageName(*Spec.Name);
		UNiagaraSimulationStageGeneric* Stage = nullptr;
		for (UNiagaraSimulationStageBase* Existing : Data->GetSimulationStages())
		{
			if (Existing == nullptr)
			{
				continue;
			}
			if (Existing->Script != nullptr && Existing->Script->GetUsageId() == FGuid()
				&& Existing->SimulationStageName != StageName)
			{
				OutErrors.Add(FString::Printf(
					TEXT("Stage '%s' still holds the zero usage id while '%s' asks for it -- a previous stage edit was not ended."),
					*Existing->SimulationStageName.ToString(), *Spec.Name));
				return false;
			}
			if (Existing->SimulationStageName == StageName)
			{
				if (Stage)
				{
					OutErrors.Add(TEXT("Ambiguous simulation stage name: ") + Spec.Name);
					return false;
				}
				UNiagaraSimulationStageGeneric* AsGeneric = Cast<UNiagaraSimulationStageGeneric>(Existing);
				if (AsGeneric == nullptr)
				{
					OutErrors.Add(FString::Printf(
						TEXT("Stage '%s' is a %s, which this writer cannot configure."),
						*Spec.Name, *Existing->GetClass()->GetName()));
					return false;
				}
				if (AsGeneric->Script == nullptr)
				{
					OutErrors.Add(FString::Printf(TEXT("Stage '%s' has no script object to edit."), *Spec.Name));
					return false;
				}
				Stage = AsGeneric;
			}
		}

		const bool bNew = Stage == nullptr;
		if (bNew)
		{
			// The engine UI's own recipe (NiagaraStackEmitterPropertiesGroup.cpp, AddSimulationStage):
			// stage object on the emitter, script owned BY the stage, source shared with the emitter.
			// The one deliberate difference: the script parks on the ZERO usage id first, so the
			// existing rails (AddModule / SetInput / stack reads) can address the stage's stack as
			// `ScriptName = "ParticleSimulationStageScript"`; EndSimulationStageEdit moves it to the
			// engine's own convention (the merge id) once the stack is written.
			Stage = NewObject<UNiagaraSimulationStageGeneric>(Emitter, NAME_None, RF_Transactional);
			Stage->Script = NewObject<UNiagaraScript>(Stage,
				MakeUniqueObjectName(Stage, UNiagaraScript::StaticClass(), TEXT("SimulationStage")),
				RF_Transactional);
			Stage->Script->SetUsage(ENiagaraScriptUsage::ParticleSimulationStageScript);
			Stage->Script->SetLatestSource(Data->GraphSource);
			Stage->SimulationStageName = StageName;
		}

		// Prepare the output at its normal address before borrowing zero. No
		// failing graph operation may strand an installed script in the edit slot.
		const auto Usage = ENiagaraScriptUsage::ParticleSimulationStageScript;
		const FGuid PreviousId = bNew ? DurableStageId(*Stage) : Stage->Script->GetUsageId();
		const FGuid RestoreId = PreviousId.IsValid() ? PreviousId : DurableStageId(*Stage);
		if (!RestoreId.IsValid() || (PreviousId.IsValid() && FindUsageOutputNode(*Graph, Usage, FGuid()))
			|| ((bNew || !PreviousId.IsValid()) && FindUsageOutputNode(*Graph, Usage, RestoreId)))
		{
			OutErrors.Add(TEXT("Occupied or invalid stage edit address for ") + Spec.Name);
			return false;
		}
		UNiagaraNode* OutputNode = EnsureUsageOutputNode(*Graph, Usage, PreviousId, OutErrors);
		if (!OutputNode) { return false; }
		DropSharedContext(System);
		if (PreviousId.IsValid() && !SetOutputNodeUsageId(*OutputNode, FGuid()))
		{
			OutErrors.Add(TEXT("Cannot focus the output of stage ") + Spec.Name);
			return false;
		}
		Stage->Script->Modify();
		Stage->Script->SetUsageId(FGuid());
		if (bNew) { Emitter->AddSimulationStage(Stage, Instance.Version); }
		if (OutRestoreId) { *OutRestoreId = RestoreId; }

		// Declaration order is stage order; the engine exports the move.
		const int32 StageCount = Data->GetSimulationStages().Num();
		const int32 TargetIndex = FMath::Clamp(DeclarationIndex, 0, FMath::Max(0, StageCount - 1));
		Emitter->MoveSimulationStageToIndex(Stage, TargetIndex, Instance.Version);

		OutputNode->MarkNodeRequiresSynchronization(TEXT("DreamFX simulation stage"),
			/*bRaiseGraphNeedsRecompile=*/true);
		return true;
	}

	bool FNiagaraAdapter::EndSimulationStageEdit(const FStackAddress& EmitterAddress,
		const UE::DreamFX::FSimulationStageSpec& Spec, TArray<FString>& OutErrors,
		FGuid RestoreId, bool bApplyConfiguration)
	{
		FOpTimer OpTimer(TEXT("EndSimulationStageEdit"));
		UNiagaraSystem* System = EmitterAddress.System;
		const FNiagaraEmitterHandle* Handle = System != nullptr
			? HandleForName(System, EmitterAddress.EmitterName.ToString()) : nullptr;
		if (Handle == nullptr || Handle->GetInstance().Emitter == nullptr)
		{
			OutErrors.Add(TEXT("Cannot end a stage edit on an unresolvable emitter."));
			return false;
		}

		const FVersionedNiagaraEmitter Instance = Handle->GetInstance();
		FVersionedNiagaraEmitterData* Data = Instance.Emitter->GetEmitterData(Instance.Version);
		UNiagaraGraph* Graph = GraphForAddress(EmitterAddress);
		if (Data == nullptr || Graph == nullptr)
		{
			OutErrors.Add(TEXT("The emitter has no reachable data or graph."));
			return false;
		}

		UNiagaraSimulationStageGeneric* Stage = nullptr;
		for (UNiagaraSimulationStageBase* Existing : Data->GetSimulationStages())
		{
			if (Existing != nullptr && Existing->Script != nullptr
				&& Existing->Script->GetUsageId() == FGuid())
			{
				Stage = Cast<UNiagaraSimulationStageGeneric>(Existing);
				break;
			}
		}
		if (Stage == nullptr || Stage->SimulationStageName != FName(*Spec.Name))
		{
			OutErrors.Add(FString::Printf(
				TEXT("No stage named '%s' is parked on the zero usage id -- Begin/End are out of step."),
				*Spec.Name));
			return false;
		}

		FEpochGuard Epoch(System);
		System->Modify();
		Instance.Emitter->Modify();

		// Neither setting properties nor resolving bindings requires a zero-id
		// stack. Release it before any configuration check that can fail.
		const FGuid Durable = RestoreId.IsValid() ? RestoreId : DurableStageId(*Stage);
		const auto Usage = ENiagaraScriptUsage::ParticleSimulationStageScript;
		DropSharedContext(System);
		UNiagaraNode* OutputNode = FindUsageOutputNode(*Graph, Usage, FGuid());
		if (!Durable.IsValid() || !OutputNode || FindUsageOutputNode(*Graph, Usage, Durable)
			|| !SetOutputNodeUsageId(*OutputNode, Durable))
		{
			OutErrors.Add(TEXT("Cannot restore the script and output address of stage ") + Spec.Name);
			return false;
		}
		Stage->Script->Modify();
		Stage->Script->SetUsageId(Durable);
		ON_SCOPE_EXIT
		{
			OutputNode->MarkNodeRequiresSynchronization(TEXT("DreamFX simulation stage id"), true);
		};
		if (!bApplyConfiguration) { return true; }

		// The configuration lands here, after the stack: the data interface binding names a graph
		// parameter the stack writes are what create, so resolving its type any earlier reads a
		// graph that does not hold it yet.
		// Reused stages start from the same authored defaults as new stages. Otherwise removing
		// a binding or dispatch option from source leaves its previous value on the asset.
		UNiagaraSimulationStageGeneric* Fresh = NewObject<UNiagaraSimulationStageGeneric>(GetTransientPackage());
		static const FName AuthoredProperties[] = {
			TEXT("bEnabled"), TEXT("EnabledBinding"), TEXT("IterationSource"), TEXT("NumIterations"),
			TEXT("ExecuteBehavior"), TEXT("DataInterface"), TEXT("bDisablePartialParticleUpdate"),
			TEXT("bParticleIterationStateEnabled"), TEXT("ParticleIterationStateBinding"), TEXT("ParticleIterationStateRange"),
			TEXT("bGpuDispatchForceLinear"), TEXT("bOverrideGpuDispatchNumThreads"),
			TEXT("OverrideGpuDispatchNumThreadsX"), TEXT("OverrideGpuDispatchNumThreadsY"), TEXT("OverrideGpuDispatchNumThreadsZ"),
			TEXT("DirectDispatchType"), TEXT("DirectDispatchElementType"),
			TEXT("ElementCountX"), TEXT("ElementCountY"), TEXT("ElementCountZ")
		};
		Stage->Modify();
		for (FName PropertyName : AuthoredProperties)
		{
			if (const FProperty* Property = FindFProperty<FProperty>(Stage->GetClass(), PropertyName))
			{
				Property->CopyCompleteValue_InContainer(Stage, Fresh);
			}
		}
		if (Spec.Enabled.IsSet())
		{
			Stage->bEnabled = Spec.Enabled.GetValue() ? 1 : 0;
		}
		{
			const UEnum* SourceEnum = FindObject<UEnum>(nullptr, TEXT("/Script/NiagaraCore.ENiagaraIterationSource"));
			FString IterationName = Spec.Iteration;
			if (IterationName.IsEmpty())
			{
				IterationName = Spec.DataInterface.IsEmpty() ? TEXT("Particles") : TEXT("DataInterface");
			}
			const int64 IterationValue = SourceEnum != nullptr
				? SourceEnum->GetValueByNameString(IterationName) : static_cast<int64>(INDEX_NONE);
			if (IterationValue == INDEX_NONE)
			{
				OutErrors.Add(FString::Printf(
					TEXT("'%s' is not an iteration source. Valid: Particles, DataInterface, DirectSet."),
					*IterationName));
				return false;
			}
			Stage->IterationSource = static_cast<ENiagaraIterationSource>(IterationValue);
		}
		if (!Spec.ExecuteBehavior.IsEmpty())
		{
			const UEnum* BehaviorEnum = FindObject<UEnum>(nullptr,
				TEXT("/Script/NiagaraShader.ENiagaraSimStageExecuteBehavior"));
			const int64 BehaviorValue = BehaviorEnum != nullptr
				? BehaviorEnum->GetValueByNameString(Spec.ExecuteBehavior) : static_cast<int64>(INDEX_NONE);
			if (BehaviorValue == INDEX_NONE)
			{
				OutErrors.Add(FString::Printf(
					TEXT("'%s' is not an execute behavior. Valid: Always, OnSimulationReset, NotOnSimulationReset."),
					*Spec.ExecuteBehavior));
				return false;
			}
			Stage->ExecuteBehavior = static_cast<ENiagaraSimStageExecuteBehavior>(BehaviorValue);
		}
		if (!Spec.DataInterface.IsEmpty())
		{
			// The engine resolves the iteration grid BY NAME at compile time; the binding's stored
			// type is never read back. The proof is the authored content itself: GroomRods ships
			// with a PressureGrid binding whose serialized type handle resolves to Vector4f in any
			// later session, and simulates correctly. So the graph lookup is a courtesy -- when the
			// emitter declares the parameter, the binding carries its real type and reads nicely in
			// the UI -- and its failure is not an error: the usual fluid grid is materialized by a
			// module's internal writes, which the graph's declared parameters never include. The
			// base DI class stands in, and a typo'd name surfaces exactly where it would in the
			// engine: as the stage compiling against a grid that does not exist.
			const FName BindingName(*Spec.DataInterface);
			FNiagaraTypeDefinition BindingType;
			if (!FindGraphVariableTypeByName(*Graph, BindingName, BindingType)
				|| !BindingType.IsDataInterface())
			{
				BindingType = FNiagaraTypeDefinition(UNiagaraDataInterface::StaticClass());
				UE_LOG(LogDreamFX, Verbose,
					TEXT("Stage '%s': '%s' is not among the emitter graph's declared parameters; the binding is written name-first with the base DI type, which is all the compiler reads."),
					*Spec.Name, *Spec.DataInterface);
			}
			Stage->DataInterface.BoundVariable = FNiagaraVariable(BindingType, BindingName);
		}
		if (Spec.NumIterations.IsSet())
		{
			// The count is a binding-with-value; only the default half is written, and only when
			// the underlying parameter is the int32 the engine constructs it as.
			if (Stage->NumIterations.GetDefaultValueEditorOnly().Num() != sizeof(int32))
			{
				OutErrors.Add(FString::Printf(
					TEXT("Stage '%s': NumIterations is no longer an int32 underneath -- the engine's stage shape changed."),
					*Spec.Name));
				return false;
			}
			const int32 Iterations = FMath::Max(1, Spec.NumIterations.GetValue());
			Stage->NumIterations.SetDefaultValueEditorOnly(
				MakeArrayView(reinterpret_cast<const uint8*>(&Iterations), sizeof(int32)));
		}

		// The two binding-driven knobs. Both ride ON TOP of the literal above rather than replacing
		// it: the engine keeps the number as the fallback the binding overrides, and the enabled
		// flag stays whatever it was while a parameter decides per frame.
		if (!Spec.NumIterationsBinding.IsEmpty())
		{
			// Both halves are written because the compiler reads the resolved one
			// (FillCompilationData takes NumIterations.ResolvedParameter) and the editor UI the
			// aliased one. Source carries the aliased spelling -- `Emitter.X` -- and the resolved
			// form is that name with the emitter's own name in place of `Emitter`, which is the
			// same substitution ResolveAliases performs everywhere else in this file.
			const FNiagaraTypeDefinition IterationsType = FNiagaraTypeDefinition::GetIntDef();
			const FString Aliased = Spec.NumIterationsBinding;
			FString Resolved = Aliased;
			if (Aliased.StartsWith(TEXT("Emitter.")))
			{
				Resolved = Instance.Emitter->GetUniqueEmitterName() + Aliased.RightChop(FCString::Strlen(TEXT("Emitter")));
			}
			Stage->NumIterations.AliasedParameter = FNiagaraVariableBase(IterationsType, FName(*Aliased));
			Stage->NumIterations.ResolvedParameter = FNiagaraVariableBase(IterationsType, FName(*Resolved));
		}
		if (!Spec.EnabledBinding.IsEmpty())
		{
			// SetValue does the whole job -- root name, param-map variable, data-set key, binding
			// source mode and the cached display name -- against the emitter it is bound on. The
			// Emitter source mode is the one the engine itself sets a stage's EnabledBinding up
			// with (UNiagaraSimulationStageGeneric::PostInitProperties); a stage is per emitter,
			// with (UNiagaraSimulationStageGeneric::PostInitProperties). A stage is per emitter.
			Stage->EnabledBinding.SetValue(FName(*Spec.EnabledBinding), BindingOwner(Instance),
				ENiagaraRendererSourceDataMode::Emitter);
		}

		const FSimulationStageExecutionSettings& Execution = Spec.Execution;
		if (Execution.DisablePartialParticleUpdate.IsSet())
		{
			Stage->bDisablePartialParticleUpdate = Execution.DisablePartialParticleUpdate.GetValue();
		}
		if (Execution.ParticleIterationStateEnabled.IsSet())
		{
			Stage->bParticleIterationStateEnabled = Execution.ParticleIterationStateEnabled.GetValue();
		}
		if (Execution.ParticleIterationStateRange.IsSet())
		{
			Stage->ParticleIterationStateRange = Execution.ParticleIterationStateRange.GetValue();
		}
		if (!Execution.ParticleIterationStateBinding.IsEmpty())
		{
			Stage->ParticleIterationStateBinding.SetValue(FName(*Execution.ParticleIterationStateBinding), BindingOwner(Instance),
				ENiagaraRendererSourceDataMode::Particles);
		}
		if (Execution.GpuDispatchForceLinear.IsSet())
		{
			Stage->bGpuDispatchForceLinear = Execution.GpuDispatchForceLinear.GetValue();
		}
		if (Execution.OverrideGpuDispatchNumThreads.IsSet())
		{
			Stage->bOverrideGpuDispatchNumThreads = Execution.OverrideGpuDispatchNumThreads.GetValue();
		}
		auto SetEnum = [&OutErrors](const TCHAR* EnumPath, const FString& Name, auto& Target)
		{
			if (Name.IsEmpty()) { return true; }
			const UEnum* Enum = FindObject<UEnum>(nullptr, EnumPath);
			const int64 Value = Enum != nullptr ? Enum->GetValueByNameString(Name) : INDEX_NONE;
			if (Value == INDEX_NONE)
			{
				OutErrors.Add(FString::Printf(TEXT("Unknown stage enum entry '%s' for %s."), *Name, EnumPath));
				return false;
			}
			using TEnum = typename TRemoveReference<decltype(Target)>::Type;
			Target = static_cast<TEnum>(Value);
			return true;
		};
		if (!SetEnum(TEXT("/Script/NiagaraShader.ENiagaraGpuDispatchType"), Execution.DirectDispatchType, Stage->DirectDispatchType)
			|| !SetEnum(TEXT("/Script/NiagaraShader.ENiagaraDirectDispatchElementType"), Execution.DirectDispatchElementType, Stage->DirectDispatchElementType))
		{
			return false;
		}
		auto SetIntegerBinding = [&Instance, &OutErrors](const FStageIntegerBinding& Source, FNiagaraParameterBindingWithValue& Target)
		{
			if (Source.Value.IsSet())
			{
				const int32 Value = Source.Value.GetValue();
				if (!Target.HasDefaultValueEditorOnly() || Target.GetDefaultValueEditorOnly().Num() != sizeof(int32))
				{
					OutErrors.Add(TEXT("Stage dispatch count is not backed by an int32 value."));
					return false;
				}
				Target.SetDefaultValueEditorOnly(MakeArrayView(reinterpret_cast<const uint8*>(&Value), sizeof(Value)));
			}
			if (!Source.Binding.IsEmpty())
			{
				FString Resolved = Source.Binding;
				if (Resolved.StartsWith(TEXT("Emitter.")))
				{
					Resolved = Instance.Emitter->GetUniqueEmitterName() + Resolved.RightChop(FCString::Strlen(TEXT("Emitter")));
				}
				// Thread-group sizes require static int bindings; element counts use ordinary int.
				// Preserve the type supplied by this field's fresh stage default above.
				const FNiagaraTypeDefinition Type = Target.GetDefaultAliasedParameter().GetType();
				Target.AliasedParameter = FNiagaraVariableBase(Type, FName(*Source.Binding));
				Target.ResolvedParameter = FNiagaraVariableBase(Type, FName(*Resolved));
			}
			return true;
		};
		if (!SetIntegerBinding(Execution.ElementCountX, Stage->ElementCountX)
			|| !SetIntegerBinding(Execution.ElementCountY, Stage->ElementCountY)
			|| !SetIntegerBinding(Execution.ElementCountZ, Stage->ElementCountZ)
			|| !SetIntegerBinding(Execution.OverrideGpuDispatchNumThreadsX, Stage->OverrideGpuDispatchNumThreadsX)
			|| !SetIntegerBinding(Execution.OverrideGpuDispatchNumThreadsY, Stage->OverrideGpuDispatchNumThreadsY)
			|| !SetIntegerBinding(Execution.OverrideGpuDispatchNumThreadsZ, Stage->OverrideGpuDispatchNumThreadsZ))
		{
			return false;
		}

		return true;
	}

	bool FNiagaraAdapter::ReorderSimulationStages(const FStackAddress& EmitterAddress,
		const TArray<FName>& Order, TArray<FString>& OutErrors)
	{
		UNiagaraSystem* System = EmitterAddress.System;
		const FNiagaraEmitterHandle* Handle = System
			? HandleForName(System, EmitterAddress.EmitterName.ToString()) : nullptr;
		const FVersionedNiagaraEmitterData* Data = Handle ? Handle->GetEmitterData() : nullptr;
		UNiagaraGraph* Graph = GraphForAddress(EmitterAddress);
		if (!Data || !Graph || Data->GetParent().Emitter || Data->GetSimulationStages().Num() != Order.Num())
		{
			OutErrors.Add(TEXT("Stage reorder requires a complete, non-inherited emitter with the same stages."));
			return false;
		}

		TSet<FGuid> Ids;
		TMap<FName, UNiagaraSimulationStageBase*> Remaining;
		for (UNiagaraSimulationStageBase* Stage : Data->GetSimulationStages())
		{
			if (!Stage || !Stage->Script || !Stage->Script->GetUsageId().IsValid()
				|| Stage->Script->GetUsage() != ENiagaraScriptUsage::ParticleSimulationStageScript
				|| Remaining.Contains(Stage->SimulationStageName) || Ids.Contains(Stage->Script->GetUsageId()))
			{
				OutErrors.Add(TEXT("Stage reorder found a missing or ambiguous stage name or script."));
				return false;
			}
			Remaining.Add(Stage->SimulationStageName, Stage);
			Ids.Add(Stage->Script->GetUsageId());
		}
		for (const UEdGraphNode* Node : Graph->Nodes)
		{
			const UNiagaraNodeOutput* Output = Cast<UNiagaraNodeOutput>(Node);
			if (Output && Output->GetUsage() == ENiagaraScriptUsage::ParticleSimulationStageScript
				&& !Ids.Remove(Output->GetUsageId()))
			{
				OutErrors.Add(TEXT("Stage reorder found an unmatched graph output."));
				return false;
			}
		}
		if (!Ids.IsEmpty())
		{
			OutErrors.Add(TEXT("Stage reorder found a missing graph output."));
			return false;
		}
		TArray<UNiagaraSimulationStageBase*> Target;
		for (FName Name : Order)
		{
			UNiagaraSimulationStageBase* Stage = nullptr;
			if (!Remaining.RemoveAndCopyValue(Name, Stage))
			{
				OutErrors.Add(TEXT("Stage reorder cannot identify ") + Name.ToString());
				return false;
			}
			Target.Add(Stage);
		}

		const FVersionedNiagaraEmitter Instance = Handle->GetInstance();
		FEpochGuard Epoch(System);
		DropSharedContext(System);
		System->Modify();
		Instance.Emitter->Modify();
		// The prefix is already final, so each move goes to a lower index. The
		// engine interprets the target as an insertion point before removal.
		for (int32 Index = 0; Index < Target.Num(); ++Index)
		{
			if (Data->GetSimulationStages()[Index] != Target[Index])
			{
				Instance.Emitter->MoveSimulationStageToIndex(Target[Index], Index, Instance.Version);
			}
		}
		if (Data->GetSimulationStages() != Target)
		{
			OutErrors.Add(TEXT("Niagara did not retain the requested stage order."));
			return false;
		}
		return true;
	}

	bool FNiagaraAdapter::RemoveUndeclaredSimulationStages(const FStackAddress& EmitterAddress,
		const TArray<FName>& DeclaredNames, int32& OutRemoved, TArray<FString>& OutErrors)
	{
		OutRemoved = 0;
		UNiagaraSystem* System = EmitterAddress.System;
		const FNiagaraEmitterHandle* Handle = System != nullptr
			? HandleForName(System, EmitterAddress.EmitterName.ToString()) : nullptr;
		if (Handle == nullptr || Handle->GetInstance().Emitter == nullptr)
		{
			OutErrors.Add(TEXT("Cannot remove stages from an unresolvable emitter."));
			return false;
		}

		const FVersionedNiagaraEmitter Instance = Handle->GetInstance();
		FVersionedNiagaraEmitterData* Data = Instance.Emitter->GetEmitterData(Instance.Version);
		UNiagaraGraph* Graph = GraphForAddress(EmitterAddress);
		if (Data == nullptr || Graph == nullptr)
		{
			return true;
		}

		// Copy first: the removal below edits the array being walked.
		TArray<UNiagaraSimulationStageBase*> Undeclared;
		for (UNiagaraSimulationStageBase* Stage : Data->GetSimulationStages())
		{
			if (Stage != nullptr && !DeclaredNames.Contains(Stage->SimulationStageName))
			{
				Undeclared.Add(Stage);
			}
		}

		for (UNiagaraSimulationStageBase* Stage : Undeclared)
		{
			FEpochGuard Epoch(System);
			System->Modify();
			Instance.Emitter->Modify();

			// Park on zero to make the stack addressable, clear it (the module nodes hang off the
			// output node and would otherwise stay behind as orphans), then take the stage, its
			// output node and the parked id out together.
			const auto Usage = ENiagaraScriptUsage::ParticleSimulationStageScript;
			const FGuid OldId = Stage->Script ? Stage->Script->GetUsageId() : FGuid();
			const FGuid RestoreId = OldId.IsValid() ? OldId : DurableStageId(*Stage);
			UNiagaraNode* Output = FindUsageOutputNode(*Graph, Usage, OldId);
			DropSharedContext(System);
			if (!Stage->Script || !Output || !RestoreId.IsValid()
				|| (OldId.IsValid() && FindUsageOutputNode(*Graph, Usage, FGuid()))
				|| (!OldId.IsValid() && FindUsageOutputNode(*Graph, Usage, RestoreId))
				|| !SetOutputNodeUsageId(*Output, FGuid()))
			{
				OutErrors.Add(TEXT("Cannot isolate the stage for removal: ") + Stage->SimulationStageName.ToString());
				return false;
			}
			Stage->Script->Modify();
			Stage->Script->SetUsageId(FGuid());
			const bool bCleared = ClearScriptStack(EmitterAddress.WithScript(TEXT("ParticleSimulationStageScript")), OutErrors);
			DropSharedContext(System);
			// Restore even before successful removal so no callback can observe
			// another stage occupying zero while the array is being modified.
			Output = FindUsageOutputNode(*Graph, Usage, FGuid());
			if (!Output || !SetOutputNodeUsageId(*Output, RestoreId))
			{
				OutErrors.Add(TEXT("Cannot restore the stage output after clearing: ") + Stage->SimulationStageName.ToString());
				return false;
			}
			Stage->Script->SetUsageId(RestoreId);
			if (!bCleared) { return false; }
			Instance.Emitter->RemoveSimulationStage(Stage, Instance.Version);
			Graph->Modify();
			Graph->RemoveNode(Output);
			++OutRemoved;
		}
		return true;
	}

	bool FNiagaraAdapter::FocusSimulationStageForRead(const FStackAddress& EmitterAddress,
		int32 StageIndex, TArray<FString>& OutErrors)
	{
		UNiagaraSystem* System = EmitterAddress.System;
		const FNiagaraEmitterHandle* Handle = System != nullptr
			? HandleForName(System, EmitterAddress.EmitterName.ToString()) : nullptr;
		if (Handle == nullptr || Handle->GetInstance().Emitter == nullptr)
		{
			OutErrors.Add(TEXT("Cannot focus a stage on an unresolvable emitter."));
			return false;
		}

		const FVersionedNiagaraEmitter Instance = Handle->GetInstance();
		FVersionedNiagaraEmitterData* Data = Instance.Emitter->GetEmitterData(Instance.Version);
		UNiagaraGraph* Graph = GraphForAddress(EmitterAddress);
		if (Data == nullptr || Graph == nullptr)
		{
			OutErrors.Add(TEXT("The emitter has no reachable data or graph."));
			return false;
		}
		if (!Data->GetSimulationStages().IsValidIndex(StageIndex))
		{
			OutErrors.Add(FString::Printf(TEXT("The emitter has no simulation stage at index %d."), StageIndex));
			return false;
		}

		FEpochGuard Epoch(System);
		const TArray<UNiagaraSimulationStageBase*>& Stages = Data->GetSimulationStages();
		for (int32 Index = 0; Index < Stages.Num(); ++Index)
		{
			UNiagaraSimulationStageBase* Stage = Stages[Index];
			if (Stage == nullptr || Stage->Script == nullptr)
			{
				continue;
			}
			const FGuid CurrentId = Stage->Script->GetUsageId();
			const FGuid WantedId = Index == StageIndex ? FGuid() : DurableStageId(*Stage);
			if (CurrentId == WantedId)
			{
				continue;
			}
			// Node first, while the current id still finds it; then the script, both in lockstep.
			if (UNiagaraNode* OutputNode = FindUsageOutputNode(*Graph,
				ENiagaraScriptUsage::ParticleSimulationStageScript, CurrentId))
			{
				SetOutputNodeUsageId(*OutputNode, WantedId);
			}
			Stage->Script->SetUsageId(WantedId);
		}
		return true;
	}

	UNiagaraEmitter* FNiagaraAdapter::GetEmitterInstance(const FStackAddress& EmitterAddress)
	{
		const FNiagaraEmitterHandle* Handle = EmitterAddress.System != nullptr
			? HandleForName(EmitterAddress.System, EmitterAddress.EmitterName.ToString()) : nullptr;
		return Handle != nullptr ? Handle->GetInstance().Emitter : nullptr;
	}

	bool FNiagaraAdapter::WaitAndCollect(UNiagaraSystem* System, bool bIncludingGpuShaders,
		FCompileStateInfo& OutState, TArray<FString>& OutErrors, bool bStrictGpu, double TimeoutSeconds,
		const FCompileValidationReport* BeforeCompile)
	{
		FOpTimer OpTimer(TEXT("CompileAndWait"));
		OutState = FCompileStateInfo();
		FCompileValidationReport& Report = OutState.Validation;
		Report.bStrictGpu = bStrictGpu;
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot compile a null system."));
			return false;
		}

		UE_LOG(LogDreamFX, Verbose, TEXT("PHASE WaitForCompilationComplete begin '%s'"), *System->GetName());
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		const bool bTimedOut = bStrictGpu && !WaitForStrictCompile(*System, TimeoutSeconds);
		if (!bStrictGpu)
		{
			System->WaitForCompilationComplete(bIncludingGpuShaders, /*bShowProgress=*/false);
		}
		UE_LOG(LogDreamFX, Verbose, TEXT("PHASE WaitForCompilationComplete end '%s'"), *System->GetName());
		if (bTimedOut || System->HasActiveCompilations() || System->NeedsRequestCompile())
		{
			Report.Inspect(*System, bIncludingGpuShaders, bTimedOut ? ECompileCheck::TimedOut : ECompileCheck::Pending, OutErrors);
			UE_LOG(LogDreamFX, Display, TEXT("DreamFXValidation %s"), *Report.ToString());
			OutState.StatusName = bTimedOut ? TEXT("CompilationTimedOut") : TEXT("CompilationPending");
			if (bTimedOut)
			{
				OutErrors.Add(FString::Printf(TEXT("Niagara strict compilation exceeded %.3f seconds."), TimeoutSeconds));
				OutState.bIsStale = true;
				return false;
			}
			OutState.bIsStale = true;
			OutErrors.Add(TEXT("Niagara returned from its compile wait with work still active or queued. The new VM has not been installed; the build cannot be saved as successful."));
			return false;
		}

		// Check before refreshing bindings: that refresh can legitimately dirty the system scripts,
		// and FinalizeBuild performs one more compile in that case. A stale VM at this point is not
		// that convergence case: no successful result was installed for the graph we just waited on.
		TArray<FString> StaleScripts;
		bool bExecutableCurrent = VerifyCompiledStateCurrent(System, StaleScripts, &Report);
		TArray<FString> ValidationErrors;
		Report.Inspect(*System, bIncludingGpuShaders, ECompileCheck::Passed, ValidationErrors);
		if (bExecutableCurrent && (!bStrictGpu || FPlatformTime::Seconds() < Deadline)
			&& Report.RequestIdentityRecompile(*System))
		{
			const FCompileValidationReport Initial = MoveTemp(Report);
			Report = FCompileValidationReport();
			Report.bStrictGpu = bStrictGpu;
			ValidationErrors.Reset();
			const bool bExpired = bStrictGpu && !WaitForStrictCompile(*System, Deadline - FPlatformTime::Seconds());
			if (!bStrictGpu) { System->WaitForCompilationComplete(true, false); }
			const bool bPending = System->HasActiveCompilations() || System->NeedsRequestCompile();
			bExecutableCurrent = !bExpired && !bPending && VerifyCompiledStateCurrent(System, StaleScripts, &Report);
			Report.Inspect(*System, true, bExpired ? ECompileCheck::TimedOut :
				bPending ? ECompileCheck::Pending : ECompileCheck::Passed, ValidationErrors);
			for (FGpuScriptCheck& Row : Report.GpuScripts)
			{
				const FGpuScriptCheck* Prior = Initial.GpuScripts.FindByPredicate(
					[&](const FGpuScriptCheck& Entry) { return Entry.Script == Row.Script; });
				if (Prior) { Row.InitialIdMismatches = Prior->IdMismatches; }
			}
			if (bExpired || bPending)
			{
				OutState.StatusName = bExpired ? TEXT("CompilationTimedOut") : TEXT("CompilationPending");
				OutState.bIsStale = true;
				OutErrors.Add(TEXT("Niagara did not finish recompiling the compute map for the settled script ID."));
				UE_LOG(LogDreamFX, Display, TEXT("DreamFXValidation %s"), *Report.ToString());
				return false;
			}
		}
		OutErrors.Append(ValidationErrors);
		if (bStrictGpu && bExecutableCurrent && Report.ShaderMap == ECompileCheck::Failed)
		{
			Report.RecoverMissingDiagnostics(*System, Deadline, OutErrors);
		}
		if (BeforeCompile && BeforeCompile->System == Report.System && BeforeCompile->Target == Report.Target
			&& (bIncludingGpuShaders || bStrictGpu))
		{
			Report.AddedShaderErrors = Report.NewShaderErrors(*BeforeCompile);
		}

		FNiagaraExternalEditContext Context(System);
		FNiagaraExt_SystemCompileState State;
		UNiagaraExternalEditUtilities::GetSystemCompileState(System, State, Context);

		// External edit enumerates disabled handles as well. A previous invalid compute
		// script on such a handle must not taint the result of the active scripts.
		if (!Report.DisabledGpuEmitters.IsEmpty() && State.Scripts.RemoveAll([&](const FNiagaraExt_ScriptCompileInfo& Script)
			{
				return !Script.EmitterName.IsNone() && Report.DisabledGpuEmitters.Contains(Script.EmitterName.ToString());
			}) > 0)
		{
			using EStatus = ENiagaraExt_ScriptCompileStatus;
			State.bHasErrors = State.bHasWarnings = false;
			State.bIsStale = State.bIsCompiling;
			bool bHasReadyScript = false;
			for (const FNiagaraExt_ScriptCompileInfo& Script : State.Scripts)
			{
				const EStatus Status = Script.LastCompileStatus;
				State.bHasErrors |= Status == EStatus::Error;
				State.bIsStale |= Status == EStatus::Dirty;
				const bool bWarned = Status == EStatus::UpToDateWithWarnings || Status == EStatus::ComputeUpToDateWithWarnings;
				bHasReadyScript |= Status == EStatus::UpToDate || bWarned;
				State.bHasWarnings |= bWarned;
				for (const FNiagaraExt_CompileEvent& Event : Script.CompileEvents)
				{
					State.bHasWarnings |= Event.Severity == ENiagaraExt_CompileEventSeverity::Warning;
					State.bHasErrors |= Event.Severity == ENiagaraExt_CompileEventSeverity::Error;
				}
			}
			State.AggregateStatus = State.bHasErrors ? EStatus::Error : State.bIsStale ? EStatus::Dirty
				: !bHasReadyScript ? EStatus::Unknown : State.bHasWarnings ? EStatus::UpToDateWithWarnings : EStatus::UpToDate;
		}

		const UEnum* StatusEnum = StaticEnum<ENiagaraExt_ScriptCompileStatus>();
		OutState.StatusName = StatusEnum
			? StatusEnum->GetNameStringByValue(static_cast<int64>(State.AggregateStatus))
			: FString::FromInt(static_cast<int32>(State.AggregateStatus));
		OutState.bHasErrors = State.bHasErrors;
		OutState.bHasWarnings = State.bHasWarnings;
		OutState.bIsStale = State.bIsStale || !bExecutableCurrent;

		for (const FNiagaraExt_ScriptCompileInfo& Script : State.Scripts)
		{
			for (const FNiagaraExt_CompileEvent& Event : Script.CompileEvents)
			{
				FCompileEventInfo Info;
				Info.Severity = static_cast<int32>(Event.Severity);
				Info.Message = Event.Message;
				Info.ShortDescription = Event.ShortDescription;
				Info.EmitterName = Script.EmitterName;
				Info.ScriptName = Script.ScriptName;
				Info.bFromDependency = Event.bFromScriptDependency;
				OutState.Events.Add(MoveTemp(Info));
			}
		}

		const bool bStatusOk =
			State.AggregateStatus == ENiagaraExt_ScriptCompileStatus::UpToDate ||
			State.AggregateStatus == ENiagaraExt_ScriptCompileStatus::UpToDateWithWarnings ||
			State.AggregateStatus == ENiagaraExt_ScriptCompileStatus::ComputeUpToDateWithWarnings;

		if (!bExecutableCurrent)
		{
			OutErrors.Add(FString::Printf(TEXT("Niagara VM data is missing or does not match its source after compilation: %s."),
				*FString::Join(StaleScripts, TEXT(", "))));
		}
		const bool bContextOk = Drain(Context, OutErrors);
		const bool bSucceeded = bContextOk && bStatusOk && !State.bHasErrors
			&& !State.bIsCompiling && !State.bIsStale && bExecutableCurrent && Report.AcceptsCompile();
		Report.bSucceeded = bSucceeded;
		if (!Report.AcceptsCompile())
		{
			OutState.bHasErrors = true;
			if (bStatusOk)
			{
				OutState.StatusName = Report.CpuVm != ECompileCheck::Passed ? TEXT("CpuVmFailed")
					: Report.GpuTranslation == ECompileCheck::Failed ? TEXT("GpuTranslationFailed")
					: TEXT("GpuShaderMapNotValidated");
			}
		}
		if (bStrictGpu || bIncludingGpuShaders || !bSucceeded)
		{
			UE_LOG(LogDreamFX, Display, TEXT("DreamFXValidation %s"), *Report.ToString());
		}
		if (bSucceeded)
		{
			RefreshRendererBindings(System);
		}
		return bSucceeded;
	}

	bool FNiagaraAdapter::CompileAndWait(UNiagaraSystem* System, bool bIncludingGpuShaders,
		FCompileStateInfo& OutState, TArray<FString>& OutErrors)
	{
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot compile a null system."));
			return false;
		}
		RequestCompileAsync(System);
		return WaitAndCollect(System, bIncludingGpuShaders, OutState, OutErrors);
	}

	bool FNiagaraAdapter::IsStackIssueReadingAvailable()
	{
		// GetStackIssues does NOT go through the data-only view model the rest of this API uses. It
		// calls FNiagaraExternalEditContext::GetDiagnosticsSystemViewModel, which deliberately builds a
		// *non*-data-only FNiagaraSystemViewModel so the stack-issue arrays are populated -- and that
		// path runs the full detail-customisation machinery, which constructs Slate widgets
		// (FNiagaraUserParameterBindingCustomization::CustomizeHeader -> SComboButton). With no Slate
		// application there is nothing to construct against and the process dies.
		//
		// So this one function is editor-only, unlike every other call in this file. Headless builds
		// fall back to compile events, which carry the errors that actually matter for a CI gate.
#if !DREAMFX_HAS_NIAGARA_EXTERNAL_EDIT
		// And on an engine without the API at all, the compatibility layer does not reproduce it: the
		// second, non-data-only view model it would need is the most expensive object in that layer,
		// for a read every caller already treats as optional. Answering no here is what keeps that an
		// honest "unavailable" rather than a quietly empty issue list.
		return false;
#else
		return !IsRunningCommandlet() && FSlateApplication::IsInitialized();
#endif
	}

	bool FNiagaraAdapter::GetStackIssues(UNiagaraSystem* System, TArray<FStackIssueInfo>& OutIssues, TArray<FString>& OutErrors)
	{
		if (System == nullptr)
		{
			OutErrors.Add(TEXT("Cannot read stack issues from a null system."));
			return false;
		}

		if (!IsStackIssueReadingAvailable())
		{
			return false;
		}

		FNiagaraExternalEditContext Context(System);
		FNiagaraExt_StackIssues Issues;
		UNiagaraExternalEditUtilities::GetStackIssues(System, Issues, Context);

		for (const FNiagaraExt_StackIssue& Issue : Issues.Issues)
		{
			if (Issue.bIsDismissed)
			{
				continue;
			}
			FStackIssueInfo Info;
			Info.Severity = static_cast<int32>(Issue.Severity);
			Info.ShortDescription = Issue.ShortDescription;
			Info.LongDescription = Issue.LongDescription;
			Info.DisplayPath = Issue.StackDisplayPath;
			Info.EmitterName = Issue.Location.EmitterName;
			Info.ScriptName = Issue.Location.ScriptName;
			Info.ModuleName = Issue.Location.ModuleName;
			OutIssues.Add(MoveTemp(Info));
		}

		return Drain(Context, OutErrors);
	}

	// -------------------------------------------------------------------------------------------
	// Naming helpers
	// -------------------------------------------------------------------------------------------

	namespace
	{
		bool ScriptUsageForStack(EStackKind Kind, ENiagaraScriptUsage& OutUsage)
		{
			switch (Kind)
			{
			case EStackKind::SystemSpawn:    OutUsage = ENiagaraScriptUsage::SystemSpawnScript;    return true;
			case EStackKind::SystemUpdate:   OutUsage = ENiagaraScriptUsage::SystemUpdateScript;   return true;
			case EStackKind::EmitterSpawn:   OutUsage = ENiagaraScriptUsage::EmitterSpawnScript;   return true;
			case EStackKind::EmitterUpdate:  OutUsage = ENiagaraScriptUsage::EmitterUpdateScript;  return true;
			case EStackKind::ParticleSpawn:  OutUsage = ENiagaraScriptUsage::ParticleSpawnScript;  return true;
			case EStackKind::ParticleUpdate: OutUsage = ENiagaraScriptUsage::ParticleUpdateScript; return true;
			// The zero-usage-id event stack: addressable through the same reference machinery as the
			// six main stacks, because its usage id is the one the references hard-code.
			case EStackKind::EventHandler:   OutUsage = ENiagaraScriptUsage::ParticleEventScript;  return true;
			// The stage stack borrows the same zero id as a TIME SLICE (one stage at a time,
			// Begin/EndSimulationStageEdit) rather than an identity.
			case EStackKind::SimulationStage: OutUsage = ENiagaraScriptUsage::ParticleSimulationStageScript; return true;
			default: return false;
			}
		}
	}

	FString FScriptVersion::ToStampString() const
	{
		return FString::Printf(TEXT("%d.%d:%s"), Major, Minor, *Guid.ToString(EGuidFormats::Digits));
	}

	bool FScriptVersion::FromStampString(const FString& Text, FScriptVersion& OutVersion)
	{
		FString Numbers;
		FString GuidText;
		if (!Text.Split(TEXT(":"), &Numbers, &GuidText))
		{
			return false;
		}

		FString MajorText;
		FString MinorText;
		if (!Numbers.Split(TEXT("."), &MajorText, &MinorText))
		{
			return false;
		}

		OutVersion.Major = FCString::Atoi(*MajorText);
		OutVersion.Minor = FCString::Atoi(*MinorText);
		return FGuid::ParseExact(GuidText, EGuidFormats::Digits, OutVersion.Guid);
	}

	FScriptVersion FNiagaraAdapter::GetScriptVersion(const UNiagaraScript* Asset)
	{
		FScriptVersion Version;
		if (Asset == nullptr)
		{
			return Version;
		}

		const FNiagaraAssetVersion Exposed = Asset->GetExposedVersion();
		Version.Major = Exposed.MajorVersion;
		Version.Minor = Exposed.MinorVersion;
		Version.Guid = Exposed.VersionGuid;
		Version.bVersioningEnabled = Asset->IsVersioningEnabled();
		return Version;
	}

	namespace
	{
		/** The one graph an emitter's (or the system's) stacks are all built out of. */
		UNiagaraGraph* GraphForAddress(const FStackAddress& Address)
		{
			if (Address.System == nullptr)
			{
				return nullptr;
			}

			UNiagaraScriptSourceBase* SourceBase = nullptr;
			if (Address.EmitterName.IsNone())
			{
				// Both system-scope stacks live in the system script's source.
				if (UNiagaraScript* SystemScript = Address.System->GetSystemSpawnScript())
				{
					SourceBase = SystemScript->GetLatestSource();
				}
			}
			else
			{
				for (const FNiagaraEmitterHandle& Handle : Address.System->GetEmitterHandles())
				{
					if (Handle.GetName() != Address.EmitterName)
					{
						continue;
					}
					if (const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData())
					{
						SourceBase = Data->GraphSource;
					}
					break;
				}
			}

			UNiagaraScriptSource* Source = Cast<UNiagaraScriptSource>(SourceBase);
			return Source != nullptr ? Source->NodeGraph : nullptr;
		}

		/**
		 * The function-call node a module reference addresses.
		 *
		 * Matched on GetFunctionName(), which is the same comparison the external edit API makes when
		 * it resolves a FNiagaraExt_StackItemReference -- so a name that addressed a module there
		 * addresses the same node here. Names are unique within a graph (Niagara appends 001, 002 to
		 * keep them so), which is why a whole-graph scan needs no stack ordering.
		 */
		UNiagaraNodeFunctionCall* FindModuleNode(const FStackAddress& ModuleAddress)
		{
			UNiagaraGraph* Graph = GraphForAddress(ModuleAddress);
			if (Graph == nullptr || ModuleAddress.ModuleName.IsNone())
			{
				return nullptr;
			}

			const FString Wanted = ModuleAddress.ModuleName.ToString();
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				UNiagaraNodeFunctionCall* Call = Cast<UNiagaraNodeFunctionCall>(Node);
				if (Call != nullptr && Call->GetFunctionName() == Wanted)
				{
					return Call;
				}
			}
			return nullptr;
		}

		FScriptVersion ToScriptVersion(const FNiagaraAssetVersion& Version, bool bVersioningEnabled)
		{
			FScriptVersion Out;
			Out.Major = Version.MajorVersion;
			Out.Minor = Version.MinorVersion;
			Out.Guid = Version.VersionGuid;
			Out.bVersioningEnabled = bVersioningEnabled;
			return Out;
		}
	}

	void FNiagaraAdapter::ReconcileCompiledInputs(UNiagaraSystem& System, const TMap<FName, TSet<FName>>& DynamicInputs)
	{
		FOpTimer OpTimer(TEXT("ReconcileCompiledInputs"));
		// Async compilation retains parameters that are absent from its digested graph
		// (including disabled modules). Prepare from the *editor* graph, as Niagara does
		// when a view model opens, to reconcile renamed nodes and dependent script copies.
		System.PrepareRapidIterationParametersForCompilation();

		// A module can still have the same input after the author has replaced its
		// literal with a dynamic input. In that case the name is valid and survives
		// preparation. Remove it only when BOTH the plan and a connected override pin
		// say the value comes from another node. Keep the child node's own constants.
		TSet<FName> Shadowed;
		for (const auto& Pair : DynamicInputs)
		{
			UNiagaraGraph* Graph = GraphForAddress(FStackAddress(&System).WithEmitter(Pair.Key));
			if (!Graph) { continue; }
			const FString Prefix = Pair.Key.IsNone() ? TEXT("Constants.") :
				TEXT("Constants.") + Pair.Key.ToString() + TEXT(".");
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				static const FName MapSet(TEXT("NiagaraNodeParameterMapSet"));
				if (!Node || Node->GetClass()->GetFName() != MapSet) { continue; }
				for (const UEdGraphPin* Pin : Node->Pins)
				{
					if (Pin && Pin->Direction == EGPD_Input && !Pin->bOrphanedPin && Pin->LinkedTo.Num() == 1
						&& Pin->LinkedTo[0] && Pair.Value.Contains(Pin->PinName)
						&& Cast<UNiagaraNodeFunctionCall>(Pin->LinkedTo[0]->GetOwningNode()))
					{
						Shadowed.Add(FName(*(Prefix + Pin->PinName.ToString())));
					}
				}
			}
		}
		if (Shadowed.IsEmpty()) { return; }

		TArray<UNiagaraScript*> Scripts { System.GetSystemSpawnScript(), System.GetSystemUpdateScript() };
		for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
		{
			if (Handle.GetIsEnabled() && Handle.GetEmitterData())
			{
				TArray<UNiagaraScript*> Owned;
				Handle.GetEmitterData()->GetScripts(Owned, false, true);
				Scripts.Append(Owned);
			}
		}
		for (UNiagaraScript* Script : Scripts)
		{
			if (!Script) { continue; }
			TArray<FNiagaraVariableBase> Obsolete;
			for (const FNiagaraVariableWithOffset& Constant : Script->RapidIterationParameters.ReadParameterVariables())
			{
				if (Shadowed.Contains(Constant.GetName())) { Obsolete.Add(Constant); }
			}
			if (Obsolete.IsEmpty()) { continue; }
			Script->Modify();
			for (const FNiagaraVariableBase& Constant : Obsolete)
			{
				Script->RapidIterationParameters.RemoveParameter(Constant);
			}
		}
	}

	void FNiagaraAdapter::CollectIfHeavy(bool bIncludeObjectCountGate)
	{
		constexpr uint64 CollectAboveBytes = 6ull * 1024 * 1024 * 1024;
		constexpr uint64 GrowthSinceLastCollectBytes = 2ull * 1024 * 1024 * 1024;

		// The object COUNT is a second, independent ceiling. A stock-engine tree build died at the
		// editor's 25M UObject cap with physical memory never crossing the byte gate: without the
		// fast-edit engine exports every operation rebuilds view models, and their debris is
		// millions of tiny objects, not gigabytes -- a full hour with zero collections.
		//
		// The count gate is only armed at FILE BOUNDARIES (the commandlet's per-source loop, the
		// decompiler's per-system loop). Armed mid-pipeline it made stock builds nondeterministic:
		// a full purge landing between a switch write and the input that switch reveals left the
		// rebuilt view judging the input hidden -- the same source built green or red run to run,
		// on byte-identical exports. A single system's own growth is a few million objects, so
		// boundary collections keep the 25M cap comfortably out of reach without ever purging a
		// build in flight. The byte gate stays live mid-pipeline as it always was -- on the Moon
		// engine, whose contexts survive it; on stock it does not fire in practice.
		constexpr int32 CollectAboveLiveObjects = 8 * 1024 * 1024;
		constexpr int32 GrowthSinceLastCollectObjects = 2 * 1024 * 1024;

		// What the last collection left behind. The threshold alone is not a stopping condition: a
		// build of the four content packs sits at roughly 8 GB of live, reachable assets, so it is
		// permanently over any fixed threshold and collected on every single call -- a full purge per
		// module, which turned a rebuild into hours of `Compacting FUObjectHashTables`. Collecting
		// again only after the process has grown *since the last collection* is what makes this a
		// ceiling rather than a treadmill.
		static uint64 UsedAfterLastCollect = 0;
		static int32 LiveAfterLastCollect = 0;

		const uint64 Used = FPlatformMemory::GetStats().UsedPhysical;
		const int32 Live = GUObjectArray.GetObjectArrayNumMinusAvailable();

		const bool bBytesHeavy = Used > CollectAboveBytes
			&& (UsedAfterLastCollect == 0 || Used >= UsedAfterLastCollect + GrowthSinceLastCollectBytes);
		const bool bCountHeavy = bIncludeObjectCountGate && Live > CollectAboveLiveObjects
			&& (LiveAfterLastCollect == 0 || Live >= LiveAfterLastCollect + GrowthSinceLastCollectObjects);
		if (!bBytesHeavy && !bCountHeavy)
		{
			return;
		}

		// A read scope holds a raw pointer to its shared context across many calls, so a
		// collection under one waits for it to close. Write-scope contexts are DROPPED before
		// collecting instead: in a commandlet nothing GC-roots the view models a kept context
		// holds -- the editor UI that would is not running -- so collecting around a live one
		// guts its stack view, and the next write reads empty ("hidden by static-switch" on an
		// input its switch had revealed; measured on the stock vehicle, where the same source
		// line built green or red depending on where the collection landed). Dropping first
		// turns that into the ordinary epoch boundary every caller already pays correctly, and
		// hands the collector the largest debris pile there is. Safe because every call site
		// sits between adapter calls, where no FEditContext holder is alive.
		if (GReadScopedSystems.Num() > 0)
		{
			return;
		}
		TArray<UNiagaraSystem*> KeptSystems;
		GSharedContexts.GetKeys(KeptSystems);
		for (UNiagaraSystem* KeptSystem : KeptSystems)
		{
			DropSharedContext(KeptSystem);
		}

		// What goes is exactly the view-model debris: the assets being read or written are reachable
		// from their packages, and the schema probe holds its own root.
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge=*/true);
		UsedAfterLastCollect = FPlatformMemory::GetStats().UsedPhysical;
		LiveAfterLastCollect = GUObjectArray.GetObjectArrayNumMinusAvailable();
	}

	void FNiagaraAdapter::RefreshCurveLookupTables(UNiagaraSystem* System)
	{
		FOpTimer OpTimer(TEXT("RefreshCurveLookupTables"));
#if WITH_EDITORONLY_DATA
		if (System == nullptr)
		{
			return;
		}

		// Collected first, mutated after. UpdateLUT is not a pure recompute: with bExposeCurve set
		// it CREATES the exposed curve object, and creating a UObject inside ForEachObjectWithOuter
		// is a fatal hash-table modification (UObjectHash.cpp FindOrAdd; measured on the stock
		// vehicle the first time an exposed curve actually travelled through a rebuild).
		TArray<UNiagaraDataInterfaceCurveBase*> Curves;
		ForEachObjectWithOuter(System->GetOutermost(),
			[&Curves](UObject* Object)
			{
				if (UNiagaraDataInterfaceCurveBase* Curve = Cast<UNiagaraDataInterfaceCurveBase>(Object))
				{
					Curves.Add(Curve);
				}
			},
#if UE_VERSION_OLDER_THAN(5, 8, 0)
			// The flags enum is 5.8's spelling of this argument; before it the same parameter is the
			// plain bool it has always defaulted to. Passed explicitly either way so the intent is on
			// the page rather than in a default.
			/*bIncludeNestedObjects=*/true);
#else
			EGetObjectsFlags::IncludeNestedObjects);
#endif

		const int32 Refreshed = Curves.Num();
		for (UNiagaraDataInterfaceCurveBase* Curve : Curves)
		{
			Curve->UpdateLUT();
		}

		if (Refreshed > 0)
		{
			UE_LOG(LogDreamFX, Verbose, TEXT("  rebaked %d curve lookup table(s) on '%s'"),
				Refreshed, *System->GetName());
		}
#endif
	}

	TArray<FScriptVersion> FNiagaraAdapter::GetAvailableScriptVersions(const UNiagaraScript* Asset)
	{
		TArray<FScriptVersion> Versions;
		if (Asset == nullptr)
		{
			return Versions;
		}

		const bool bVersioningEnabled = Asset->IsVersioningEnabled();
		for (const FNiagaraAssetVersion& Version : Asset->GetAllAvailableVersions())
		{
			Versions.Add(ToScriptVersion(Version, bVersioningEnabled));
		}
		return Versions;
	}

	bool FNiagaraAdapter::GetModuleScriptVersion(const FStackAddress& ModuleAddress, FScriptVersion& OutVersion,
		TArray<FString>& OutErrors)
	{
		UNiagaraNodeFunctionCall* Node = FindModuleNode(ModuleAddress);
		if (Node == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("No module node named '%s' was found in the graph."),
				*ModuleAddress.ModuleName.ToString()));
			return false;
		}

		UNiagaraScript* Script = Node->FunctionScript;
		if (Script == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("Module '%s' has no script asset."),
				*ModuleAddress.ModuleName.ToString()));
			return false;
		}

		// An asset that never opted into versioning has one implicit version and a node that carries
		// no guid for it. Reporting the exposed version keeps every caller on one code path.
		if (!Script->IsVersioningEnabled() || !Node->SelectedScriptVersion.IsValid())
		{
			OutVersion = GetScriptVersion(Script);
			return true;
		}

		const FVersionedNiagaraScriptData* Data = Script->GetScriptData(Node->SelectedScriptVersion);
		if (Data == nullptr)
		{
			OutErrors.Add(FString::Printf(
				TEXT("Module '%s' is bound to a script version that '%s' no longer offers."),
				*ModuleAddress.ModuleName.ToString(), *Script->GetName()));
			return false;
		}

		OutVersion = ToScriptVersion(Data->Version, /*bVersioningEnabled=*/true);
		return true;
	}

	bool FNiagaraAdapter::SetModuleScriptVersion(const FStackAddress& ModuleAddress, const FGuid& VersionGuid,
		TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("SetModuleScriptVersion"));
		UNiagaraNodeFunctionCall* Node = FindModuleNode(ModuleAddress);
		if (Node == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("No module node named '%s' was found in the graph."),
				*ModuleAddress.ModuleName.ToString()));
			return false;
		}

		if (Node->FunctionScript == nullptr || Node->FunctionScript->GetScriptData(VersionGuid) == nullptr)
		{
			OutErrors.Add(FString::Printf(
				TEXT("Module '%s' cannot be moved to that script version: its asset does not offer one with that identity."),
				*ModuleAddress.ModuleName.ToString()));
			return false;
		}

		if (Node->SelectedScriptVersion == VersionGuid)
		{
			return true;
		}

		// Structural, and about as structural as it gets: a version change is exactly a change to
		// which inputs the module has. Placed after the early-outs above so a no-op rebind does not
		// throw away a perfectly good epoch -- and skipped for a module the shared context has not
		// seen yet (a deferred add's, versioned before its batch refreshes the stack), which leaves
		// nothing in the context to go stale.
		UNiagaraStackModuleItem* SeenItem = nullptr;
		TOptional<FEpochGuard> Epoch;
		if (FindModuleInSharedContext(ModuleAddress, SeenItem) != EModuleInContext::Pending)
		{
			Epoch.Emplace(ModuleAddress.System);
		}

		// The graph-side sequence, not the stack-side one: FNiagaraFunctionCallNodeDetails::
		// SwitchToVersion is the same situation as this -- a version changed on the node rather than
		// through a stack view model -- and it skips the Python upgrade scripts for the same reason
		// DreamFX must ("we don't need to remap any inputs"): every input is written from source
		// immediately afterwards, so remapping produces work that is then overwritten.
		FNiagaraScriptVersionUpgradeContext UpgradeContext;
		UpgradeContext.bSkipPythonScript = true;

		Node->ChangeScriptVersion(VersionGuid, UpgradeContext, /*bShowNotesInStack=*/false);

		// Load-bearing, and the reason the first attempt at this reported a module with no static
		// switch selectors and two pins called `ScaleRGB`: ChangeScriptVersion records the choice and
		// drops override pins, but the node's own pin set is still the one it derived from the version
		// it had. Refreshing is what re-derives it, and until it runs every topology read describes a
		// module that is half one version and half the other.
		Node->RefreshFromExternalChanges();
		return true;
	}

	bool FNiagaraAdapter::SetStaticSwitchByPin(const FStackAddress& ModuleAddress, FName SwitchVariableName,
		const FInputValue& Value, bool& bOutNotASwitch, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("SetStaticSwitchByPin"));
		bOutNotASwitch = false;

		UNiagaraNodeFunctionCall* Node = FindModuleNode(ModuleAddress);
		const UEdGraphSchema_Niagara* Schema = GetDefault<UEdGraphSchema_Niagara>();
		UNiagaraGraph* CalledGraph = Node != nullptr ? Node->GetCalledGraph() : nullptr;
		if (Node == nullptr || Schema == nullptr || CalledGraph == nullptr)
		{
			// Not an error: every depth-one input asks this question, and plenty of them address
			// something that is not a module function call with a graph behind it.
			bOutNotASwitch = true;
			return false;
		}

		// UNiagaraNodeFunctionCall::FindStaticSwitchInputPin is public but unexported, so its two steps
		// are repeated here: the switch set comes from the *called* graph -- the pin's own type does not
		// carry the static flag, which is what made the first attempt find nothing -- and the pin on the
		// node is named after the variable.
		TArray<UEdGraphPin*> InputPins;
		Node->GetInputPins(InputPins);

		UEdGraphPin* SwitchPin = nullptr;
		FNiagaraTypeDefinition SwitchType;
		const TArray<FNiagaraVariable> SwitchVariables = CalledGraph->FindStaticSwitchInputs();
		for (const FNiagaraVariable& SwitchVariable : SwitchVariables)
		{
			if (!SwitchVariable.GetName().IsEqual(SwitchVariableName))
			{
				continue;
			}
			for (UEdGraphPin* Pin : InputPins)
			{
				if (Pin != nullptr && SwitchVariableName.IsEqual(Pin->GetFName()))
				{
					SwitchPin = Pin;
					SwitchType = SwitchVariable.GetType();
					break;
				}
			}
			break;
		}

		if (SwitchPin == nullptr)
		{
			// The module declares no switch by this name, which is the ordinary answer for an ordinary
			// input. The caller writes it the normal way.
			//
			// -DreamFXTraceSwitchLookup prints what the module declares, and its node's pins, against
			// what was asked for. It exists because an input can be static-typed to the engine and
			// still be absent from both: a `Module.X` parameter whose type carries the static flag is
			// not a switch node, so its override pin sits on the map-set node instead -- the other
			// home SetLocalValue names. Printing all three sides is what told those apart from a plain
			// name mismatch, and the declared list agreeing with the pin list is what ruled out the
			// called graph being the wrong one.
			if (FParse::Param(FCommandLine::Get(), TEXT("DreamFXTraceSwitchLookup")))
			{
				TArray<FString> Declared;
				for (const FNiagaraVariable& SwitchVariable : SwitchVariables)
				{
					Declared.Add(SwitchVariable.GetName().ToString());
				}
				TArray<FString> PinNames;
				for (const UEdGraphPin* Pin : InputPins)
				{
					if (Pin != nullptr) { PinNames.Add(Pin->GetFName().ToString()); }
				}
				UE_LOG(LogDreamFX, Warning,
					TEXT("[switch-trace] module '%s' wanted '%s' | declares: %s | pins: %s"),
					*ModuleAddress.ModuleName.ToString(), *SwitchVariableName.ToString(),
					Declared.Num() > 0 ? *FString::Join(Declared, TEXT(", ")) : TEXT("(none)"),
					PinNames.Num() > 0 ? *FString::Join(PinNames, TEXT(", ")) : TEXT("(none)"));
			}
			bOutNotASwitch = true;
			return false;
		}

		// A linked value never goes near the API rail: SetLinkedParameterValue would find this very
		// pin first and CastChecked its owner as a parameter map set -- appError, process gone
		// -- a legal source file killing the editor. Resolved against the default binding instead: equal
		// is a no-op (nothing to write, the module provides it), different is a worded refusal
		// (the engine has no call-site mechanism for it -- measured, see LinkStaticSwitchPin).
		if (Value.Mode == EInputValueMode::Linked)
		{
			return LinkStaticSwitchPin(*Node, *CalledGraph, SwitchVariableName, Value.LinkedVariable, OutErrors);
		}

		FString PinDefaultValue;
		if (!EncodeStaticPinDefault(SwitchType, SwitchVariableName, Value, PinDefaultValue, OutErrors))
		{
			return false;
		}

		SwitchPin->Modify();
		if (SwitchPin->LinkedTo.Num() > 0)
		{
			// A literal replacing a link: the wire must go, or the default is dead text.
			SwitchPin->BreakAllPinLinks();
		}
		SwitchPin->DefaultValue = PinDefaultValue;
		Node->MarkNodeRequiresSynchronization(TEXT("DreamFX static switch write"), /*bRaiseGraphNeedsRecompile=*/true);
		return true;
	}

	bool FNiagaraAdapter::SetStaticInputByOverridePin(const FStackAddress& ModuleAddress, FName InputName,
		const FNiagaraTypeDefinition& InputType, const FInputValue& Value, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("SetStaticInputByOverridePin"));

		UNiagaraNodeFunctionCall* Node = FindModuleNode(ModuleAddress);
		if (Node == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("No module node named '%s' to write a static input on."),
				*ModuleAddress.ModuleName.ToString()));
			return false;
		}

		FString PinDefaultValue;
		if (!EncodeStaticPinDefault(InputType, InputName, Value, PinDefaultValue, OutErrors))
		{
			return false;
		}

		// An override pin's name is namespaced by the function call it belongs to -- that equality is
		// literally what IsOverridePinForFunction tests. The name goes through unchanged, spaces and
		// all, because Niagara input names are not identifiers.
		const FNiagaraParameterHandle AliasedHandle(FName(*Node->GetFunctionName()), InputName);

		// One exported call does the whole chain: find the override pin, and failing that create the
		// override parameter map set node, hang a typed pin on it and name it. The two GUIDs are the
		// script-variable binding and a preferred node id; both are only consulted when valid, so an
		// invalid one means "no opinion".
		UEdGraphPin& OverridePin = FNiagaraStackGraphUtilities::GetOrCreateStackFunctionInputOverridePin(
			*Node, AliasedHandle, InputType, FGuid(), FGuid());

		OverridePin.Modify();
		OverridePin.DefaultValue = PinDefaultValue;

		// The pin belongs to the override node, not to the module -- that node is what has to be told.
		if (UNiagaraNode* OwningNode = Cast<UNiagaraNode>(OverridePin.GetOwningNode()))
		{
			OwningNode->MarkNodeRequiresSynchronization(TEXT("DreamFX static input write"),
				/*bRaiseGraphNeedsRecompile=*/true);
		}
		return true;
	}

	bool FNiagaraAdapter::RenameModule(const FStackAddress& ModuleAddress, const FString& NewName,
		TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("RenameModule"));

		UNiagaraNodeFunctionCall* Node = FindModuleNode(ModuleAddress);
		if (Node == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("No module node named '%s' to rename."),
				*ModuleAddress.ModuleName.ToString()));
			return false;
		}
		if (Node->GetFunctionName() == NewName)
		{
			return true;
		}

		// A birth rename only: the caller renames the node right after AddModule, inside the
		// deferred-refresh batch, while nothing has been materialized against the engine-assigned
		// name -- no rapid iteration parameters, no override pins, no referencing links. At that
		// moment the name is one UPROPERTY string, and writing it is the whole rename. (The stack
		// UI's mid-life rename has to drag RenameReferencingParameters behind it; a freshly added
		// node has no referencing parameters to drag.) FunctionDisplayName is a private UPROPERTY
		// and SuggestName is unexported, hence the reflection write.
		FStrProperty* NameProperty = CastField<FStrProperty>(
			Node->GetClass()->FindPropertyByName(TEXT("FunctionDisplayName")));
		if (NameProperty == nullptr)
		{
			OutErrors.Add(TEXT("UNiagaraNodeFunctionCall no longer has a FunctionDisplayName string property -- the engine's node naming moved."));
			return false;
		}

		// As for a version change: a module the shared context has not seen yet leaves nothing to
		// go stale.
		UNiagaraStackModuleItem* SeenItem = nullptr;
		TOptional<FEpochGuard> Epoch;
		if (FindModuleInSharedContext(ModuleAddress, SeenItem) != EModuleInContext::Pending)
		{
			Epoch.Emplace(ModuleAddress.System);
		}

		// Regeneration renames into a graph that still holds the PREVIOUS build's nodes: stacks
		// are cleared one at a time, so a stale twin bearing the wanted name can sit in a stack
		// whose clear has not run yet. Left alone, every later by-name lookup -- the static switch
		// pin write above all -- finds whichever twin the graph order offers, writes onto the
		// stale one, and the clear then deletes the write. (Measured: two of Ninja's four
		// GetTransients switches landed on 3-hour-old wreckage and compiled as false.) The squatter
		// is this build's own doomed content, so it is evicted to a throwaway name rather than
		// deleted -- its own stack's clear owns the deletion.
		int32 EvictIndex = 0;
		if (UNiagaraGraph* Graph = Node->GetNiagaraGraph())
		{
			for (UEdGraphNode* GraphNode : Graph->Nodes)
			{
				UNiagaraNodeFunctionCall* Other = Cast<UNiagaraNodeFunctionCall>(GraphNode);
				if (Other == nullptr || Other == Node || Other->GetFunctionName() != NewName)
				{
					continue;
				}
				Other->Modify();
				NameProperty->SetPropertyValue(NameProperty->ContainerPtrToValuePtr<void>(Other),
					FString::Printf(TEXT("%s_dfxevicted%d"), *NewName, EvictIndex++));
			}
		}

		Node->Modify();
		NameProperty->SetPropertyValue(NameProperty->ContainerPtrToValuePtr<void>(Node), NewName);
		Node->MarkNodeRequiresSynchronization(TEXT("DreamFX module rename"),
			/*bRaiseGraphNeedsRecompile=*/true);
		return true;
	}

	bool FNiagaraAdapter::SetDynamicInputAtVersion(const FStackAddress& InputAddress, UNiagaraScript* DynamicInput,
		const FGuid& VersionGuid, TArray<FString>& OutErrors)
	{
		FOpTimer OpTimer(TEXT("SetDynamicInputAtVersion"));
		if (DynamicInput == nullptr)
		{
			OutErrors.Add(TEXT("Cannot write a null dynamic input."));
			return false;
		}

		UNiagaraGraph* Graph = GraphForAddress(InputAddress);
		if (Graph == nullptr || !VersionGuid.IsValid())
		{
			// No graph to inspect, or nothing to pin: an ordinary write, which is what an unversioned
			// dynamic input and a hand-written call both want.
			return SetInput(InputAddress, FInputValue::MakeDynamicInput(DynamicInput), OutErrors);
		}

		// The inner SetInput ends the epoch on its own (a dynamic input write creates a node), but this
		// function keeps mutating afterwards -- ChangeScriptVersion re-derives the new node's pins. The
		// guard covers that tail as well, so the epoch ends when the whole operation is finished
		// rather than in the middle of it.
		FEpochGuard Epoch(InputAddress.System);

		TSet<const UEdGraphNode*> Before;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			Before.Add(Node);
		}

		if (!SetInput(InputAddress, FInputValue::MakeDynamicInput(DynamicInput), OutErrors))
		{
			return false;
		}

		UNiagaraNodeFunctionCall* Created = nullptr;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (Before.Contains(Node))
			{
				continue;
			}
			UNiagaraNodeFunctionCall* Call = Cast<UNiagaraNodeFunctionCall>(Node);
			if (Call != nullptr && Call->FunctionScript == DynamicInput)
			{
				Created = Call;
				break;
			}
		}

		if (Created == nullptr)
		{
			// The write succeeded but nothing new calls this script, which happens when the input
			// already held this very dynamic input. Reported rather than silently ignored: the caller
			// asked for a version and did not get one.
			OutErrors.Add(FString::Printf(
				TEXT("Wrote dynamic input '%s', but no new call node appeared, so its script version could not be set."),
				*DynamicInput->GetName()));
			return false;
		}

		if (Created->FunctionScript->GetScriptData(VersionGuid) == nullptr)
		{
			OutErrors.Add(FString::Printf(
				TEXT("Dynamic input '%s' does not offer a script version with that identity."),
				*DynamicInput->GetName()));
			return false;
		}

		FNiagaraScriptVersionUpgradeContext UpgradeContext;
		UpgradeContext.bSkipPythonScript = true;
		Created->ChangeScriptVersion(VersionGuid, UpgradeContext, /*bShowNotesInStack=*/false);
		Created->RefreshFromExternalChanges();
		return true;
	}

	bool FNiagaraAdapter::GetDynamicInputScriptVersion(const FStackAddress& EmitterAddress,
		const UNiagaraScript* DynamicInput, FScriptVersion& OutVersion, TArray<FString>& OutErrors)
	{
		if (DynamicInput == nullptr)
		{
			OutErrors.Add(TEXT("Cannot read the version of a null dynamic input."));
			return false;
		}

		if (!DynamicInput->IsVersioningEnabled())
		{
			OutVersion = GetScriptVersion(DynamicInput);
			return true;
		}

		UNiagaraGraph* Graph = GraphForAddress(EmitterAddress);
		if (Graph == nullptr)
		{
			OutErrors.Add(TEXT("No graph to read dynamic input versions from."));
			return false;
		}

		bool bFound = false;
		FGuid Agreed;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			const UNiagaraNodeFunctionCall* Call = Cast<UNiagaraNodeFunctionCall>(Node);
			if (Call == nullptr || Call->FunctionScript.Get() != DynamicInput)
			{
				continue;
			}

			const FGuid Selected = Call->SelectedScriptVersion.IsValid()
				? Call->SelectedScriptVersion
				: DynamicInput->GetExposedVersion().VersionGuid;

			if (!bFound)
			{
				Agreed = Selected;
				bFound = true;
				continue;
			}
			if (Agreed != Selected)
			{
				OutErrors.Add(FString::Printf(
					TEXT("'%s' is called at more than one script version in this emitter, so no single version describes it."),
					*DynamicInput->GetName()));
				return false;
			}
		}

		if (!bFound)
		{
			OutErrors.Add(FString::Printf(TEXT("No call to '%s' was found in this emitter's graph."),
				*DynamicInput->GetName()));
			return false;
		}

		const FVersionedNiagaraScriptData* Data = DynamicInput->GetScriptData(Agreed);
		if (Data == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("'%s' is bound to a script version it no longer offers."),
				*DynamicInput->GetName()));
			return false;
		}

		OutVersion = ToScriptVersion(Data->Version, /*bVersioningEnabled=*/true);
		return true;
	}

	FName FNiagaraAdapter::ScriptNameForStack(EStackKind Kind)
	{
		ENiagaraScriptUsage Usage;
		if (!ScriptUsageForStack(Kind, Usage))
		{
			return NAME_None;
		}

		// Reflection rather than a literal: the API resolves ScriptName through
		// StaticEnum<ENiagaraScriptUsage>()->GetValueByName, so deriving the spelling from the same
		// table means a rename upstream cannot silently desynchronise the two.
		const UEnum* UsageEnum = StaticEnum<ENiagaraScriptUsage>();
		return UsageEnum ? UsageEnum->GetNameByValue(static_cast<int64>(Usage)) : NAME_None;
	}

	bool FNiagaraAdapter::StackForScriptName(FName ScriptName, EStackKind& OutKind)
	{
		static const EStackKind AllKinds[] =
		{
			EStackKind::SystemSpawn, EStackKind::SystemUpdate,
			EStackKind::EmitterSpawn, EStackKind::EmitterUpdate,
			EStackKind::ParticleSpawn, EStackKind::ParticleUpdate,
			EStackKind::EventHandler, EStackKind::SimulationStage,
		};

		// The API is not consistent about which spelling it uses: writes take the qualified name
		// ("ENiagaraScriptUsage::EmitterUpdateScript") while GetEmitterTopology reports the short one
		// ("EmitterUpdateScript"). Accepting both is the only way a read-then-write round trip works.
		FString Short = ScriptName.ToString();
		int32 ColonIndex;
		if (Short.FindLastChar(TEXT(':'), ColonIndex))
		{
			Short = Short.RightChop(ColonIndex + 1);
		}

		for (EStackKind Kind : AllKinds)
		{
			FString Candidate = ScriptNameForStack(Kind).ToString();
			int32 CandidateColon;
			if (Candidate.FindLastChar(TEXT(':'), CandidateColon))
			{
				Candidate = Candidate.RightChop(CandidateColon + 1);
			}
			if (Candidate == Short)
			{
				OutKind = Kind;
				return true;
			}
		}
		return false;
	}

	UClass* FNiagaraAdapter::FindRendererClass(const FString& TypeName)
	{
		// Discovered by reflection rather than a fixed table so renderers added by other plugins get
		// DSL support for free -- which is the whole point of L8's schema-driven property block.
		const FString Trimmed = TypeName.TrimStartAndEnd();
		const FString Candidate = FString::Printf(TEXT("Niagara%sProperties"), *Trimmed);

		for (TObjectIterator<UClass> ClassIterator; ClassIterator; ++ClassIterator)
		{
			UClass* Class = *ClassIterator;
			if (!Class->IsChildOf(UNiagaraRendererProperties::StaticClass())
				|| Class == UNiagaraRendererProperties::StaticClass()
				|| Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists))
			{
				continue;
			}

			const FString ClassName = Class->GetName();
			if (ClassName.Equals(Candidate, ESearchCase::IgnoreCase)
				|| ClassName.Equals(Trimmed, ESearchCase::IgnoreCase)
				|| ClassName.Equals(FString::Printf(TEXT("%sProperties"), *Trimmed), ESearchCase::IgnoreCase))
			{
				return Class;
			}
		}
		return nullptr;
	}

	FString FNiagaraAdapter::RendererTypeNameForClass(const UClass* Class)
	{
		if (Class == nullptr)
		{
			return FString();
		}

		FString Name = Class->GetName();
		Name.RemoveFromStart(TEXT("Niagara"), ESearchCase::CaseSensitive);
		Name.RemoveFromEnd(TEXT("Properties"), ESearchCase::CaseSensitive);
		return Name;
	}

	bool FNiagaraAdapter::GetArrayElementReferenceField(const UClass* RendererClass,
		const FString& JsonPropertyName, FString& OutReferenceField, FString& OutElementDefaultsJson,
		TArray<FString>& OutErrors)
	{
		if (RendererClass == nullptr)
		{
			OutErrors.Add(TEXT("Cannot inspect a property on a null renderer class."));
			return false;
		}

		// The blob's keys are UE's JSON spelling of the UPROPERTY name -- first character lowercased,
		// the rest untouched, which is why "LODMode" arrives as "lODMode". Comparing case-insensitively
		// is exact enough here because two UPROPERTYs on one struct cannot differ only by case.
		const FArrayProperty* ArrayProperty = nullptr;
		for (TFieldIterator<FProperty> It(RendererClass); It; ++It)
		{
			if (It->GetName().Equals(JsonPropertyName, ESearchCase::IgnoreCase))
			{
				ArrayProperty = CastField<FArrayProperty>(*It);
				break;
			}
		}

		if (ArrayProperty == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("'%s' is not an array property on %s."),
				*JsonPropertyName, *RendererClass->GetName()));
			return false;
		}

		const FStructProperty* ElementProperty = CastField<FStructProperty>(ArrayProperty->Inner);
		if (ElementProperty == nullptr || ElementProperty->Struct == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("'%s' is not an array of structs."), *JsonPropertyName));
			return false;
		}

		UScriptStruct* ElementStruct = ElementProperty->Struct;

		const FObjectPropertyBase* ReferenceProperty = nullptr;
		int32 ReferenceCount = 0;
		for (TFieldIterator<FProperty> It(ElementStruct); It; ++It)
		{
			if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(*It))
			{
				ReferenceProperty = ObjectProperty;
				++ReferenceCount;
			}
		}

		if (ReferenceCount != 1)
		{
			OutErrors.Add(FString::Printf(
				TEXT("'%s' elements (%s) carry %d asset reference field(s); exactly one is required to represent an element as a path."),
				*JsonPropertyName, *ElementStruct->GetName(), ReferenceCount));
			return false;
		}

		FString FieldName = ReferenceProperty->GetName();
		FieldName[0] = FChar::ToLower(FieldName[0]);
		OutReferenceField = FieldName;

		// A default-constructed element, serialised the same way the property blob is, so the
		// decompiler can tell "just a mesh" from "a mesh with a custom pivot" without a table of
		// per-field defaults.
		TArray<uint8> Storage;
		Storage.SetNumZeroed(ElementStruct->GetStructureSize());
		ElementStruct->InitializeStruct(Storage.GetData());

		const TSharedRef<FJsonObject> DefaultsObject = MakeShared<FJsonObject>();
		const bool bSerialized = FJsonObjectConverter::UStructToJsonObject(
			ElementStruct, Storage.GetData(), DefaultsObject, /*CheckFlags=*/0, /*SkipFlags=*/0);

		ElementStruct->DestroyStruct(Storage.GetData());

		if (!bSerialized)
		{
			OutErrors.Add(FString::Printf(TEXT("Could not serialise a default '%s' element."), *ElementStruct->GetName()));
			return false;
		}

		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&OutElementDefaultsJson);
		FJsonSerializer::Serialize(DefaultsObject, Writer);
		return true;
	}
}
