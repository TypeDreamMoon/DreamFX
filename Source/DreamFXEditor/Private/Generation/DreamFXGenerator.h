#pragma once

#include "CoreMinimal.h"
#include "DreamFXDiagnostics.h"
#include "DreamFXTypes.h"

class UNiagaraSystem;

namespace UE::DreamFX::Editor
{
	struct FCompileValidationReport;

	struct FGenerateOptions
	{
		/** Save the package after a successful build. */
		bool bSave = true;

		/** Rebuild even when the provenance hash says the asset is already current. */
		bool bForce = false;

		/** Build a self-contained template into the transient package, never a named project asset. */
		bool bTemplatePreview = false;

		/** A single reviewed loss set. Ordinary force builds and all editor calls leave it empty. */
		FString ConfirmedLossId;

		/** A command-line -NoSave compares the candidate with the original, even on a hash hit. */
		bool bSafetyPreflight = false;

		/** Prevent different files in a commandlet invocation from sharing one mutable target. */
		TSet<FName>* ClaimedPackages = nullptr;

#if WITH_AUTOMATION_TESTS
		/** The incremental equivalence suite owns and discards both generated scratch packages. */
		FString DisposableAutomationPackage;
#endif

		/**
		 * Plan-doc 4.6-2. Reports what would happen and whether the asset has drifted, but writes
		 * nothing -- neither the asset nor the provenance stamp.
		 */
		bool bVerifyOnly = false;

		/**
		 * R7. A module whose exposed version moved since the asset was built is a warning by default
		 * and an error here.
		 *
		 * Warning is the right default because the usual cause is an engine upgrade, which every
		 * source in the tree hits at once and which a rebuild resolves; failing the gate on it would
		 * stop work for something a build fixes. Error is the right behaviour for a release branch,
		 * where "these assets were built against different modules than the text describes" is exactly
		 * what must not ship.
		 */
		bool bStrictVersions = false;

		/**
		 * Pipeline mode: issue the Niagara compile and return without waiting for it. The result
		 * carries a pending handle the caller must pass to FGenerator::Finalize -- that is where the
		 * compile diagnostics, the provenance stamp and the save happen. Everything before the
		 * compile behaves exactly as the synchronous path, and a build that fails before the compile
		 * returns no handle.
		 */
		bool bDeferCompile = false;

		/**
		 * Write only what changed since the asset was last built, instead of clearing and rebuilding
		 * every stack.
		 *
		 * The baseline is the plan digest the previous successful build stored in the asset's
		 * metadata. Whenever that baseline cannot be trusted -- no digest, another generator version or
		 * write backend, or an asset whose facts no longer match what the digest recorded because
		 * somebody edited it by hand -- the build falls back to the full rebuild and says why. The
		 * result is required to be the asset a full rebuild would produce; the full rebuild stays the
		 * reference the incremental path is tested against.
		 */
		bool bIncremental = false;

		/** Require a current compute shader map on an enabled GPU emitter before any save. */
		bool bStrictGpu = false;
		/** Optional destination for this build's final compile evidence, including failures. */
		TSharedPtr<FCompileValidationReport> CompileReport;
	};

	/** What an incremental build did, or why it did not. */
	struct FIncrementalReport
	{
		/** The caller asked for an incremental build. */
		bool bRequested = false;

		/** The incremental path wrote the asset. False means the full rebuild ran. */
		bool bApplied = false;

		/** Why the full rebuild ran instead, when it was requested and not applied. */
		FString FallbackReason;

		int32 EmittersRebuilt = 0;
		int32 StacksRebuilt = 0;
		int32 InputsWritten = 0;
		int32 InputsReset = 0;

		/** The compiled scripts were still current after the writes: nothing needed compiling. */
		bool bCompileSkipped = false;

		FString ToString() const;
	};

	/** A deferred build between its compile request and its finalize. Opaque outside the generator. */
	struct FPendingBuild;

