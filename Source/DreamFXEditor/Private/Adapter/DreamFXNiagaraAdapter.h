#pragma once

#include "CoreMinimal.h"
#include "DreamFXTypes.h"
#include "Adapter/DreamFXCompileValidation.h"
#include "NiagaraTypes.h"

class UNiagaraDataInterface;
class UNiagaraEmitter;
class UNiagaraRendererProperties;
class UNiagaraScript;
class UNiagaraSystem;

/**
 * The one and only place DreamFX talks to UNiagaraExternalEditUtilities.
 *
 * Why this file exists (plan doc R2): the external edit API carries a triple EXPERIMENTAL warning and
 * has no other caller anywhere in the engine. Confining every call to one translation unit means an
 * engine upgrade that reshapes it costs one file, not a lowering pass sprayed with FNiagaraExt_*.
 *
 * It is also the portability boundary for design principle 4 (zero external code modification). Only
 * symbols that exist in a stock engine may be used here. Audited surface, all from
 * NiagaraExternalSystemEditorUtilities.h and NiagaraEmitterFactoryNew.h:
 *
 *   CreateNiagaraSystem, AddUserVariable, RemoveUserVariable, GetUserVariables,
 *   AddEmitter, RemoveEmitter, GetEmitterTopology, GetEmitterSummary, GetSystemSummary,
 *   GetScriptStackTopology, GetModuleTopology,
 *   AddModule, RemoveModule, SetModuleEnabled, AddSetParametersModule, AddSetParameterEntry,
 *   AddRenderer, RemoveRenderer, SetRendererData, GetRendererData, SetEmitterData, GetEmitterData,
 *   GetModuleSchema(asset), GetDynamicInputSchema(asset), GetStackInputSchema, GetAvailableDynamicInputs,
 *   GetStackInputData, SetStackInputData, GetModuleInputValues, GetDynamicInputChain,
 *   GetSystemCompileState, GetStackIssues,
 *   UNiagaraEmitterFactoryNew::InitializeEmitter
 *
 * No symbol outside that list may be added without re-running the upstream comparison in plan 2.5.
 * ResetInputs steps outside the list because the API has no reset: it calls UNiagaraStackFunctionInput's
 * CanReset and Reset through the view model walk in DreamFXStackLookup.h, and every symbol on that path
 * carries NIAGARAEDITOR_API in the stock 5.8 install.
 * DreamFX types never leak Niagara editor structs: everything crossing this boundary is either a
 * plain struct declared below or a Niagara *runtime* type (FNiagaraTypeDefinition, UNiagaraScript),
 * which is stable public API.
 */
namespace UE::DreamFX::Editor
{
	/** Where in a system something lives. Mirrors FNiagaraExt_StackItemReference without exposing it. */
	struct FStackAddress
	{
		UNiagaraSystem* System = nullptr;
		FName EmitterName;
		FName ScriptName;
		FName ModuleName;
		int32 RendererIndex = INDEX_NONE;
		TArray<FName> InputNameStack;

		FStackAddress() = default;
		explicit FStackAddress(UNiagaraSystem* InSystem) : System(InSystem) {}

		FStackAddress WithEmitter(FName InEmitterName) const;
		FStackAddress WithScript(FName InScriptName) const;
		FStackAddress WithModule(FName InModuleName) const;
		FStackAddress WithRenderer(int32 InRendererIndex) const;
		FStackAddress WithInput(FName InInputName) const;
		FStackAddress WithInputPath(const TArray<FName>& InPath) const;
	};

	enum class EInputValueMode : uint8
	{
		Unset,
		/** Typed literal held as raw struct bytes -- FNiagaraFloat, FVector3f, FLinearColor, ... */
		Literal,
		Enum,
		Linked,
		Hlsl,
		DynamicInput,
		DataInterface,
		/**
		 * A plain UObject reference -- the texture an `Object<Texture>` parameter holds.
		 *
		 * Distinct from DataInterface: that one is declaration-only because the engine instantiates
		 * it, while this is a reference to an existing asset and the reference IS the value. Reading
		 * it used to return an unset value, which exported as a bare declaration and rebuilt as an
		 * empty slot -- the _LevelUpSpawn systems lost the texture their "LEVEL UP" text is drawn
		 * from, and no verification tier could see it (see the comment on the export below).
		 */
		ObjectAsset,
	};

	/** A value bound for a module input, in the shape the adapter can translate on its own. */
	struct FInputValue
	{
		EInputValueMode Mode = EInputValueMode::Unset;

		const UScriptStruct* LiteralStruct = nullptr;
		TArray<uint8> LiteralBytes;

		UEnum* EnumType = nullptr;
		FName EnumEntryName;

		FNiagaraVariableBase LinkedVariable;

		FString HlslExpression;

		UNiagaraScript* DynamicInputAsset = nullptr;

		/** JSON blob of data interface properties, matching GetDataInterfaceSchema. */
		FString DataInterfaceJson;
		UClass* DataInterfaceClass = nullptr;

		/** The asset an ObjectAsset value points at. Null is a legitimate value: an empty slot. */
		UObject* ObjectAsset = nullptr;

		bool IsSet() const { return Mode != EInputValueMode::Unset; }

		/**
		 * Value equality, used by the decompiler to decide whether an input is worth printing.
		 * R8: the API reports resolved values with no "was this explicitly set" flag, so comparing
		 * against a pristine baseline is the only way to keep an export readable.
		 */
		bool Equals(const FInputValue& Other) const;

		static FInputValue MakeLiteral(const UScriptStruct* Struct, const void* SourceMemory);
		static FInputValue MakeEnum(UEnum* Enum, FName EntryName);
		static FInputValue MakeLinked(const FNiagaraVariableBase& Variable);
		static FInputValue MakeHlsl(const FString& Expression);
		static FInputValue MakeDynamicInput(UNiagaraScript* Asset);
		static FInputValue MakeDataInterface(UClass* Class, const FString& Json);
		static FInputValue MakeObjectAsset(UObject* Asset);
	};

	/** Static description of one module input, from the module asset alone (no owning system needed). */
	struct FInputSchema
	{
		FName Name;
		FNiagaraTypeDefinition Type;
		FString Category;
		FString Description;
		bool bSupportsExpressions = false;
		bool bIsStaticSwitch = false;
	};

	/**
	 * Niagara input names contain spaces ("Loop Duration", "Sprite Size Mode"), which no DSL
	 * identifier can. Normalising both sides -- lowercase, spaces and underscores removed -- lets an
	 * author write `LoopDuration` and still address the real input, without inventing a per-module
	 * alias table that would rot the moment a module is revised.
	 */
	FString NormalizeInputIdentifier(const FString& Name);

	/** The identifier an author writes for a given Niagara input name: "Loop Duration" -> "LoopDuration". */
	FString ToInputIdentifier(FName InputName);

	/**
	 * A Niagara name as DreamFXLang source: bare when it is already an identifier, back-quoted when
	 * the language has no other way to hold it.
	 *
	 * Niagara names come from a UI that allows anything. This project's own content has a user
	 * parameter called `PillarPower(0~1)` and a module input called `Ring/DiscDistributionMode`;
	 * written bare, either turns the export into a file that will not parse. Dots are left bare so
	 * that `User.Speed` stays readable -- only a name that needs quoting gets it.
	 */
	FString ToNameToken(const FString& Name);

	/**
	 * A float as the shortest decimal that reads back as the same float.
	 *
	 * Every engine-side spelling of a float is lossy, and by different amounts: `SanitizeFloat` (and
	 * so `LexToString`) is Printf("%f") with the trailing zeros trimmed, six decimals; the vector pin
	 * encoders are "%3.3f", three. So a value written through either comes back changed, which is why
	 * both the export and the pin defaults use this instead.
	 *
	 * Lives beside ToNameToken for the same reason it does: the reader and the writer have to agree
	 * exactly, and the reader cannot include the generation layer without a cycle.
	 */
	FString FormatFloatLossless(float Value);

	struct FModuleSchema
	{
		TArray<FInputSchema> Inputs;

		/**
		 * What the script writes. For a dynamic input there is exactly one, and its type is what
		 * decides where the dynamic input may be plugged in -- which is what the E4-1 probe needs in
		 * order to build a host for it.
		 */
		TArray<FInputSchema> Outputs;

		const FInputSchema* FindInput(FName Name) const;

		/** Exact match first, then the normalised comparison described above. */
		const FInputSchema* FindInputByIdentifier(const FString& Identifier) const;

		/**
		 * Every input one written identifier could mean, best match first.
		 *
		 * Normalising spaces away is what lets an author write `LoopDuration` for `Loop Duration`, and
		 * it is also what makes two different inputs collide: a value input `Scale RGB` and the inline
		 * edit condition `ScaleRGB` that gates it are one identifier to the DSL. Picking the first is
		 * a coin flip, and losing it means writing a Vector3 into a checkbox. The caller resolves the
		 * ambiguity with what it knows and this does not: the value being assigned.
		 */
		void FindInputsByIdentifier(const FString& Identifier, TArray<const FInputSchema*>& OutMatches) const;
	};

