#pragma once

#include "CoreMinimal.h"
#include "DreamFXDiagnostics.h"

/**
 * DreamFXLang AST.
 *
 * Deliberately reflection-free plain C++: nothing here is a USTRUCT. The AST never crosses a
 * serialisation boundary -- text goes in, Niagara assets come out -- and keeping UHT out of the
 * runtime module keeps its build cheap.
 *
 * Every node carries the source location of its first token so that DFX6xxx diagnostics (Niagara
 * compile events, which only know about stack references) can be mapped back to a line and column.
 */
namespace UE::DreamFX
{
	/** Which of the six script stacks a statement block targets. */
	enum class EStackKind : uint8
	{
		SystemSpawn,
		SystemUpdate,
		EmitterSpawn,
		EmitterUpdate,
		ParticleSpawn,
		ParticleUpdate,

		/** Reserved: named GPU simulation stage (`Stage <name> = {}`). Parsed, rejected at lowering in v1. */
		SimulationStage,
		/** An OnEvent stack, identified by its handler id within the emitter. */
		EventHandler,
	};

	DREAMFX_API const TCHAR* LexStackKind(EStackKind Kind);
	DREAMFX_API bool ParseStackKind(const FString& Text, EStackKind& OutKind);
	/** True for the two stacks that live at system scope and are written at the top level of a .dfs. */
	DREAMFX_API bool IsSystemScopeStack(EStackKind Kind);

	enum class EValueKind : uint8
	{
		/** Numeric literal. bIsIntegerLiteral distinguishes `24` from `24.0` for the L7 conversion rules. */
		Number,
		Bool,
		/** Quoted string -- asset paths, descriptions. */
		String,
		/**
		 * A dotted name: `Once`, `Random_Range`, `User.SparkSpeed`, `Particles.Velocity`.
		 * Resolved into an enum literal or a linked parameter at lowering time, once the target
		 * input's type is known.
		 */
		Name,
		/** `(1, 0.72, 0.25, 1)` -- component count decides the concrete Niagara type. */
		Vector,
		/** `[ "a", "b" ]` */
		Array,
		/** `Foo(A = 1, B = 2)` -- dynamic input, or an L6 builtin like `normalize(...)`. */
		Call,
		/** `hlsl { ... }` -- raw, unescaped body. */
		Hlsl,
		/** `curve { 0.0 -> 1.0; ... }` */
		Curve,
		/** `-X` */
		Negate,
		/** `A + B`, `A * B`, ... Text holds the operator. */
		Binary,
	};

	struct FValue;
	using FValuePtr = TSharedPtr<FValue>;

	/** `Name = Value` inside a call's argument list. */
	struct FNamedArgument
	{
		FString Name;
		FValuePtr Value;
		FSourceLocation Location;
	};

	/** One `0.7 -> 0.85 [ Interp=Cubic; Arrive=-0.4; Leave=-1.2 ]` entry of a curve literal. */
	struct FCurveKey
	{
		float Time = 0.0f;
		float Value = 0.0f;

		/** Auto | Cubic | Linear | Constant. Empty means Auto. */
		FString Interpolation;

		/**
		 * Auto | User | Break | None. Empty means "infer": User when a tangent was written, Auto
		 * otherwise, which is what every source written before this attribute existed meant.
		 *
		 * Break is the one that had to be spelled out. It is how a key holds two independent
		 * tangents -- a corner -- and a rebuild that quietly reads it as Auto puts a smooth curve
		 * where the author drew a corner.
		 */
		FString TangentMode;

		bool bHasArrive = false;
		float ArriveTangent = 0.0f;
		bool bHasLeave = false;
		float LeaveTangent = 0.0f;

		FSourceLocation Location;
	};

	struct FValue
	{
		EValueKind Kind = EValueKind::Number;
		FSourceLocation Location;