	struct FGenerateResult
	{
		bool bSucceeded = false;
		/** True when the provenance hash matched and no work was done. */
		bool bSkipped = false;
		/** True when -verify found the asset out of step with its source. */
		bool bDrifted = false;

		UNiagaraSystem* System = nullptr;
		FString AssetPath;

		/** Set when Options.bDeferCompile reached the compile request; consumed by FGenerator::Finalize. */
		TSharedPtr<FPendingBuild> Pending;

		FIncrementalReport Incremental;
	};

	/**
	 * One `Settings` key, read back out of the asset's properties JSON in its source spelling.
	 *
	 * The inverse of the plan side's `PlanSettings`, and it lives here rather than in the reader
	 * because the two settings tables above it are the contract: a key the plan writes and a key this
	 * recognises are the same list, and a second copy of that list would drift from it exactly the way
	 * the decompiler's own field table was measured to (write-back-coverage.md 3.8).
	 *
	 * @param bSystemScope  system settings when true, emitter settings when false.
	 * @return false with a reason when the key is not a setting, or the value has no spelling.
	 */
	bool RenderSettingSource(const FString& SettingName, bool bSystemScope,
		const FString& PropertiesJson, FString& OutSource, FString& OutWhy);

	/**
	 * The asset's JSON value for one `Settings` key, found through the same table row the plan writes
	 * through -- the source spelling and the property path differ for most settings. Null when the key
	 * is not a setting or the asset holds nothing there.
	 */
	TSharedPtr<FJsonValue> FindSettingJson(const FString& SettingName, bool bSystemScope,
		const TSharedPtr<FJsonObject>& PropertiesJson);

	/**
	 * The JSON one declared property writes, taken from the same code path the plan writes through.
	 *
	 * This is how a reader decides whether a text already MEANS what the asset holds, which is not a
	 * question about spelling: `Material = "Plugin.MoonToon:Materials/FX/M_Chunk"` and the asset's
	 * absolute `/MoonToon/Materials/FX/M_Chunk` are the same value written two ways, and a comparison
	 * on characters would rewrite the line -- breaking, on its own, the invariant that a pull with
	 * nothing to do does not touch a byte. Converting the text's value with the generator's own
	 * converter and comparing the JSON is the only comparison that cannot disagree with the build.
	 *
	 * @param bSystemScope  which settings table the key belongs to; ignored for a renderer property.
	 * @param RendererClass non-null for a renderer property block, whose keys are property names and
	 *                      whose array-valued keys need the element-struct wrapping the plan applies.
	 * @return false when the value cannot be put in JSON at all -- the caller reports and skips.
	 */
	bool LowerDeclaredPropertyToJson(const FPropertyEntry& Property, bool bSystemScope,
		const FString& DefaultRoot, const UClass* RendererClass, TSharedPtr<FJsonValue>& OutJson);

	/**
	 * Text to Niagara asset.
	 *
	 * Failure ordering matters (plan 4.5): everything that can fail -- parsing, module resolution,
	 * input name checks, value lowering -- runs to completion against an in-memory plan before the
	 * first mutation. DreamShader's regeneration notes call out the opposite ordering as a real
	 * defect: a syntax error after the old graph was cleared leaves the asset empty. Here a failed
	 * build leaves the previous asset untouched.
	 */
	class FGenerator
	{
	public:
		static FGenerateResult GenerateFromFile(const FString& FilePath, const FGenerateOptions& Options,
			FDiagnosticSink& Diagnostics);

		static FGenerateResult Generate(const FDocument& Document, const FGenerateOptions& Options,
			FDiagnosticSink& Diagnostics);

		/** Completes a deferred build: waits for its compile, reports, stamps and saves. */
		static bool Finalize(const TSharedPtr<FPendingBuild>& Pending, FDiagnosticSink& Diagnostics);

		/** Non-blocking: advances a deferred build's compile one step; true when Finalize would not wait. */
		static bool IsCompileComplete(const TSharedPtr<FPendingBuild>& Pending);
	};
}