	/** One level of a live dynamic input chain: what the stack really exposes, not what the asset declares. */
	struct FDynamicInputChild
	{
		FName Name;
		FNiagaraTypeDefinition Type;
		bool bVisible = true;
		bool bEditable = true;

		/**
		 * A compile-time switch on the dynamic input script.
		 *
		 * Only the live chain reports this -- the asset-level schema does not carry it at all, which
		 * is why plan-v2 left `dynamic input static switch` as a coverage gap on 7 assets.
		 */
		bool bStaticSwitch = false;
	};

	/** Live per-input state on a module that has already been added to a stack. */
	struct FInputInfo
	{
		FName Name;
		FNiagaraTypeDefinition Type;
		bool bVisible = true;
		bool bEditable = true;
		bool bDynamic = false;
		bool bStaticSwitch = false;
	};

	struct FModuleInfo
	{
		FName ModuleName;
		bool bEnabled = true;
		UNiagaraScript* Script = nullptr;
		bool bIsSetParameters = false;
		TArray<FInputInfo> Inputs;

		const FInputInfo* FindInput(FName Name) const;
	};

	struct FScriptStackInfo
	{
		FName ScriptName;
		TArray<FModuleInfo> Modules;
	};

	struct FRendererInfo
	{
		int32 Index = INDEX_NONE;
		UClass* Class = nullptr;
	};

	struct FEmitterInfo
	{
		FName Name;
		bool bEnabled = true;
		TArray<FScriptStackInfo> Stacks;
		TArray<FRendererInfo> Renderers;

		const FScriptStackInfo* FindStack(FName ScriptName) const;
	};

	/**
	 * What a read of a parameter produces when nothing set it earlier in the stack.
	 *
	 * Not a property of any module: it lives on the emitter's own graph, and until the external edit
	 * API grew a surface for it a round trip silently turned every defaulted attribute into one that
	 * fails to compile when read. `Particles.MySize` in NS_Spawn_Ground_Root was exactly that.
	 */
	struct FParameterDefault
	{
		FNiagaraVariableBase Variable;

		/** Mirrors ENiagaraDefaultMode. Fail is the "nobody chose" value and is never exported. */
		enum class EMode : uint8 { Value, Binding, Custom, Fail } Mode = EMode::Fail;

		/** Set when Mode is Binding. */
		FName Binding;

		/** Set when Mode is Value. */
		FInputValue Value;
	};

	struct FCompileEventInfo
	{
		/** 0 Log, 1 Display, 2 Warning, 3 Error -- mirrors ENiagaraExt_CompileEventSeverity. */
		int32 Severity = 0;
		FString Message;
		FString ShortDescription;
		FName EmitterName;
		FName ScriptName;
		bool bFromDependency = false;
	};

	struct FCompileStateInfo
	{
		FString StatusName;
		bool bHasErrors = false;
		bool bHasWarnings = false;
		bool bIsStale = false;
		TArray<FCompileEventInfo> Events;
		FCompileValidationReport Validation;
	};

	struct FStackIssueInfo
	{
		/** 0 Error, 1 Warning, 2 Info, 3 None -- mirrors ENiagaraExt_StackIssueSeverity. */
		int32 Severity = 3;
		FString ShortDescription;
		FString LongDescription;
		FString DisplayPath;
		FName EmitterName;
		FName ScriptName;
		FName ModuleName;
	};

	/** One user-exposed parameter as stored on the asset. Names come back namespace-qualified. */
	struct FUserVariableInfo
	{
		FName Name;
		FNiagaraTypeDefinition Type;
		FString Description;

		/**
		 * What the parameter is set to on the asset, which for a user parameter is its whole value --
		 * nothing else assigns it unless a caller does at runtime. Dropping it on the read side was
		 * how a rebuilt mirror ended up with every user parameter zeroed.
		 */
		FInputValue DefaultValue;
	};

	/**
	 * A module or dynamic input asset's exposed version (R7).
	 *
	 * The GUID is what the provenance stamp compares, because major/minor are not unique: the same
	 * version number can be authored on two branches and mean different things.
	 */
	struct FScriptVersion
	{
		int32 Major = 0;
		int32 Minor = 0;
		FGuid Guid;
		/** False for an asset that never opted into versioning; its single version is implicit. */
		bool bVersioningEnabled = false;

		bool IsValid() const { return Guid.IsValid(); }

		/** "1.2:0A1B..." -- the form the stamp stores. */
		FString ToStampString() const;
		static bool FromStampString(const FString& Text, FScriptVersion& OutVersion);

		/** "1.2" -- the form an author writes after `@`. */
		FString ToLabel() const { return FString::Printf(TEXT("%d.%d"), Major, Minor); }
	};

	class FNiagaraAdapter
	{
	public:
		// --- system lifecycle ----------------------------------------------------------------

		/**
		 * Returns the system at PackagePath/AssetName, creating it if absent.
		 *
		 * R9: an existing package MUST be fully loaded before CreateNiagaraSystem touches the path,
		 * otherwise SavePackage's ValidatePackage raises appError and takes the process down. That is
		 * the normal DreamFX case (regeneration), so the fully-load happens unconditionally here.
		 */
		static UNiagaraSystem* AcquireSystem(const FString& PackagePath, const FString& AssetName,
			bool& bOutCreated, TArray<FString>& OutErrors);

		static bool SaveSystem(UNiagaraSystem* System, TArray<FString>& OutErrors);

		/**
		 * Holds `fx.Niagara.EnableTraversalCache` at 0 for its lifetime, restoring the prior value.
		 *
		 * The 5.8 traversal cache keys a script's cached traversal by its usage id, and a cache miss
		 * returns an EMPTY input list rather than computing one. Every stack DreamFX parks on the
		 * zero usage id -- the event handler permanently, each simulation stage while the slice or
		 * the read focus holds it -- has no cache entry under that id. That silent empty is how
		 * NS_Spawn_Ninja_Root's 16 stages exported every module bare and the rebuilt fluid ran on
		 * orphan grids: the reader saw no inputs to export, and the writer's refresh saw no inputs
		 * to materialize. The legacy parameter-map-history path computes the same answer without the
		 * cache, id-agnostic, so both scopes pin it on. The engine's own traversal-cache audit
		 * commandlet toggles the very same cvar the same way. The six fixed stacks are unaffected
		 * either way -- their zero usage id is the engine's own convention and IS in the cache.
		 */
		class FTraversalCacheOffScope
		{
		public:
			FTraversalCacheOffScope();
			~FTraversalCacheOffScope();

			FTraversalCacheOffScope(const FTraversalCacheOffScope&) = delete;
			FTraversalCacheOffScope& operator=(const FTraversalCacheOffScope&) = delete;

		private:
			class IConsoleVariable* Variable = nullptr;
			int32 SavedValue = 0;
		};

		/**
		 * Shares one edit context across a burst of reads of the same system.
		 *
		 * Every call into the external edit API constructs an `FNiagaraExternalEditContext`, and that
		 * constructor builds a whole `FNiagaraSystemViewModel` -- the entire stack, as UObjects. It is
		 * what a read actually costs: decompiling one third-party system spent minutes building and
		 * discarding view models, and grew the process by about 120 MB per second doing it.
		 *
		 * Inside this scope the reads listed under "topology reads" and "value reads" share a single
		 * context instead.
		 *
		 * **Only wrap code that does not mutate this system.** That is the entire soundness argument:
		 * a shared view model is safe exactly as long as nothing changes underneath it. Mutating calls
		 * always build their own context, so wrapping a mutation would not fail loudly -- it would
		 * leave the shared view model describing a system that no longer exists that way. Reads of a
		 * *different* system (the schema probe, for one) are unaffected; the sharing is per system.
		 */
		class FReadScope
		{
		public:
			explicit FReadScope(UNiagaraSystem* InSystem);
			~FReadScope();

			FReadScope(const FReadScope&) = delete;
			FReadScope& operator=(const FReadScope&) = delete;

		private:
			// Declared first so the cache is already off when the shared context builds, and comes
			// back only after the context is gone.
			FTraversalCacheOffScope TraversalCacheOff;
			UNiagaraSystem* System = nullptr;
			bool bOwns = false;
		};