		/**
		 * The value's own byte range in the parsed text, `[StartOffset, EndOffset)`.
		 *
		 * A location is a line and a column, which is enough to point a reader at a value and not
		 * enough to rewrite one: the writer has to know exactly which characters the value occupies.
		 * The end is the end of the value's LAST token rather than the start of the next one, because
		 * whatever sits between the two -- a trailing comment above all -- belongs to neither and has
		 * to survive a minimal rewrite.
		 *
		 * INDEX_NONE on a node the parser never saw (a synthesized value, or a node built by a test).
		 */
		int32 StartOffset = INDEX_NONE;
		int32 EndOffset = INDEX_NONE;

		/** Number / Bool payload. */
		double Number = 0.0;
		bool bBool = false;
		/** True when the literal was written without a decimal point or exponent (L7). */
		bool bIsIntegerLiteral = false;

		/** String payload, dotted name, HLSL body, call callee, or binary operator. */
		FString Text;

		/** Vector components, array elements, or positional call arguments. */
		TArray<FValuePtr> Elements;

		/** Named call arguments. */
		TArray<FNamedArgument> Arguments;

		/**
		 * `MakeFloatFromLinearColor@1.0(...)`: which version of a dynamic input script to call.
		 *
		 * The same pin a module statement carries, for the same reason (plan-v5 R1b): a dynamic input
		 * is versioned too, and a revision can move an input to a different enum entirely -- the
		 * `Channel` of MakeFloatFromLinearColor went from ENiagaraLinearColor_Channels (`R`, `G`, `B`)
		 * to ENiagaraFloatFromLinearColorOptions (`Red`, `Green`, `Blue`). Empty means "whichever
		 * version the asset exposes", which is what a hand-written call wants.
		 */
		FString VersionPin;

		/** Curve literal keys. */
		TArray<FCurveKey> CurveKeys;

		/** Binary operands (Kind == Binary), or the single operand of Negate in Left. */
		FValuePtr Left;
		FValuePtr Right;

		static DREAMFX_API FValuePtr MakeNumber(double InNumber, bool bInteger, const FSourceLocation& Loc);
		static DREAMFX_API FValuePtr MakeBool(bool bInValue, const FSourceLocation& Loc);
		static DREAMFX_API FValuePtr MakeString(const FString& InText, const FSourceLocation& Loc);
		static DREAMFX_API FValuePtr MakeName(const FString& InText, const FSourceLocation& Loc);
		static DREAMFX_API FValuePtr Make(EValueKind InKind, const FSourceLocation& Loc);

		/** True for Number/Bool/String/Vector -- values needing no schema knowledge to evaluate. */
		DREAMFX_API bool IsLiteral() const;

		/** Debug/round-trip rendering. Not a promise of byte-identical reproduction (see L6). */
		DREAMFX_API FString ToSourceString() const;
	};

	/** `[ Group="Burst"; SortPriority=10; StaticSwitch ]` -- a flag-only attribute has an empty Value. */
	struct FAttribute
	{
		FString Key;
		FValuePtr Value;
		FSourceLocation Location;
	};

	/** `Key = Value;` inside Settings or a renderer block. */
	struct FPropertyEntry
	{
		FString Name;
		FValuePtr Value;
		FSourceLocation Location;
		FString SourceFile;
	};

	/**
	 * One entry of a `Properties = {}` (user parameters) or `Inputs = {}` (module inputs) block:
	 * `float SparkCount = 24.0 [ Group="Burst" ]`.
	 */
	struct FParameterDecl
	{
		/** `float`, `Color`, `Vector`, `Texture2D`, `DI` ... */
		FString TypeName;
		/** Inner type of `DI<SkeletalMesh>`; empty otherwise. */
		FString InnerTypeName;
		FString Name;
		/** May be null: `DI<SkeletalMesh> TargetMesh [ Group="Bind" ]` declares without a default. */
		FValuePtr DefaultValue;
		TArray<FAttribute> Attributes;
		FSourceLocation Location;
		FString SourceFile;

