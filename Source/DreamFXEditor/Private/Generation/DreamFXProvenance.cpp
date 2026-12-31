#include "DreamFXProvenance.h"

#include "DreamFXTypes.h"
#include "Misc/Paths.h"
#include "SourceFiles/DreamFXPaths.h"

#include "UObject/MetaData.h"
#include "UObject/Object.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor
{
	namespace
	{
		const TCHAR* const KeySourcePath     = TEXT("DreamFX.SourcePath");
		/** Read, never written: older stamps kept the building machine's absolute path here. */
		const TCHAR* const KeySourceFullPath = TEXT("DreamFX.SourceFullPath");
		const TCHAR* const KeySourceRoot     = TEXT("DreamFX.SourceRoot");
		const TCHAR* const KeySourceHash     = TEXT("DreamFX.SourceHash");
		const TCHAR* const KeyGenerator      = TEXT("DreamFX.GeneratorVersion");
		const TCHAR* const KeyModules        = TEXT("DreamFX.ModuleDependencies");
		const TCHAR* const KeyModuleVersions = TEXT("DreamFX.ModuleVersions");
		const TCHAR* const KeyPlanDigest     = TEXT("DreamFX.PlanDigest");

		FMetaData* GetPackageMetaData(const UObject* Asset)
		{
			if (Asset == nullptr)
			{
				return nullptr;
			}
			UPackage* Package = Asset->GetOutermost();
			return Package ? &Package->GetMetaData() : nullptr;
		}
	}

	const TCHAR* FProvenance::GetGeneratorVersion()
	{
		// Format: <language revision>.<generator revision>. The language part changes when source that
		// used to compile no longer means the same thing; the generator part when the emitted asset
		// shape changes. Either one invalidates every cached asset.
		//
		// 1.1 -- stamp v2 (plan-v2 W3): module version GUIDs. Bumped because an asset stamped by 1.0
		// has no versions recorded, and treating "absent" as "unchanged" would make the check useless
		// on exactly the assets that predate it.
		// 1.2 -- dependency-aware source stamps and corrected generation/round-trip semantics.
		// 1.3 -- native emitter/source system inheritance and verified VM completion.
		// 1.4 -- precise expressions and initialized, collision-free attribute writeback.
		// 1.5 -- the system's fixed-bounds flag is a managed setting (UseFixedBounds), implied by a
		//        declared FixedBounds box.
		// 1.6 -- reconcile stale rapid-iteration copies and dynamic overrides before stamping.
		// 1.7 -- explicit effect types, typed platform records and distinct event handler scripts.
		// Plan digest v2 records all event identities. Old stamps need a full safety-checked build.
		return TEXT("1.7");
	}

	FString FProvenance::HashWithSourceDependencies(const FString& SourceHash, const TMap<FString, FString>& Dependencies)
	{
		if (Dependencies.IsEmpty()) { return SourceHash; }
		TArray<FString> Paths;
		Dependencies.GetKeys(Paths);
		Paths.Sort();
		FString Fingerprint = SourceHash;
		for (const FString& Path : Paths)
		{
			Fingerprint += FString::Printf(TEXT("\n%d:%s=%s"), Path.Len(), *Path, *Dependencies[Path]);
		}
		return HashSourceText(Fingerprint);
	}

	void FProvenance::Write(UObject* Asset, const FProvenanceStamp& Stamp)
	{
		FMetaData* MetaData = GetPackageMetaData(Asset);
		if (MetaData == nullptr)
		{
			return;
		}

		MetaData->SetValue(Asset, KeySourcePath, *Stamp.SourceRelativePath);
		// Whatever the stamp says: an absolute path is exactly what a committed asset must not carry,
		// and this is where one written by an older DreamFX leaves it.
		MetaData->RemoveValue(Asset, KeySourceFullPath);
		MetaData->SetValue(Asset, KeySourceRoot, *Stamp.SourceRoot);
		MetaData->SetValue(Asset, KeySourceHash, *Stamp.SourceHash);
		MetaData->SetValue(Asset, KeyGenerator, *Stamp.GeneratorVersion);
		MetaData->SetValue(Asset, KeyModules, *FString::Join(Stamp.ModuleDependencies, TEXT(";")));

		// "path=1.0:guid" pairs. Sorted, so an unchanged build produces an unchanged stamp and the
		// asset does not show up as modified in a diff for no reason.
		TArray<FString> VersionPairs;
		VersionPairs.Reserve(Stamp.ModuleVersions.Num());
		for (const TPair<FString, FString>& Entry : Stamp.ModuleVersions)
		{
			VersionPairs.Add(FString::Printf(TEXT("%s=%s"), *Entry.Key, *Entry.Value));
		}
		VersionPairs.Sort();
		MetaData->SetValue(Asset, KeyModuleVersions, *FString::Join(VersionPairs, TEXT(";")));

		if (Stamp.PlanDigest.IsEmpty())
		{
			MetaData->RemoveValue(Asset, KeyPlanDigest);
		}
		else
		{
			MetaData->SetValue(Asset, KeyPlanDigest, *Stamp.PlanDigest);
		}
	}

	bool FProvenance::Read(const UObject* Asset, FProvenanceStamp& OutStamp)
	{
		FMetaData* MetaData = GetPackageMetaData(Asset);
		if (MetaData == nullptr || !MetaData->HasValue(Asset, KeySourceHash))
		{
			return false;
		}

		OutStamp.SourceRelativePath = MetaData->GetValue(Asset, KeySourcePath);
		OutStamp.LegacySourceFullPath = MetaData->GetValue(Asset, KeySourceFullPath);
		OutStamp.SourceRoot = MetaData->GetValue(Asset, KeySourceRoot);
		OutStamp.SourceHash = MetaData->GetValue(Asset, KeySourceHash);
		OutStamp.GeneratorVersion = MetaData->GetValue(Asset, KeyGenerator);

		const FString Modules = MetaData->GetValue(Asset, KeyModules);
		OutStamp.ModuleDependencies.Reset();
		if (!Modules.IsEmpty())
		{
			Modules.ParseIntoArray(OutStamp.ModuleDependencies, TEXT(";"), /*InCullEmpty=*/true);
		}

		OutStamp.PlanDigest = MetaData->GetValue(Asset, KeyPlanDigest);

		OutStamp.ModuleVersions.Reset();
		const FString Versions = MetaData->GetValue(Asset, KeyModuleVersions);
		if (!Versions.IsEmpty())
		{
			TArray<FString> VersionPairs;
			Versions.ParseIntoArray(VersionPairs, TEXT(";"), /*InCullEmpty=*/true);
			for (const FString& Pair : VersionPairs)
			{
				FString Path;
				FString Version;
				if (Pair.Split(TEXT("="), &Path, &Version))
				{
					OutStamp.ModuleVersions.Add(Path, Version);
				}
			}
		}

		return true;
	}

	void FProvenance::InvalidateBuild(UObject* Asset)
	{
		if (FMetaData* MetaData = GetPackageMetaData(Asset); MetaData && MetaData->HasValue(Asset, KeySourceHash))
		{
			MetaData->SetValue(Asset, KeySourceHash, TEXT(""));
			MetaData->RemoveValue(Asset, KeyGenerator);
			MetaData->RemoveValue(Asset, KeyPlanDigest);
		}
	}

	void FProvenance::Clear(UObject* Asset)
	{
		if (FMetaData* MetaData = GetPackageMetaData(Asset))
		{
			MetaData->RemoveValue(Asset, KeySourcePath);
			MetaData->RemoveValue(Asset, KeySourceFullPath);
			MetaData->RemoveValue(Asset, KeySourceRoot);
			MetaData->RemoveValue(Asset, KeySourceHash);
			MetaData->RemoveValue(Asset, KeyGenerator);
			MetaData->RemoveValue(Asset, KeyModules);
			MetaData->RemoveValue(Asset, KeyModuleVersions);
			MetaData->RemoveValue(Asset, KeyPlanDigest);
		}
	}

	bool FProvenance::IsUpToDate(const UObject* Asset, const FString& SourceHash)
	{
		FProvenanceStamp Stamp;
		if (!Read(Asset, Stamp))
		{
			return false;
		}

		// A generator upgrade invalidates the cache even when the source is byte-identical: the same
		// text can lower to a different asset after a generator change.
		return Stamp.SourceHash == SourceHash && Stamp.GeneratorVersion == GetGeneratorVersion();
	}

	namespace
	{
		FString NormalizeFullPath(const FString& Path)
		{
			FString FullPath = FPaths::ConvertRelativePathToFull(Path);
			FPaths::NormalizeFilename(FullPath);
			FPaths::CollapseRelativeDirectories(FullPath);
			return FullPath;
		}

		FString RootName(const FSourceRoot& Root)
		{
			return Root.RootToken.IsEmpty() ? FString(TEXT("Game")) : Root.RootToken;
		}

		/** The project directory, absolute, with the trailing slash a prefix test needs. */
		FString ProjectDirectory()
		{
			FString Directory = NormalizeFullPath(FPaths::ProjectDir());
			if (!Directory.EndsWith(TEXT("/")))
			{
				Directory += TEXT("/");
			}
			return Directory;
		}
	}

	void FProvenance::SetSourceLocation(FProvenanceStamp& Stamp, const FString& SourceFilePath)
	{
		Stamp.LegacySourceFullPath.Reset();
		Stamp.SourceRoot.Reset();
		Stamp.SourceRelativePath.Reset();
		if (SourceFilePath.IsEmpty())
		{
			return;
		}

		const FString FullPath = NormalizeFullPath(SourceFilePath);
		FSourceRoot OwningRoot;
		if (FDreamFXPaths::FindOwningRoot(FullPath, OwningRoot))
		{
			Stamp.SourceRoot = RootName(OwningRoot);
			Stamp.SourceRelativePath = FullPath;
			FPaths::MakePathRelativeTo(Stamp.SourceRelativePath, *(OwningRoot.Directory / TEXT("")));
			return;
		}

		// Outside every DFX root: a test fixture under Saved/, a scratch file next to the project. The
		// project directory is still a root every checkout has.
		const FString ProjectDir = ProjectDirectory();
		if (FullPath.StartsWith(ProjectDir, ESearchCase::IgnoreCase))
		{
			Stamp.SourceRoot = ProjectRootName;
			Stamp.SourceRelativePath = FullPath.RightChop(ProjectDir.Len());
			return;
		}

		// Outside the project as well, nothing about the location is portable, and a path relative to
		// the project would still spell out the directories above it. Only the name is kept.
		Stamp.SourceRelativePath = FPaths::GetCleanFilename(FullPath);
	}

	bool FProvenance::IsSourceLocationCurrent(const UObject* Asset, const FString& SourceFilePath)
	{
		FProvenanceStamp Stamp;
		if (SourceFilePath.IsEmpty() || !Read(Asset, Stamp))
		{
			return false;
		}
		// Written by an older DreamFX: the stamp names the machine that built it. Not current, so the
		// next build rewrites it, and the absolute path leaves the asset without anyone touching it.
		if (!Stamp.LegacySourceFullPath.IsEmpty())
		{
			return false;
		}
		FProvenanceStamp Current;
		SetSourceLocation(Current, SourceFilePath);
		// Portable identity: the same root and the same path inside it, wherever the checkout is.
		// Outside the project that is the file name alone, which is also all a rebuild would record.
		return Stamp.SourceRoot.Equals(Current.SourceRoot, ESearchCase::IgnoreCase)
			&& !Stamp.SourceRelativePath.IsEmpty()
			&& FPaths::IsSamePath(Stamp.SourceRelativePath, Current.SourceRelativePath);
	}

	bool FProvenance::ResolveSourceFile(const FProvenanceStamp& Stamp, FString& OutFile)
	{
		if (!Stamp.SourceRoot.IsEmpty() && !Stamp.SourceRelativePath.IsEmpty())
		{
			TArray<FString> Directories;
			if (Stamp.SourceRoot.Equals(ProjectRootName, ESearchCase::IgnoreCase))
			{
				Directories.Add(ProjectDirectory());
			}
			else
			{
				for (const FSourceRoot& Root : FDreamFXPaths::GetSourceRoots())
				{
					if (RootName(Root).Equals(Stamp.SourceRoot, ESearchCase::IgnoreCase))
					{
						Directories.Add(Root.Directory);
					}
				}
			}
			for (const FString& Directory : Directories)
			{
				const FString Candidate = NormalizeFullPath(Directory / Stamp.SourceRelativePath);
				if (FPaths::FileExists(Candidate))
				{
					OutFile = Candidate;
					return true;
				}
			}
		}

		// An older stamp's absolute path, second: on a machine with two checkouts of one tree it names
		// whichever one built the asset, and the root-relative path names the one in use.
		if (!Stamp.LegacySourceFullPath.IsEmpty() && FPaths::FileExists(Stamp.LegacySourceFullPath))
		{
			OutFile = NormalizeFullPath(Stamp.LegacySourceFullPath);
			return true;
		}
		return false;
	}

	FString FProvenance::DescribeSourceLocation(const FProvenanceStamp& Stamp)
	{
		if (!Stamp.SourceRoot.IsEmpty() && !Stamp.SourceRelativePath.IsEmpty())
		{
			return Stamp.SourceRoot + TEXT(":") + Stamp.SourceRelativePath;
		}
		if (!Stamp.LegacySourceFullPath.IsEmpty())
		{
			return Stamp.LegacySourceFullPath;
		}
		return Stamp.SourceRelativePath;
	}
}