		/**
		 * Shares one edit context across a burst of *writes* to the same system, in structural epochs.
		 *
		 * FReadScope above cannot be reused for this, and its comment says why: a shared view model is
		 * sound only while nothing changes underneath it. But that argument is about *structure*, not
		 * about change in general. Writing a value into an input that already exists does not move any
		 * stack entry -- the view model still describes this system correctly -- so the warning does
		 * not apply to it, and value writes are where the cost is.
		 *
		 * So the scope divides an ApplyPlan into epochs. Adding a module, adding an emitter, adding a
		 * renderer, rebinding a script version, flipping a static switch: each changes which entries
		 * exist, ends the epoch, and the next call builds a fresh context. Every value write in
		 * between shares one. That takes the cost from O(inputs x system size) to
		 * O(structural operations x system size), and there are far fewer modules than inputs.
		 *
		 * Refreshing in place instead was measured and rejected: FNiagaraSystemViewModel::RefreshAll
		 * is the only exported refresh, and it calls CompileSystem -- so refreshing at every boundary
		 * would compile the system once per module. ResetStack routes through RefreshAll too. Dropping
		 * the context and letting the next call rebuild is both cheaper and simpler to reason about.
		 *
		 * The two scopes must not overlap on one system: TNiagaraViewModelManager refuses to register
		 * a second live view model for the same system, so the check below is an assert rather than a
		 * convention.
		 */
		class FWriteScope
		{
		public:
			explicit FWriteScope(UNiagaraSystem* InSystem);
			~FWriteScope();

			FWriteScope(const FWriteScope&) = delete;
			FWriteScope& operator=(const FWriteScope&) = delete;

		private:
			// Same reason and same ordering as FReadScope's copy: the write path's per-add refresh
			// is what MATERIALIZES module input defaults, and under the traversal cache that refresh
			// sees an empty input list for every zero-usage-id stack.
			FTraversalCacheOffScope TraversalCacheOff;
			UNiagaraSystem* System = nullptr;
			bool bOwns = false;
		};

		/**
		 * Forces the next operation on this system to address a freshly built view model.
		 *
		 * It is public for the case the adapter cannot see on its own: writing a static switch changes
		 * which *other* inputs exist, the engine's refresh for that is deferred to a tick no
		 * commandlet runs, and only the caller knows from the module schema that a given input is a
		 * switch. The generator's retry of a refused write asks for the same thing. Harmless outside a
		 * write scope.
		 *
		 * Structural mutators do not need this -- the engine refreshes the group each one changed, in
		 * place. See EndEpoch in the .cpp for why that is enough and what it cost to assume otherwise.
		 */
		static void EndStructuralEpoch(UNiagaraSystem* System);

		/**
		 * A static switch landed on the module at ModuleAddress. Its stack entry in the shared context
		 * is refreshed so the context survives; where that entry cannot be resolved the context is
		 * dropped, and with SetRebuildContextOnSwitch it always is -- the A/B and the escape hatch.
		 */
		static void OnStaticSwitchWritten(const FStackAddress& ModuleAddress);

		/**
		 * Turns the write scope off, so every write builds its own context as it did before P1.
		 *
		 * It exists to be measured against. A before-and-after taken from two different binaries also
		 * varies by whatever else changed between them; this way the comparison is one build, one
		 * machine, one asset, one flag. `dfx.ps1 build -NoWriteScope` sets it.
		 */
		static void SetWriteScopeEnabled(bool bEnabled);

		/**
		 * Restores the pre-P3 behaviour: every structural mutator drops the shared context.
		 *
		 * Like the flag above it exists to be measured against, on one binary rather than two. It is
		 * also the escape hatch if an engine version stops refreshing in place -- a build that goes
		 * wrong only without it has found exactly that. `dfx.ps1 build -RebuildOnStructural` sets it.
		 */
		static void SetRebuildContextOnStructural(bool bEnabled);

		/**
		 * Restores the pre-switch-refresh behaviour: a static-switch write drops the shared context.
		 * Same purpose as the flag above: one-binary A/B, and the escape hatch if the engine's
		 * synchronous module refresh after a switch write ever regresses. `dfx.ps1 build
		 * -RebuildOnSwitch` sets it.
		 */
		static void SetRebuildContextOnSwitch(bool bEnabled);

		/**
		 * Off, every add pays the engine's per-add stack refresh again instead of one batch refresh
		 * per stack. One-binary A/B and the escape hatch for the batching round. `dfx.ps1 build
		 * -RebuildPerAdd` sets it off.
		 */
		static void SetBatchAddRefresh(bool bEnabled);
		static bool IsBatchAddRefreshEnabled();

		/**
		 * Off, emptying a stack on the stock engine removes its modules one at a time again, each with
		 * the engine's group refresh, instead of cutting the stack graph once. One-binary A/B and the
		 * escape hatch. `dfx.ps1 build -ClearPerModule` sets it off.
		 */
		static void SetClearStackByGraph(bool bEnabled);

		/** Zeroes the counters reported by ReportStats. */
		static void ResetStats();

		/**
		 * Logs wall time and call count for every adapter operation, biggest first.
		 *
		 * ReportStats says how many times things happened; this says what they cost, which is the
		 * question that matters and the one that log timestamps kept answering wrongly.
		 */
		static void ReportOperationTimings();

		/**
		 * One line naming what the run cost: contexts built (each is a whole system view model),
		 * structural versus value calls, and epoch boundaries crossed.
		 *
		 * Contexts-built is the number that matters. Before the write scope it tracked the call count;
		 * with it, it should track the module count.
		 */
		static FString ReportStats();

		/**
		 * Collects garbage when the process has grown past a threshold, and otherwise does nothing.
		 *
		 * Every call through the external edit API builds a stack view model out of UObjects, and in a
		 * commandlet nothing collects them. The decompiler hit this first -- 120 MB/s, 38 GB on one
		 * asset -- and R1b brought the same shape to the generate path: rebinding a module's script
		 * version marks its graph for resynchronisation, so every following call rebuilds more of the
		 * view model than it otherwise would. Measured on the four content packs before this call
		 * existed: 5 GB per minute, still climbing at 30 GB.
		 *
		 * A memory threshold rather than a call counter is what keeps it free on the small systems
		 * that never approach it: those finish before the first check ever trips.
		 */
		/**
		 * Garbage-collects when the process is heavy, with every guard a live edit surface needs.
		 * The object-count gate is only armed from file/system boundaries (pass true there): armed
		 * mid-pipeline it purged builds in flight and made stock trees nondeterministic. The byte
		 * gate is always live.
		 */
		static void CollectIfHeavy(bool bIncludeObjectCountGate = false);

		/**
		 * Regenerates the sample tables of every curve data interface the system owns.
		 *
		 * A curve is written the way every data interface is written -- a JSON blob through
		 * SetStackInputData -- which sets the curve's keys and nothing else. But a curve DI is
		 * evaluated from `ShaderLUT`, a table baked from those keys, and nothing in that write path
		 * bakes it: the editor normally regenerates it from PostEditChangeProperty, which a
		 * programmatic write never raises.
		 *
		 * The symptom is a log line rather than an error -- `CopyToInternal` regenerates the copy's
		 * table, compares it against the source's, and says "Post CopyToInternal LUT generation is out
		 * of sync. Please investigate." -- and it appeared only on DreamFX-built mirrors, never on the
		 * hand-authored assets they were read from. Exactly the shape of bug an L1/L2 gate cannot see:
		 * the asset builds, compiles and diffs clean, and the curve reads from a stale table.
		 *
		 * Called once after a system's writes are finished rather than per input, because the tables
		 * only have to be right before anything reads them, and one sweep is cheaper than finding the
		 * object behind every curve-valued input (which the external edit API has no read path for).
		 */
		static void RefreshCurveLookupTables(UNiagaraSystem* System);

		// --- topology reads ------------------------------------------------------------------

		static bool GetEmitterNames(UNiagaraSystem* System, TArray<FName>& OutNames, TArray<FString>& OutErrors);
		static bool GetEmitterInfo(const FStackAddress& EmitterAddress, FEmitterInfo& OutInfo, TArray<FString>& OutErrors);

		/**
		 * Removes every module from one script stack in a single pass.
		 *
		 * RemoveModule refreshes the whole group after each removal, so clearing n modules one at a
		 * time rebuilds the group n times to reach the same empty state.
		 */
		static bool ClearScriptStack(const FStackAddress& ScriptAddress, TArray<FString>& OutErrors);

		/**
		 * Renames a freshly added module's function call node -- `Output.<node>.<value>` links
		 * resolve by this name, so a rebuild must land each referenced node on the name the source
		 * recorded (`... as <name>`), not on whatever the add counter assigned. Birth renames only:
		 * call it right after AddModule, inside the deferred-refresh batch, before anything is
		 * materialized against the engine-assigned name.
		 */
		static bool RenameModule(const FStackAddress& ModuleAddress, const FString& NewName,
			TArray<FString>& OutErrors);

		/** Graph-level defaults. Export omits Fail; inheritance snapshots must include it. */
		static bool GetParameterDefaults(const FStackAddress& EmitterAddress,
			TArray<FParameterDefault>& OutDefaults, TArray<FString>& OutErrors, bool bIncludeFail = false);