		DREAMFX_API const FAttribute* FindAttribute(const TCHAR* Key) const;
		DREAMFX_API bool HasAttribute(const TCHAR* Key) const;

		/** Exclusive character offset of the last declaration token in the parsed source. */
		int32 EndOffset = INDEX_NONE;
	};

	enum class EStatementKind : uint8
	{
		/** `ModuleName(Input = Value, ...)` */
		ModuleCall,
		/** `Namespace.Var = Value` */
		Assignment,
	};

	struct FStatement
	{
		EStatementKind Kind = EStatementKind::ModuleCall;
		FSourceLocation Location;
		FString SourceFile;

		/** Module name or path for ModuleCall; fully qualified assignment target otherwise. */
		FString Name;

		/**
		 * Optional type on an assignment: `float Particles.Moon.Flicker = hlsl { ... }`.
		 *
		 * L2 types a new attribute from its right-hand side, which works for literals and stops
		 * working the moment the value is an expression, an hlsl block or a dynamic input -- none of
		 * which carry a type of their own. Writing the type is how an author says what they meant,
		 * instead of the compiler guessing.
		 */
		FString TypeName;
		FString InnerTypeName;

		/** R7 `ModuleName@Version` pin. Empty when unpinned. */
		FString VersionPin;

		/**
		 * `disabled GravityForce(...)` -- the module is in the stack but does not run (plan-v3 E4-2).
		 *
		 * Niagara's own "keep it but turn it off" state, which authors use to park an experiment
		 * without losing its inputs. Without a spelling for it the decompiler had to drop the flag,
		 * and a re-import silently switched six third-party modules back on.
		 *
		 * Also applies to assignments. Consecutive assignments fold only while their enabled
		 * state agrees, so a disabled assignment never disables an active neighbour.
		 */
		bool bDisabled = false;

		/**
		 * `Grid3D_ResampleFloat() as Grid3D_ResampleFloat003;` -- the function call NODE's name,
		 * when it is not simply the module asset's (ModuleCall statements only; empty otherwise).
		 *
		 * The node name is load-bearing the moment anything links `Output.<node>.<value>`: those
		 * links resolve by the node's display name, the engine numbers fresh nodes by add order,
		 * and an original whose numbering carries the scars of years of editing (a 003 whose
		 * siblings were deleted) rebuilds with different numbers -- every output link then dangles
		 * as "read before set". The suffix pins the rebuilt node to the original's name.
		 */
		FString InstanceName;

		/** ModuleCall inputs. */
		TArray<FNamedArgument> Arguments;

		/** Assignment right-hand side. */
		FValuePtr Value;

		/** Innermost enclosing `#Region` label. v1 keeps this as text only (L5). */
		FString Region;

		/**
		 * The statement's own byte range in the parsed text, `[StartOffset, EndOffset)`, from its
		 * first token (a `disabled` prefix included) through its last one (the `;` when written).
		 *
		 * The same argument the value spans carry, one level up: a value span is enough to REWRITE a
		 * literal, and a statement span is what it takes to DELETE the line that holds it -- or to
		 * know where a new line goes. Leading indentation and the trailing newline are deliberately
		 * outside it, because they belong to the line rather than to the statement, and only the
		 * writer knows which of the two it is changing.
		 *
		 * INDEX_NONE on a statement the parser never saw (built by the merge of a `.dfe`, or by a
		 * test).
		 */
		int32 StartOffset = INDEX_NONE;
		int32 EndOffset = INDEX_NONE;
	};

	/** `Bind SpriteSize -> Particles.SpriteSize;` */
	struct FRendererBinding
	{
		FString PropertyName;
		FString Target;
		FSourceLocation Location;

