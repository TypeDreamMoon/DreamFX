#pragma once

#include "CoreMinimal.h"

class UObject;

namespace UE::DreamFX::Editor
{
	/**
	 * The provenance stamp described in plan 4.6-1: enough information on a generated asset to answer
	 * "where did this come from, and is it still in sync?".
	 */
	struct FProvenanceStamp
	{
		/** Source path relative to the directory SourceRoot names, e.g. "Systems/NS_ToonHitSpark.dfs". */
		FString SourceRelativePath;
		/**
		 * The directory SourceRelativePath is relative to: `Game` for the project's source root,
		 * `Plugin.<Name>` for a plugin's source root, `Project` for a source outside every root but
		 * inside the project directory, and empty for a source outside the project too -- then
		 * SourceRelativePath is only the file name.
		 *
		 * These two are the whole stored location. The same checkout at another absolute path names the
		 * same source, and the asset says nothing about where any one machine keeps it: generated
		 * assets are committed, and an absolute path would carry a drive and a user name into every
		 * repository that commits one. FProvenance::ResolveSourceFile turns it into a file on this
		 * machine at the moment it is needed.
		 */
		FString SourceRoot;
		/**
		 * The absolute path a stamp written by DreamFX before this change stored as
		 * `DreamFX.SourceFullPath`. Read so such an asset still finds its source, and never written: a
		 * stamp that carries one is not current (FProvenance::IsSourceLocationCurrent), so the next
		 * build of the asset rewrites its stamp without it.
		 */
		FString LegacySourceFullPath;
		/** Hash of source text and source dependencies at generation time. */
		FString SourceHash;
		/** Generator version. Bumping it forces every asset to regenerate on the next build. */
		FString GeneratorVersion;
		/** Package paths of every module asset used, so R7 drift can be reported. */
		TArray<FString> ModuleDependencies;

		/**
		 * R7, stamp v2: each dependency's exposed version at build time, keyed by asset path and
		 * spelled "Major.Minor:Guid".
		 *
		 * This is the whole mechanism behind "the engine upgraded and a module I use changed under
		 * me". The source hash cannot see it -- the text is byte-identical and the asset it resolves
		 * to is a different thing than it was. Nothing else in the build notices.
		 */
		TMap<FString, FString> ModuleVersions;

		/**
		 * The plan this build applied (FPlanDigest, as JSON): the baseline the next incremental build
		 * diffs against. Empty for a stamp written by anything other than a system build -- writing an
		 * empty one removes it, so an asset that changed any other way can never be patched against a
		 * plan that no longer describes it.
		 */
		FString PlanDigest;

		bool IsValid() const { return !SourceHash.IsEmpty(); }

		/** The stamp names a source file at all: the "is this a generated asset" test the menus use. */
		bool HasSourceLocation() const { return !SourceRelativePath.IsEmpty() || !LegacySourceFullPath.IsEmpty(); }
	};

	/**
	 * Stores the stamp as package metadata.
	 *
	 * UNiagaraSystem does not implement IInterface_AssetUserData, so the AssetUserData route the plan
	 * assumed is not available on a stock engine. Package metadata is the closest equivalent that
	 * needs no engine change: it is per-object, arbitrary key/value, editor-only, and travels with the
	 * asset through save, copy and rename.
	 */
	class FProvenance
	{
	public:
		/** Bump when the generator's output changes in a way that must invalidate cached assets. */
		static const TCHAR* GetGeneratorVersion();

		/** Stable across checkout locations and dependency discovery order; no dependencies preserves the raw hash. */
		static FString HashWithSourceDependencies(const FString& SourceHash, const TMap<FString, FString>& Dependencies);

		static void Write(UObject* Asset, const FProvenanceStamp& Stamp);
		static bool Read(const UObject* Asset, FProvenanceStamp& OutStamp);
		static void Clear(UObject* Asset);
		/** Keep source ownership, but never let a failed disk save establish a valid build baseline. */
		static void InvalidateBuild(UObject* Asset);

		/** True when the asset was generated from this source and the source has not changed since. */
		static bool IsUpToDate(const UObject* Asset, const FString& SourceHash);

		/** The pseudo-root of a source outside every source root but inside the project directory. */
		static constexpr const TCHAR* ProjectRootName = TEXT("Project");

		/** Fills SourceRoot and SourceRelativePath for a source file, and clears LegacySourceFullPath. */
		static void SetSourceLocation(FProvenanceStamp& Stamp, const FString& SourceFilePath);

		/**
		 * A moved or renamed source must refresh the stored location even when its text is unchanged.
		 *
		 * Compared by root and root-relative path, not by absolute path: another checkout of the same
		 * tree (a teammate, CI, the test host) names the same source, and treating it as moved would
		 * make every build on every machine rebuild and resave every asset. A stamp that still carries
		 * the absolute path of an older DreamFX is never current, which is how that path leaves the
		 * asset: the next build rewrites the stamp.
		 */
		static bool IsSourceLocationCurrent(const UObject* Asset, const FString& SourceFilePath);

		/**
		 * The stamped source on this machine: the root-relative path under the current directory of the
		 * root of the same name, else the absolute path an older stamp recorded, when that exists.
		 */
		static bool ResolveSourceFile(const FProvenanceStamp& Stamp, FString& OutFile);

		/**
		 * The stored location as one string for messages, spelled the way an asset reference is:
		 * "Plugin.DreamCity:FX/NS_X.dfs", "Game:Systems/NS_X.dfs". Machine independent, unless the
		 * stamp is an older one that only knows an absolute path.
		 */
		static FString DescribeSourceLocation(const FProvenanceStamp& Stamp);
	};
}