		/** Reads an asset version directly, before native duplication can discard unused metadata. */
		static bool GetParameterDefaults(const UNiagaraEmitter* Emitter, const FGuid& Version,
			TArray<FParameterDefault>& OutDefaults, TArray<FString>& OutErrors, bool bIncludeFail = false);

		/** Applies one parameter default, creating the graph parameter if it is not there yet. */
		static bool SetParameterDefault(const FStackAddress& EmitterAddress,
			const FParameterDefault& Default, TArray<FString>& OutErrors);

		/** As SetParameterDefault, for a whole emitter's worth at one context and one epoch. */
		static bool SetParameterDefaults(const FStackAddress& EmitterAddress,
			TArrayView<const FParameterDefault> Defaults, TArray<FString>& OutErrors);

		/**
		 * Drops the constants of modules that are no longer in this emitter's stacks.
		 *
		 * A build reuses the emitter handle rather than replacing it -- that is what keeps its GUID,
		 * and with it cook diffs and external references, stable. The cost is that clearing a stack
		 * does not touch the rapid-iteration parameters of the modules it removed, so they pile up
		 * across rebuilds. Measured: the in-place mirror of N_MagicRuneCast_2 carried 18 constants a
		 * fresh-path build of the same source did not, and its MainRune emitted nothing.
		 */
		static bool CleanUpStaleParameters(const FStackAddress& EmitterAddress, TArray<FString>& OutErrors);

		/**
		 * One script stack's modules in execution order. Needed for the two system-scope stacks, which
		 * GetEmitterInfo cannot reach because they have no owning emitter.
		 */
		static bool GetScriptStackInfo(const FStackAddress& ScriptAddress, FScriptStackInfo& OutInfo, TArray<FString>& OutErrors);
		static bool GetModuleInfo(const FStackAddress& ModuleAddress, FModuleInfo& OutInfo, TArray<FString>& OutErrors);
		static bool GetUserVariables(UNiagaraSystem* System, TArray<FUserVariableInfo>& OutVariables, TArray<FString>& OutErrors);

		// --- structural writes ---------------------------------------------------------------

		static bool AddUserVariable(UNiagaraSystem* System, FName Name, const FNiagaraTypeDefinition& Type,
			const FString& Description, const FInputValue& DefaultValue, TArray<FString>& OutErrors);
		static bool RemoveUserVariable(UNiagaraSystem* System, FName Name, const FNiagaraTypeDefinition& Type,
			TArray<FString>& OutErrors);

		/** One parameter's placement in the details panel, as the source laid it out. */
		struct FUserVariablePlacement
		{
			FName Name;
			FNiagaraTypeDefinition Type;
			/** Composed group path ("Outer|Inner"), the same form the parser folds into [Group=..]. Empty = top level. */
			FString GroupPath;
			/** Effective order within the group; plan order already resolved explicit vs auto-stamped values. */
			int32 SortPriority = 0;
		};

		/**
		 * Rebuilds the system's user parameter hierarchy from the plan, so the details panel groups
		 * and orders user parameters the way the source lays them out.
		 *
		 * This is where [Group=..] / [SortPriority=..] reach the asset in UE 5.8: the per-variable
		 * CategoryName / EditorSortPriority metadata is deprecated engine-side, and the parameters
		 * panel reads UNiagaraSystemEditorData::UserParameterHierarchy -- a DataHierarchyEditor tree
		 * whose categories are groups and whose leaves reference the user variables by guid.
		 *
		 * The plan is the whole truth about organization, so the tree is rebuilt from scratch on
		 * every call: hand-made arrangement in the editor does not survive a rebuild, exactly like
		 * every other property the source owns. Call after the AddUserVariable loop, which is what
		 * creates the variables this references.
		 */
		static bool SetUserVariableOrganization(UNiagaraSystem* System,
			const TArray<FUserVariablePlacement>& Placements, TArray<FString>& OutErrors);

		/**
		 * Applies a user data-interface parameter's declared configuration to the system's own
		 * instance of it. Call after AddUserVariable, which is what creates that instance.
		 *
		 * Configuring the store's instance rather than handing over one built here is deliberate.
		 * `FNiagaraParameterStore::AddParameter(bInitInterfaces=true)` news the interface up against
		 * the store's owner with `BuildObjectFlagsForOwner` -- correct outer, correct flags, part of
		 * the asset -- while `SetDataInterface` would store whatever pointer it is given, so an
		 * interface built in the transient package would leave the saved asset referencing something
		 * that does not travel with it. The engine's own stack UI takes the same route for the same
		 * reason: add the parameter, then write into the slot it allocated.
		 *
		 * The JSON goes through the engine's property provider -- the very function the module-input
		 * data interface track already uses -- so the two paths cannot drift in what a blob means.
		 */
		static bool SetUserDataInterfaceProperties(UNiagaraSystem* System, FName Name,
			const FNiagaraTypeDefinition& Type, const FString& PropertiesJson, TArray<FString>& OutErrors);

		/**
		 * Adds an emitter. AddEmitter rejects a null template outright, so a transient emitter is
		 * synthesised through the engine's own UNiagaraEmitterFactoryNew::InitializeEmitter with
		 * bAddDefaultModulesAndRenderers = false: DreamFX declares every module itself, and inheriting
		 * a default stack would mean the text no longer describes the asset.
		 */
		static bool AddEmitter(UNiagaraSystem* System, FName EmitterName, TArray<FString>& OutErrors);

		/** Recreate an emitter from a native parent (or blank), keeping an existing handle GUID. */
		static bool ResetEmitterFromParent(UNiagaraSystem* System, FName EmitterName,
			UNiagaraEmitter* Parent, const FGuid& ParentVersion, TArray<FString>& OutErrors);

		/**
		 * Adds a copy of an existing emitter asset.
		 *
		 * The same call AddEmitter makes, with the caller's asset as the template instead of a blank
		 * one. plan-v3 E2 uses it to give the decompiler a system to read a standalone
		 * `UNiagaraEmitter` through -- there is no read path that takes a bare emitter, and the copy
		 * lands in a transient system that is thrown away immediately after.
		 */
		static bool AddEmitterFromTemplate(UNiagaraSystem* System, UNiagaraEmitter* Template,
			FName EmitterName, TArray<FString>& OutErrors);
		static bool RemoveEmitter(const FStackAddress& EmitterAddress, TArray<FString>& OutErrors);

		/**
		 * Puts the system's emitter handles in the order Order names them. Handles are moved, never recreated,
		 * so their ids survive; handles Order does not name keep their relative order after the named ones.
		 * Returns true when the order changed (the caller's compile rebuilds the per-index runtime data).
		 */
		static bool ReorderEmitters(UNiagaraSystem* System, const TArray<FName>& Order, TArray<FString>& OutErrors);

		/**
		 * Renames an emitter in place, keeping its handle.
		 *
		 * R4: an emitter's name is a stable key, not a display name -- Niagara stores literal module
		 * inputs under an emitter-prefixed rapid-iteration alias. Renaming in source and rebuilding
		 * would drop the old emitter and add a new one, taking its handle GUID with it. Renaming the
		 * asset *first* means the following rebuild matches by the new name and reuses the handle.
		 *
		 * FNiagaraEmitterHandle::SetName does the alias rewrite itself, which is why this is a
		 * two-line function and not the rapid-iteration surgery plan 2.5 anticipated.
		 */
		static bool RenameEmitter(UNiagaraSystem* System, FName OldName, FName NewName, TArray<FString>& OutErrors);

		/**
		 * bDeferStackRefresh: a caller appending a stack's whole module list pays the engine-side
		 * stack refresh once, via RefreshScriptStack, instead of per add. Until that refresh runs
		 * nothing may resolve through the stack -- no inputs, no module items; graph-level calls
		 * (SetModuleScriptVersion) are fine. The returned name is authoritative either way.
		 */
		static bool AddModule(const FStackAddress& StackAddress, UNiagaraScript* ModuleAsset,
			FName& OutModuleName, TArray<FString>& OutErrors, bool bDeferStackRefresh = false);
		static bool RemoveModule(const FStackAddress& ModuleAddress, TArray<FString>& OutErrors);
		static bool SetModuleEnabled(const FStackAddress& ModuleAddress, bool bEnabled, TArray<FString>& OutErrors);

		/** Creates a Set Parameters module holding the given entries, and reports its module name. */
		static bool AddSetParametersModule(const FStackAddress& StackAddress,
			const TArray<TTuple<FName, FNiagaraTypeDefinition, FInputValue>>& Entries,
			FName& OutModuleName, TArray<FString>& OutErrors, bool bDeferStackRefresh = false);

	private:
		/** Undoes the rounding the engine applies when it spells a float-bearing value onto a pin. */
		static void RepairSetParameterPrecision(const FStackAddress& ModuleAddress,
			const TArray<TTuple<FName, FNiagaraTypeDefinition, FInputValue>>& Entries);

	public:

		/** The one stack refresh a deferred batch of adds pays. See AddModule's bDeferStackRefresh. */
		static bool RefreshScriptStack(const FStackAddress& StackAddress, TArray<FString>& OutErrors);

		static bool AddRenderer(const FStackAddress& EmitterAddress, UClass* RendererClass,
			int32& OutRendererIndex, TArray<FString>& OutErrors);
		static bool RemoveRenderer(const FStackAddress& RendererAddress, TArray<FString>& OutErrors);

		// --- value writes --------------------------------------------------------------------

		static bool SetInput(const FStackAddress& InputAddress, const FInputValue& Value, TArray<FString>& OutErrors);

		/**
		 * Puts each addressed input back to what its module gives it when freshly added -- the thing the
		 * stack UI's reset arrow does, through UNiagaraStackFunctionInput::Reset.
		 *
		 * This is the other half of SetInput for an incremental build. A source that stops mentioning an
		 * input has not asked for any value, it has asked for the module's own, and writing that value
		 * back by hand would be a second opinion about what "default" means. The external edit API has no
		 * reset at all, and on the stock 5.8 install it cannot even hand out the stack input (the
		 * reference's GetInput and the context's view model are not exported). So this builds its own
		 * view model, reaches the input by the walk the compatibility layer already proved -- see
		 * DreamFXStackLookup.h -- and calls the two exported members the UI itself calls.
		 *
		 * Addresses are the ones SetInput takes: emitter name (none for the system stacks), script name,
		 * module name, and InputNameStack, which goes through a dynamic input's chain for a nested input.
		 *
		 * What resolves: the two system stacks and the four main emitter stacks. An event handler or a
		 * simulation stage is one of several stacks sharing a usage, told apart by an id the walk does
		 * not key on, so those fail with "not supported for this stack" and the caller rebuilds that
		 * stack instead. An inline edit condition (a bool that only gates another input) is not a stack
		 * input of its own and fails too, saying so.
		 *
		 * An input already at its default is a successful no-op. Everything else is an error naming the
		 * address and the reason: an address that does not resolve, an object-asset input (the engine's
		 * CanReset compares those the wrong way round, so neither answer can be trusted), or an input
		 * that still differs from its default after the reset. The caller is expected to answer any of
		 * them with a full rebuild, which is why this is strict rather than forgiving.
		 *
		 * Nothing is reset until every address has resolved, so a bad address leaves the system exactly
		 * as it was. After that the resets run in the stack's own containment order, children before the
		 * entries that contain them, whatever order the caller listed them in: a dynamic input's chain
		 * inputs go before the dynamic input, and the inputs a static switch gates go before the switch.
		 * That is what lets a batch name both ends of a chain. Resetting the parent first would remove the
		 * child's entry (a dynamic input's chain), or leave the child to be reset while hidden, which writes
		 * a constant that the switch's default branch never has. Each address is resolved again immediately
		 * before its reset, so an entry a previous reset removed is reported as an error and never touched
		 * through a stale pointer. On a false return some inputs may already have been reset; only the
		 * failure to resolve is atomic.
		 *
		 * Resetting a static switch also hides the inputs it had revealed, and the engine leaves their rapid
		 * iteration constants behind in the scripts (the UI's reset arrow does the same). Those are cleared
		 * here, so the scripts end up holding what a freshly added module's do.
		 *
		 * The shared edit context is dropped before the call builds its view model and the epoch ends
		 * with the call: a reset changes the graph behind any context the write scope was keeping, and a
		 * second live view model on the same system is exactly what the write scope exists to avoid. The
		 * view model built here does not outlive the call, and no transaction is opened beyond the one
		 * Reset opens itself. A system with an open read scope is refused, because a reset is a write.
		 */
		static bool ResetInputs(UNiagaraSystem* System, TArrayView<const FStackAddress> InputAddresses,
			TArray<FString>& OutErrors);

		static bool SetRendererProperties(const FStackAddress& RendererAddress, const FString& PropertiesJson,
			TArray<FString>& OutErrors);

		/** Binds Meshes[i].MeshParameterBinding to the named user parameters (`MeshBindings` on a MeshRenderer). */
		static bool ApplyMeshBindings(const FStackAddress& RendererAddress, const TArray<FString>& Bindings,
			TArray<FString>& OutErrors);

		/**
		 * Points a renderer's attribute binding at a parameter: `Bind SpriteSize -> Particles.SpriteSize`.
		 *
		 * Not routed through SetRendererProperties because FNiagaraVariableAttributeBinding is a
		 * derived struct -- writing its serialised fields as JSON would leave the cached display name,
		 * data-set name and source-mode flags inconsistent. Its own SetValue() recomputes all of them,
		 * so the property is found by reflection and that function is called instead.
		 *
		 * @param BindingName  the DSL-facing name, e.g. "SpriteSize"; the "Binding" suffix is optional
		 */
		static bool SetRendererBinding(const FStackAddress& RendererAddress, const FString& BindingName,
			FName TargetParameter, TArray<FString>& OutErrors);

		/**
		 * Gives a renderer the engine's stock material when it has none.
		 *
		 * `UNiagaraSpriteRendererProperties`'s CDO has a null Material, and AddRenderer builds from the
		 * CDO -- so a generated sprite renderer draws absolutely nothing, with no error anywhere. The
		 * Niagara editor does not hit this because it assigns the default itself when the user adds a
		 * renderer (NiagaraSystemViewModel.cpp:646 hardcodes the same path). DreamFX matches that
		 * behaviour rather than leaving an invisible effect behind.
		 *
		 * Reports what it applied through OutAppliedMaterial so the build can say so out loud; an
		 * empty result with a Material property still null means nothing was known to apply.
		 */
		static bool EnsureRendererMaterial(const FStackAddress& RendererAddress, FString& OutAppliedMaterial,
			bool& bOutStillMissing, TArray<FString>& OutErrors);

		/** Every attribute binding a renderer class exposes, in DSL spelling. For error messages. */
		static void ListRendererBindings(const UClass* RendererClass, TArray<FString>& OutNames);

		/** Reads a renderer's current bindings as {DSL name, bound parameter}. For the decompiler. */
		static bool GetRendererBindings(const FStackAddress& RendererAddress,
			TArray<TPair<FString, FName>>& OutBindings, TArray<FString>& OutErrors);
		static bool SetEmitterProperties(const FStackAddress& EmitterAddress, const FString& PropertiesJson,
			TArray<FString>& OutErrors);
		static bool SetSystemProperties(UNiagaraSystem* System, const FString& PropertiesJson,
			TArray<FString>& OutErrors);

		// --- value reads (decompiler) --------------------------------------------------------

		static bool GetInput(const FStackAddress& InputAddress, FInputValue& OutValue, TArray<FString>& OutErrors);
		static bool GetRendererProperties(const FStackAddress& RendererAddress, FString& OutJson, TArray<FString>& OutErrors);
		static bool GetEmitterProperties(const FStackAddress& EmitterAddress, FString& OutJson, TArray<FString>& OutErrors);
		static bool GetSystemProperties(UNiagaraSystem* System, FString& OutJson, TArray<FString>& OutErrors);

		/** Resolved values for every input on a module, in the same order as FModuleInfo::Inputs. */
		static bool GetModuleInputValues(const FStackAddress& ModuleAddress,
			TArray<TTuple<FName, FInputValue>>& OutValues, TArray<FString>& OutErrors);

		/**
		 * One level of a dynamic-input chain: each direct input's name, type, editability and whether
		 * it is a static switch.
		 *
		 * Editability matters to the decompiler as much as to the generator. An input whose
		 * EditCondition is false is refused by SetStackInputData, so exporting it produces a file that
		 * does not rebuild.
		 */
		static bool GetDynamicInputChildren(const FStackAddress& InputAddress,
			TArray<FDynamicInputChild>& OutChildren, TArray<FString>& OutErrors);

		// --- schema --------------------------------------------------------------------------

		static bool GetModuleSchema(const UNiagaraScript* ModuleAsset, FModuleSchema& OutSchema, TArray<FString>& OutErrors);

		/** Schema of one live input, used to learn whether it accepts an HLSL expression. */
		static bool GetInputSchema(const FStackAddress& InputAddress, FInputSchema& OutSchema, TArray<FString>& OutErrors);
		static bool GetDynamicInputSchema(const UNiagaraScript* Asset, FModuleSchema& OutSchema, TArray<FString>& OutErrors);
		static void GetAvailableDynamicInputs(const FNiagaraTypeDefinition& Type, TArray<UNiagaraScript*>& OutScripts);

		// --- compile + diagnostics -----------------------------------------------------------