		/**
		 * The target name's own byte range, for the same reason a value has one: a `Bind` is
		 * rewritten by splicing over the target's characters, so a comment between the arrow and the
		 * name has to survive.
		 */
		int32 TargetStartOffset = INDEX_NONE;
		int32 TargetEndOffset = INDEX_NONE;
	};

	struct FRenderer
	{
		/** `SpriteRenderer`, `MeshRenderer`, `RibbonRenderer`, ... */
		FString TypeName;
		/** Optional author-facing label. Not persisted to the asset -- renderers are addressed by index. */
		FString Name;
		TArray<FPropertyEntry> Properties;
		TArray<FRendererBinding> Bindings;
		/** Reserved `MaterialParam X = V;` entries (L8). Parsed, rejected at lowering in v1. */
		TArray<FPropertyEntry> MaterialParameters;
		FSourceLocation Location;
		FString SourceFile;

		/** Exclusive character offset of the last declaration token in the parsed source. */
		int32 EndOffset = INDEX_NONE;
	};

	/**
	 * The arguments of an `OnEvent(...)` block. Only meaningful on a stack whose Kind is
	 * EventHandler.
	 *
	 * The source is an emitter NAME: the asset stores the source's handle guid, which no rebuild can
	 * reproduce, so the name is the one spelling that survives the original/mirror boundary. The
	 * engine's legacy EventReceivers array is deliberately not carried -- its own header calls it
	 * legacy -- and neither are fields no corpus content sets; the asset-level diff is what promotes
	 * a field into this struct.
	 */
	struct FEventHandlerSpec
	{
		FString Source;
		FString Event;
		/** EveryParticle or SpawnedParticles, validated where the engine enum is visible. */
		FString Mode;
		int32 SpawnNumber = 0;
		TOptional<bool> UpdateAttributeInitialValues;
		TOptional<int32> MaxEventsPerFrame;
		TOptional<bool> RandomSpawnNumber;
		TOptional<int32> MinSpawnNumber;

		/** Stable ParticleEventScript identity within this emitter. Zero is the legacy singleton. */
		FGuid UsageId;
	};

	/** An integer fallback and an optional parameter overriding it, as stored by Niagara. */
	struct FStageIntegerBinding
	{
		TOptional<int32> Value;
		FString Binding;
	};

	/** Generic stage execution controls, separate from its stack and identity. */
	struct FSimulationStageExecutionSettings
	{
		TOptional<bool> DisablePartialParticleUpdate;
		TOptional<bool> ParticleIterationStateEnabled;
		FString ParticleIterationStateBinding;
		TOptional<FIntPoint> ParticleIterationStateRange;
		TOptional<bool> GpuDispatchForceLinear;
		TOptional<bool> OverrideGpuDispatchNumThreads;
		FString DirectDispatchType;
		FString DirectDispatchElementType;
		FStageIntegerBinding ElementCountX;
		FStageIntegerBinding ElementCountY;
		FStageIntegerBinding ElementCountZ;
		FStageIntegerBinding OverrideGpuDispatchNumThreadsX;
		FStageIntegerBinding OverrideGpuDispatchNumThreadsY;
		FStageIntegerBinding OverrideGpuDispatchNumThreadsZ;
	};

	/**
	 * Arguments of a Stage block. Name identifies the stage across rebuilds; omitted configuration
	 * starts from a fresh generic stage's defaults, including when the existing stage is reused.
	 */
	struct FSimulationStageSpec
	{
		FString Name;
		/** ENiagaraIterationSource entry (Particles / DataInterface / DirectSet). Empty = Particles. */
		FString Iteration;
		/**
		 * ENiagaraSimStageExecuteBehavior entry (Always / OnSimulationReset / NotOnSimulationReset).
		 * Empty = Always. Data-interface iteration stages only, per the engine's own tooltip; the
		 * census once ruled this "never non-default" through a truncated diff channel, and Ninja's
		 * Scatter stage runs NotOnSimulationReset.
		 */
		FString ExecuteBehavior;
		/**
		 * The bound data interface variable ("Emitter.PressureGrid"); implies DataInterface
		 * iteration. A name with no type, deliberately: the engine resolves the iteration grid by
		 * name at compile time and never reads the binding's stored type -- authored assets ship
		 * with type handles that resolve to garbage in later sessions and work anyway.
		 */
		FString DataInterface;
		TOptional<int32> NumIterations;
		TOptional<bool> Enabled;