		/**
		 * Requests a compile and blocks until it finishes, then reports the state.
		 *
		 * Deliberately NOT PollForCompilationComplete: that forwards to QueryCompileComplete, which
		 * returns false both while a compile is in flight and once it has finished (empty
		 * ActiveCompilations), so it cannot distinguish success from "still running". The blocking
		 * wait, outstanding-work checks and current executable data form the completion gate.
		 */
		/**
		 * @param bIncludingGpuShaders  also block until the compute shaders are built.
		 *
		 * Only a system with a GPU emitter needs the second wait, and it is not free -- so it is asked
		 * for rather than assumed. Without it a GPU emitter's compile state is read while its compute
		 * shader is still building, and the build reports success on a system that has not finished
		 * compiling the half most likely to fail.
		 */
		static bool CompileAndWait(UNiagaraSystem* System, bool bIncludingGpuShaders,
			FCompileStateInfo& OutState, TArray<FString>& OutErrors);

		/**
		 * The two halves of CompileAndWait, for a pipelined build.
		 *
		 * RequestCompileAsync issues the compile and returns; the caller generates the next system
		 * while this one's scripts compile on the task pool. PumpCompile advances the async work one
		 * non-blocking step and reports completion from the system's outstanding-work queries -- not
		 * from QueryCompileComplete's return value, for the reason CompileAndWait's comment gives.
		 * WaitAndCollect is CompileAndWait minus the request, safe on a system whose compile is
		 * already in flight, where a second RequestCompile would stack a duplicate compilation next
		 * to the running one.
		 *
		 * bForce recompiles every script whether or not its stored id claims currency. The build
		 * passes true, because a stored id can lie: NE_C's asset carried the correct graph's id over
		 * bytecode compiled from a different graph, and every id-level check blessed the pair. The
		 * price was measured before it was paid -- ~0.85 s forced against ~0.89 s judged-current on
		 * the same system, because the translation dominates either way on a system this size and
		 * the DDC serves the artifacts.
		 */
		static void RequestCompileAsync(UNiagaraSystem* System, bool bForce = false);
		static bool PumpCompile(UNiagaraSystem* System);

		/** Settle dependent script stores before the generator records the output of this compilation. */
		static void ReconcileCompiledInputs(UNiagaraSystem& System, const TMap<FName, TSet<FName>>& DynamicInputs);
		/** Strict validation additionally requires at least one enabled, current compute ShaderMap. */
		static bool WaitAndCollect(UNiagaraSystem* System, bool bIncludingGpuShaders,
			FCompileStateInfo& OutState, TArray<FString>& OutErrors, bool bStrictGpu = false,
			double TimeoutSeconds = 120.0, const FCompileValidationReport* BeforeCompile = nullptr);

		/**
		 * Re-resolves renderer attribute bindings against the compiled emitter. Called by the two
		 * compile waits; public because a caller that compiles by some other route still needs it.
		 * Runs only after compilation -- see the definition for why earlier is worse than not at all.
		 */
		static void RefreshRendererBindings(UNiagaraSystem* System);

		/**
		 * Invalidates every graph's cached compile id so the next compile request re-derives it from
		 * what the graphs actually contain, instead of trusting whatever incremental dirt the writes
		 * left behind. Call it once per built system, before the final compile request.
		 *
		 * Exists because "built" and "recompiled" are different claims. A rebuild whose writes all
		 * land on values the asset already holds raises no change id, the compile request then judges
		 * the cached VM current, and whatever that VM says -- however old, however wrong -- ships as
		 * this build's output.
		 *
		 * This does not force a recompile. It forces the *comparison*: the id is recomputed from the
		 * live graphs (a hash walk, milliseconds), and only a script whose stored VM genuinely
		 * mismatches gets compiled. A healthy same-source rebuild stays as cheap as before.
		 *
		 * It is NOT sufficient on its own, which was measured, not feared: NS_Spawn_Teleport_Root's
		 * NE_C carried a stored VM compiled from the all-Unset switch branches under the compile id
		 * of the correct graph -- the id/VM pair itself was desynchronized on the asset, so every
		 * id-level comparison, this one included, judged it current. That is why the build's final
		 * request also forces (see RequestCompileAsync's caller); this call remains as the cheap
		 * guarantee for any path that cannot afford the force.
		 */
		static void InvalidateCachedCompileIds(UNiagaraSystem* System);

		/**
		 * Asks every compilable script whether its stored VM was compiled from the graphs as they
		 * stand now, using the engine's own synchronization test. Also requires a valid compiled id
		 * and CPU bytecode for CPU scripts. Returns false and names any missing or stale executable.
		 *
		 * The belt to InvalidateCachedCompileIds' braces: that call makes the final compile see the
		 * truth, this one proves the truth was seen. It exists so the next idempotence hole in some
		 * write path -- the class of bug, not the one instance -- fails a build loudly instead of
		 * shipping a stale simulation that only a human eye would catch.
		 */
		static bool VerifyCompiledStateCurrent(UNiagaraSystem* System, TArray<FString>& OutStaleScripts,
			FCompileValidationReport* Report = nullptr);

		/**
		 * The parent asset an emitter inherits from, when it inherits at all.
		 *
		 * Returns true with an empty OutParentPath for the ordinary, parentless emitter; false only
		 * when the emitter could not be resolved. The parent's version guid rides along because a
		 * versioned parent pins the child to one of its versions, and any future consumer of this
		 * (a true-inheritance rebuild) needs the pair, not the path alone.
		 */
		static bool GetEmitterParent(const FStackAddress& EmitterAddress, FString& OutParentPath,
			FGuid& OutParentVersion, TArray<FString>& OutErrors);

		/**
		 * The two halves of representing a data-interface value that points back into its own system.
		 *
		 * A configuration like SubUVAnimation's SpriteRenderer binding holds an object path into the
		 * asset being read (`...NS_X:Black_3.NiagaraSpriteRendererProperties_2`). Carried verbatim it
		 * makes the mirror reference the original's private subobject -- SavePackage dies on it --
		 * and a textual rewrite to the mirror's names is impossible because subobject autonames are
		 * assigned independently (`Black_0` where the source says `Black_3`).
		 *
		 * So the reference is carried symbolically, in the two names that ARE stable across the pair:
		 * the emitter handle (`dfxself://emitter/<handle>`) and the renderer's position under it
		 * (`dfxself://renderer/<handle>/<index>`; creation order is declaration order on both sides).
		 *
		 * TranslateSelfReferences is the export direction: every own-package object path in the JSON
		 * becomes a token, or the whole call returns false and the caller keeps its drop-and-gap.
		 * ResolveSelfReferenceTokens is the rebuild direction, and it must run only after every
		 * emitter AND renderer exists -- which is later than the stack writes, hence the deferral in
		 * the generator rather than a resolve inside SetInput.
		 */
		static bool TranslateSelfReferences(UNiagaraSystem* System, const FString& Json, FString& OutJson);
		static bool ResolveSelfReferenceTokens(UNiagaraSystem* System, const FString& Json,
			FString& OutJson, TArray<FString>& OutErrors);
		static bool ContainsSelfReferenceToken(const FString& Json);

		/**
		 * One event handler on an emitter, summarised in the names that mean something across a
		 * rebuild: the source EMITTER by handle name (the stored SourceEmitterID is a handle guid,
		 * which no rebuild can reproduce), the event, and the spawn behaviour.
		 */
		struct FEventHandlerSummary
		{
			FString SourceEmitterName;
			FName SourceEventName;
			FString ExecutionMode;
			int32 SpawnNumber = 0;
			int32 MaxEventsPerFrame = 0;
			bool bUpdateAttributeInitialValues = true;
			bool bRandomSpawnNumber = false;
			int32 MinSpawnNumber = 0;
		};

		/**
		 * The event handlers an emitter carries. Read straight off the emitter data -- the external
		 * edit API has no event surface at all (its stack references hard-code an invalid usage id,
		 * which only the four main stacks match), so this is the one honest window into them.
		 */
		static bool GetEmitterEventHandlers(const FStackAddress& EmitterAddress,
			TArray<FEventHandlerSummary>& OutHandlers, TArray<FString>& OutErrors);

		/**
		 * Adds -- or regenerates -- THE event handler on an emitter. Singular by design: the event
		 * script's usage id is set to the ZERO guid, because the external edit API's stack references
		 * hard-code exactly that id, so a zero-id event stack is addressable as
		 * `ScriptName = "ParticleEventScript"` through every existing rail (AddModule, SetInput,
		 * GetScriptStackInfo) with no engine change at all. The price is one addressable event stack
		 * per emitter, which covers every handler in this project's corpus; a second one is a
		 * declared gap until the reference struct grows a usage id.
		 *
		 * The source emitter is named, not identified: the stored SourceEmitterID is the source's
		 * HANDLE guid, which a rebuild cannot reproduce, so the caller speaks the one name that
		 * survives the original/mirror boundary and this resolves it against the live system. The
		 * source must therefore already exist -- callers add handlers after every AddEmitter.
		 *
		 * A native child replaces its entire inherited event group, including graph nodes used only
		 * by that group. Its parent association and graph dependencies shared with other stacks stay.
		 * Otherwise calling it again replaces the existing zero-id handler (engine RemoveEventHandlerByUsageId
		 * plus reuse of the graph output node), which is what a rebuild-in-place wants.
		 *
		 * Takes the language-level spec: an unset optional keeps the engine default, an empty Mode
		 * means EveryParticle (the engine's own default).
		 */
		static bool AddEventHandler(const FStackAddress& EmitterAddress,
			const UE::DreamFX::FEventHandlerSpec& Spec, TArray<FString>& OutErrors);