		/**
		 * The parameter driving the count / the enabled flag, when one does.
		 *
		 * Both knobs are a value OR a link, and the link is the interesting half: a stage whose
		 * Enabled is bound runs when the effect says so, and a rebuild that keeps only the literal
		 * flag runs it always -- Ninja's debug slice drew over the fluid on every frame of every
		 * mirror for exactly that reason. NumIterations keeps its number as well as its link,
		 * because the engine stores both (the number is the fallback the binding overrides).
		 */
		FString EnabledBinding;
		FString NumIterationsBinding;
		FSimulationStageExecutionSettings Execution;
	};

	struct FStack
	{
		EStackKind Kind = EStackKind::ParticleUpdate;
		/** Stage / event handler name; empty for the six built-in stacks. */
		FString Name;
		/** `OnEvent(...)` arguments; default-constructed on every other stack kind. */
		FEventHandlerSpec Handler;
		/** `Stage(...)` arguments; default-constructed on every other stack kind. */
		FSimulationStageSpec Stage;
		TArray<FStatement> Statements;
		FSourceLocation Location;

		/**
		 * The file these statements were parsed from.
		 *
		 * Carried per stack because a `from "..."` emitter merges stacks out of two files, and a
		 * diagnostic reporting a .dfe's line number against the .dfs's path sends the reader to the
		 * wrong place entirely.
		 */
		FString SourceFile;

		/**
		 * Byte offset one past the `}` that closes the block; INDEX_NONE on a stack no parser
		 * produced.
		 *
		 * A writer that has to append a statement to a stack needs the closing brace's position, and
		 * nothing else in the tree knows it: the statements stop before it, and the stack's own
		 * Location points at its keyword.
		 */
		int32 EndOffset = INDEX_NONE;
	};

	struct FEmitter
	{
		FString Name;
		/** `Emitter Flash from "DFX/Emitters/E_MoonFlashCard"` -- copy semantics in v1 (R3). */
		FString FromPath;
		FSourceLocation FromLocation;
		/** Origin of FromPath, preserved when a system inherits this emitter from another .dfs. */
		FString FromSourceFile;
		/** Native Niagara parent asset; distinct from source-file copy/merge. */
		FString NativeParentPath;
		FString NativeParentVersion;
		FSourceLocation NativeParentLocation;

		TArray<FPropertyEntry> Settings;

		/**
		 * `Defaults = { float Particles.MySize = 1.0; }` -- what a read of a parameter produces when
		 * nothing set it earlier in the stack.
		 *
		 * Assignment statements, the same shape the stacks use, because that is what they are: the
		 * difference is only *when* they apply. Without them a round trip turns every defaulted
		 * attribute into one Niagara refuses to compile a read of, which is where four of the
		 * remaining rebuild failures came from.
		 */
		TArray<FStatement> Defaults;

		TArray<FStack> Stacks;
		TArray<FRenderer> Renderers;
		FSourceLocation Location;

		DREAMFX_API const FStack* FindStack(EStackKind Kind) const;

		/** Exclusive character offset of the last declaration token in the parsed source. */
		int32 EndOffset = INDEX_NONE;
	};

	/**
	 * One `Patch Name = Tube(65, 17, Copies = 3) { ... }` of a DynamicMesh block: a grid of vertices,
	 * repeated, and the HLSL that computes each vertex.
	 */
	struct FDynamicMeshPatch
	{
		FString Name;
		/** The topology call, as written: Kind Call, Text the topology, counts positional, options named. */
		FValuePtr Topology;
		/** Raw HLSL statements, run once per vertex (more under Normals = Auto). */
		FString Body;
		FSourceLocation BodyLocation;
		FSourceLocation Location;
	};