		/**
		 * Removes the zero-id handler when the source no longer declares one, so a rebuild does not
		 * carry a handler forward forever. Clears its stack first (the module nodes hang off the
		 * reused output node and would otherwise survive as orphans), then removes the handler and
		 * its output node. bOutRemoved distinguishes "removed" from "there was nothing to remove".
		 */
		static bool RemoveZeroIdEventHandler(const FStackAddress& EmitterAddress, bool& bOutRemoved,
			TArray<FString>& OutErrors);

		/**
		 * Rewrites every event handler's usage id to zero, graph output nodes included -- on a COPY.
		 *
		 * The read side's half of the zero-id trick: an original's event scripts carry random usage
		 * ids, which the external API's references can never resolve. The decompiler copies the
		 * emitter into a /Temp host, zeroes the copy's ids with this, and then every existing stack
		 * read rail works on the copy. Never call it on an asset anyone keeps: the id rewrite is
		 * exactly the kind of mutation the export promises not to make.
		 */
		static bool ZeroEventHandlerUsageIds(const FStackAddress& EmitterAddress, TArray<FString>& OutErrors);

		/**
		 * One simulation stage on an emitter, in the fields that mean something across a rebuild.
		 * The same family as the event handlers above: stages live in
		 * FVersionedNiagaraEmitterData::SimulationStages, not in the six regular stacks, so no stack
		 * walk ever sees them -- this summary is read straight off the emitter data.
		 */
		struct FSimulationStageSummary
		{
			FName StageName;
			/** "NiagaraSimulationStageGeneric" for every stage the engine's own UI creates. */
			FString StageClassName;
			bool bEnabled = true;
			/** False for a custom stage subclass, whose configuration this summary cannot project. */
			bool bIsGeneric = false;
			/** ENiagaraIterationSource entry name; empty when not generic. */
			FString IterationSourceName;
			/** ENiagaraSimStageExecuteBehavior entry name; empty when not generic. */
			FString ExecuteBehaviorName;
			/** The bound data interface variable, when iterating over one. Name only: the stored
			 * type is serialization residue the engine never reads (see FSimulationStageSpec). */
			FString DataInterfaceBindingName;
			/** The iteration count's default as text, or "<bound>" when driven by a parameter. */
			FString NumIterationsText;
			/** True when NumIterations is additionally BOUND to a parameter (default + binding). */
			bool bNumIterationsBound = false;
			/** That parameter, in its aliased (`Emitter.X`) spelling; empty when unbound. */
			FString NumIterationsBindingName;
			/** The parameter driving bEnabled, when one is bound; empty otherwise. */
			FString EnabledBindingName;
			UE::DreamFX::FSimulationStageExecutionSettings Execution;
			/** The stage script's usage id -- per stage, random on authored content (never zero). */
			FGuid ScriptUsageId;
			bool bScriptMissing = false;
		};

		/**
		 * The simulation stages an emitter carries, read at the ASSET level (the serialized
		 * SimulationStages array), never through a stack walk. That distinction is the whole point:
		 * the old "simulation stages had zero corpus hits" datum came from a stack-shaped read that
		 * was structurally blind to them -- the event handlers scored zero on the same report while
		 * the packs were full of them.
		 */
		static bool GetEmitterSimulationStages(const FStackAddress& EmitterAddress,
			TArray<FSimulationStageSummary>& OutStages, TArray<FString>& OutErrors);

		/**
		 * The write half of the stage machinery: create -- or reuse, by name -- THE named stage on
		 * an emitter and park its script on the ZERO usage id, so the existing rails can address its
		 * stack as `ScriptName = "ParticleSimulationStageScript"`. The event handler's trick, with
		 * one difference that changes everything: stages are many per emitter, so the zero id is a
		 * TIME SLICE, not an identity. Begin parks one stage on it, the caller writes the stack
		 * through the ordinary rails, EndSimulationStageEdit moves the stage to its durable id (the
		 * stage's merge id -- the engine's own convention at creation). Only one stage may hold the
		 * slice at a time; Begin refuses a second.
		 *
		 * DeclarationIndex is the stage's position in source order, applied through the engine's
		 * exported MoveSimulationStageToIndex.
		 */
		static bool BeginSimulationStageEdit(const FStackAddress& EmitterAddress,
			const UE::DreamFX::FSimulationStageSpec& Spec, int32 DeclarationIndex,
			TArray<FString>& OutErrors);

		/**
		 * Applies the spec's configuration and ends the time slice: script and output node move to
		 * the durable id in lockstep. Configuration lands HERE, after the stack, because the data
		 * interface binding names a graph parameter that only exists once the stack wrote it.
		 */
		static bool EndSimulationStageEdit(const FStackAddress& EmitterAddress,
			const UE::DreamFX::FSimulationStageSpec& Spec, TArray<FString>& OutErrors);

		/**
		 * Removes stages the source no longer declares, so a deleted Stage block actually deletes.
		 * Each removal parks the stage on the zero id first, clears its stack (the module nodes hang
		 * off the output node and would otherwise survive as orphans), then removes stage and node.
		 */
		static bool RemoveUndeclaredSimulationStages(const FStackAddress& EmitterAddress,
			const TArray<FName>& DeclaredNames, int32& OutRemoved, TArray<FString>& OutErrors);

		/**
		 * The read half of the time slice, on a COPY: parks stage [StageIndex] on the zero id and
		 * every other stage on its durable id, output nodes in lockstep, after which the existing
		 * stack read rails see exactly that one stage. Never call it on an asset anyone keeps.
		 */
		static bool FocusSimulationStageForRead(const FStackAddress& EmitterAddress, int32 StageIndex,
			TArray<FString>& OutErrors);

		/**
		 * What a freshly added generic stage holds, read off a transient instance. The decompiler judges Stage
		 * header arguments against this, so an argument is written exactly when a rebuild that
		 * omitted it would produce something else.
		 */
		static void GetSimulationStageDefaults(FSimulationStageSummary& OutDefaults);

		/** The live emitter instance behind a handle name, for callers that must copy it somewhere. */
		static UNiagaraEmitter* GetEmitterInstance(const FStackAddress& EmitterAddress);

		/**
		 * Closes every compile launch site on the system for the scope's lifetime.
		 *
		 * A generation window performs hundreds of structural edits, and several engine paths compile
		 * the half-built system along the way: view model construction pays a loaded system's
		 * on-demand debt, RefreshAll compiles when nothing is outstanding, a parameter rename
		 * compiles unconditionally. Measured across a full tree that was 192 system compiles for 47
		 * assets, every one but the last per asset thrown away. The scope makes RequestCompile record
		 * the debt instead (engine-side SetSuppressCompileRequests); the finalize step's wait pays it
		 * exactly once. Nesting is harmless -- the inner scope defers to the outer.
		 */
		class FCompileSuppressionScope
		{
		public:
			explicit FCompileSuppressionScope(UNiagaraSystem* InSystem);
			~FCompileSuppressionScope();

			FCompileSuppressionScope(const FCompileSuppressionScope&) = delete;
			FCompileSuppressionScope& operator=(const FCompileSuppressionScope&) = delete;

		private:
			UNiagaraSystem* System = nullptr;
			bool bOwns = false;
		};

		/**
		 * False when stack issues cannot be read in this process.
		 *
		 * GetStackIssues is the one call here that is not headless-safe: it routes through
		 * GetDiagnosticsSystemViewModel, which builds a non-data-only view model and ends up
		 * constructing Slate widgets. Callers must check this rather than treating a failed read as a
		 * build error.
		 */
		static bool IsStackIssueReadingAvailable();

		static bool GetStackIssues(UNiagaraSystem* System, TArray<FStackIssueInfo>& OutIssues, TArray<FString>& OutErrors);

		// --- naming helpers ------------------------------------------------------------------

		/**
		 * R7. The version a module or dynamic input asset currently exposes.
		 *
		 * Read from UNiagaraScript, not from the external edit API: that API has no notion of versions
		 * at all -- AddModule takes a bare asset pointer, no topology struct reports which version a
		 * stack entry uses, and nothing in it selects one. So a version can be recorded and compared,
		 * which is what detects the drift R7 is about, but not chosen -- measured against the live
		 * API surface rather than assumed.
		 *
		 * UNiagaraScript::GetExposedVersion and IsVersioningEnabled are NIAGARA_API on the runtime type,
		 * so this stays inside the portability boundary.
		 */
		static FScriptVersion GetScriptVersion(const UNiagaraScript* Asset);