	/**
	 * `DynamicMesh Name { Settings, Inputs, Renderer, Draw, Patch ... }` at the top level of a .dfs --
	 * procedural geometry a GPU simulation writes into a Niagara dynamic mesh every frame.
	 *
	 * Sugar, in the sense that it lowers to nothing the language could not already say: a user parameter,
	 * emitters, and generated modules (Docs/language/dynamic-mesh.md). It is its own node rather than a
	 * text macro because the lowering has to count vertices and triangles, place sections, and work around
	 * engine defects -- arithmetic an author should never have to do by hand, and the reason
	 * gen_polar_dyn.py existed.
	 */
	struct FDynamicMesh
	{
		FString Name;
		TArray<FPropertyEntry> Settings;
		/** `Inputs = { DI<Texture> Shape = User.Shape; ... }` -- typed names, each with the value to pass. */
		TArray<FParameterDecl> Inputs;
		/** `Renderer = { SortOrderHint = 10; }` -- extra properties of the mesh renderer that draws it. */
		TArray<FPropertyEntry> RendererProperties;
		/** `Draw = { ... }` -- appended to the drawing particle's ParticleUpdate. Empty when not written. */
		FStack Draw;
		TArray<FDynamicMeshPatch> Patches;
		/**
		 * How many `Emitter` blocks precede this block in its source: where its emitters are inserted, so
		 * emitter order -- which the build keeps -- follows the text.
		 */
		int32 EmitterIndex = 0;
		FSourceLocation Location;
		FString SourceFile;

		/** Exclusive character offset of the last declaration token in the parsed source. */
		int32 EndOffset = INDEX_NONE;
	};

	enum class EDocumentKind : uint8
	{
		System,
		Emitter,
		Module,
		DynamicInput,
	};

	DREAMFX_API const TCHAR* LexDocumentKind(EDocumentKind Kind);

	struct FDocument
	{
		EDocumentKind Kind = EDocumentKind::System;

		/** `Name="Systems/NS_ToonHitSpark"` -- package path relative to the resolved root. */
		FString Name;
		/** `Root="Plugin.MoonToon"` -- empty means the project content root. */
		FString Root;
		FSourceLocation HeaderLocation;
		/** Optional .dfs source parent, resolved relative to this source before source-root lookup. */
		FString ParentPath;
		FSourceLocation ParentLocation;

		/** Absolute path of the file this was parsed from. */
		FString SourceFilePath;
		/** Hash of the source text, for the 4.6 provenance stamp. */
		FString SourceHash;

		TArray<FPropertyEntry> Settings;

		/** `Properties = {}` for a system, `Inputs = {}` for a module / dynamic input. */
		TArray<FParameterDecl> Parameters;

		/** System-scope stacks (SystemSpawn / SystemUpdate). */
		TArray<FStack> Stacks;

		/** System documents only. */
		TArray<FEmitter> Emitters;

		/** System documents only: `DynamicMesh` blocks, lowered into parameters and emitters at build time. */
		TArray<FDynamicMesh> DynamicMeshes;

		/** Emitter documents (.dfe) only. */
		FEmitter EmitterDefinition;

		/** Module / dynamic input documents (.dfm) only: the raw `Body = { }` text. */
		FString Body;
		FSourceLocation BodyLocation;

		DREAMFX_API const FPropertyEntry* FindSetting(const TCHAR* SettingName) const;
		DREAMFX_API const FStack* FindStack(EStackKind InKind) const;
	};

	/** Stable hash of source text, used by the provenance stamp to skip unchanged rebuilds. */
	DREAMFX_API FString HashSourceText(const FString& SourceText);
}