		// --- script version selection (plan-v5 R1b) ------------------------------------------
		//
		// The one place DreamFX steps outside the external edit API, and it is not optional.
		//
		// `UNiagaraExternalEditUtilities::AddModule` pins every module it adds to the asset's newest
		// version: `Args.VersionGuid = ModuleAsset->GetLatestScriptData()->Version.VersionGuid;
		// //TODO: allow old versions?`. Real content does not sit on the newest version -- a module
		// revision renames inputs (`StartFrame` became `StartFrameOffset`) and changes their types
		// (`Write Parameter Index 0` went from a bool to a six-entry enum), and content authored
		// before the revision keeps the old signature forever. Measured on the four content packs:
		// 895 of 1229 rebuild failures were one module, at one version, on each side.
		//
		// So a rebuild that can only ever add the newest version cannot reproduce the asset it was
		// exported from -- not approximately, but structurally, and silently, because the newest
		// version accepts a *different* set of inputs rather than failing.
		//
		// The three calls below read and set the version through UNiagaraNodeFunctionCall, whose
		// SelectedScriptVersion is a public UPROPERTY and whose ChangeScriptVersion carries
		// NIAGARAEDITOR_API -- both in NiagaraEditor's Public folder, which this module already
		// depends on. No engine source is modified, which is what principle 4 actually requires; the
		// audited-surface rule in this file's header gets these three entries added to it, with the
		// justification above standing in for the upstream comparison.

		/** Every version a script asset offers, in the order the asset lists them. */
		static TArray<FScriptVersion> GetAvailableScriptVersions(const UNiagaraScript* Asset);

		/**
		 * The version a module already in a stack is bound to.
		 *
		 * Not the asset's exposed version: that is what a *new* module would get. This is what the
		 * one being read is actually compiled against, and therefore what its input list means.
		 */
		static bool GetModuleScriptVersion(const FStackAddress& ModuleAddress, FScriptVersion& OutVersion,
			TArray<FString>& OutErrors);

		/**
		 * Rebinds a module already in a stack to a different version of its own script.
		 *
		 * Runs the engine's own version-change path, with the Python upgrade scripts skipped: those
		 * exist to migrate a user's authored values forward, and DreamFX is about to write every
		 * input from source anyway. Override pins that the target version does not have are dropped
		 * by the engine, which is what makes the following topology read describe the right module.
		 */
		static bool SetModuleScriptVersion(const FStackAddress& ModuleAddress, const FGuid& VersionGuid,
			TArray<FString>& OutErrors);

		/**
		 * Writes a static switch by setting the default value on its pin, the way the stack UI does.
		 *
		 * The external edit API cannot carry a static switch at all, and not for want of an argument:
		 * SetStackInputData builds the incoming type from the payload's UScriptStruct alone, the static
		 * flag is part of type equality and cannot survive that trip, so the comparison rejects every
		 * static input no matter what the caller passes. MoonEngine carries a one-line exemption for it.
		 *
		 * But the engine's own stack UI never uses that path for a static switch either. A static
		 * parameter is not a rapid-iteration candidate, so UNiagaraStackFunctionInput::SetLocalValue
		 * takes its other branch -- "for static switch inputs the override pin is on the owning function
		 * call node" -- and that branch is four steps built entirely from exported symbols and public
		 * fields. So this is not a workaround for the API; it is the same thing the editor does.
		 *
		 * The static-flagged type comes off the pin rather than being synthesized, which is what makes
		 * the whole approach work: the flag that cannot be sent through the API is already sitting there.
		 *
		 * `bOutNotASwitch` distinguishes "this module declares no switch by that name" -- an ordinary
		 * input, asked speculatively, and the caller should use the normal write path -- from a real
		 * failure. The question is put to the module node rather than to the schema because the
		 * schema's `bIsStaticSwitch` is false for any module whose topology could not be probed.
		 *
		 * Linked values are handled here too, resolved against the module's own default binding:
		 * equal is a no-op, different is a worded refusal -- the call site has no link mechanism
		 * (a wire into the pin fails the digest; measured). They MUST not ride the API rail:
		 * SetLinkedParameterValue's unconditional RemoveOverridePin CastCheckeds the switch pin's
		 * owner as a parameter map set and appErrors -- a process death a legal .dfs could trigger
		 * from a legal `.dfs`. The fluid templates survived that rail only through the
		 * engine's value-unchanged early-out.
		 */
		static bool SetStaticSwitchByPin(const FStackAddress& ModuleAddress, FName SwitchVariableName,
			const FInputValue& Value, bool& bOutNotASwitch, TArray<FString>& OutErrors);

		/**
		 * Writes a static-typed input that is *not* one of the module's own switches.
		 *
		 * The engine keeps override pins in two places, and says so where it writes them: a static
		 * switch's pin is on the owning function call node, and an ordinary parameter's is on the
		 * override parameter map set node. SetStaticSwitchByPin covers the first. This covers the
		 * second -- a `Module.X` parameter whose type carries the static flag because it drives a
		 * switch inside the module, which is therefore not in the module's own switch list and has no
		 * pin on its node.
		 *
		 * FNiagaraStackGraphUtilities::GetOrCreateStackFunctionInputOverridePin does the entire
		 * find-or-create for it and is exported, so unlike the first path nothing has to be replicated.
		 */
		static bool SetStaticInputByOverridePin(const FStackAddress& ModuleAddress, FName InputName,
			const FNiagaraTypeDefinition& InputType, const FInputValue& Value, TArray<FString>& OutErrors);

		/**
		 * Writes a dynamic input into an input and binds the node it creates to a script version.
		 *
		 * Dynamic inputs are versioned exactly as modules are, and the revisions are just as
		 * disruptive: `MakeFloatFromLinearColor`'s `Channel` moved from one enum asset to a different
		 * one, so an authored `Channel = R` and a freshly created call's `Channel = Red` are not the
		 * same input taking different spellings -- they are different types.
		 *
		 * The node is identified by what appeared: the graph's function-call nodes are counted before
		 * the write and after, and the one that is new is the one this call made. That is exact even
		 * when the same dynamic input already appears elsewhere in the graph, which name matching and
		 * script matching are not.
		 */
		static bool SetDynamicInputAtVersion(const FStackAddress& InputAddress, UNiagaraScript* DynamicInput,
			const FGuid& VersionGuid, TArray<FString>& OutErrors);

		/**
		 * The version the calls to a given dynamic input in this emitter's graph are bound to.
		 *
		 * Fails when they disagree rather than picking one. There is no read path from a chain address
		 * to its node -- the external edit API reports a chain as values, not as graph nodes, and the
		 * override-pin lookup that would resolve it is not exported -- so the answer is "what every
		 * call to this script in this graph is using", and it is only an answer while that is one
		 * thing. In authored content it is: the calls were all made at the same time.
		 */
		static bool GetDynamicInputScriptVersion(const FStackAddress& EmitterAddress,
			const UNiagaraScript* DynamicInput, FScriptVersion& OutVersion, TArray<FString>& OutErrors);

		/**
		 * The FName spelling of an ENiagaraScriptUsage value, e.g. "ParticleUpdateScript".
		 * Derived from reflection rather than hardcoded so it stays in lockstep with the API's own
		 * ScriptUsageFromName lookup.
		 */
		static FName ScriptNameForStack(EStackKind Kind);
		static bool StackForScriptName(FName ScriptName, EStackKind& OutKind);

		/** Resolves `SpriteRenderer` and friends to the matching UNiagaraRendererProperties subclass. */
		static UClass* FindRendererClass(const FString& TypeName);
		/** Inverse of FindRendererClass, for the decompiler. */
		static FString RendererTypeNameForClass(const UClass* Class);

		/**
		 * For an array-of-struct property such as `Meshes` or `OverrideMaterials`, the one field inside
		 * each element that holds an asset reference, plus that element type's default JSON.
		 *
		 * plan-v3 E4-3. Found by reflection rather than by a per-property table: `Meshes` elements are
		 * FNiagaraMeshRendererMeshProperties and `OverrideMaterials` elements are
		 * FNiagaraMeshMaterialOverride, and each happens to carry exactly one object property -- but a
		 * hard-coded pair of names would be wrong the first time a renderer adds a third such array.
		 * Fails when the element carries zero or several object fields, because then "the reference"
		 * is not a well-defined thing and guessing one would write the wrong field.
		 *
		 * @param JsonPropertyName  the JSON spelling, i.e. the UPROPERTY name with a lowercase initial
		 * @param OutReferenceField the JSON spelling of the reference field, e.g. "mesh"
		 * @param OutElementDefaults a default-constructed element, serialised, for gap detection
		 */
		static bool GetArrayElementReferenceField(const UClass* RendererClass, const FString& JsonPropertyName,
			FString& OutReferenceField, FString& OutElementDefaultsJson, TArray<FString>& OutErrors);
	};
}
