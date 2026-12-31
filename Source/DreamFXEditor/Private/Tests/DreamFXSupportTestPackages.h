#pragma once

#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/SecureHash.h"
#include "PackageTools.h"
#include "UObject/Linker.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::SupportTests
{
	/** Owns only successful fixture saves under this test's GUID. Never scans a directory. */
	struct FCreatedPackages
	{
		FAutomationTestBase& Test;
		const FString Root;
		TMap<FString, FMD5Hash> Saved;
		TSet<FString> Unloaded;

		FCreatedPackages(FAutomationTestBase& InTest, const FString& InRoot) : Test(InTest), Root(InRoot) {}

		static FString FileFor(const FString& Path)
		{
			return FPackageName::LongPackageNameToFilename(Path, FPackageName::GetAssetPackageExtension());
		}

		bool Record(const FString& Path, bool bResave = false)
		{
			if (!Test.TestTrue(TEXT("Only record a direct fixture child: ") + Path,
				Root.StartsWith(TEXT("/Game/DreamFXAutomation/")) &&
				Path.Equals(Root + FPackageName::GetLongPackageAssetName(Path), ESearchCase::CaseSensitive) &&
				Saved.Contains(Path) == bResave)) { return false; }
			const FString File = FileFor(Path);
			const auto Hash = FMD5Hash::HashFile(*File);
			if (!Test.TestTrue(TEXT("Saved nonempty fixture: ") + Path, Hash.IsValid() && IFileManager::Get().FileSize(*File) > 0)) { return false; }
			Saved.Add(Path, Hash);
			return true;
		}

		bool Unchanged(const FString& Path) const
		{
			const auto* Expected = Saved.Find(Path);
			const auto* Package = FindPackage(nullptr, *Path);
			return Test.TestTrue(TEXT("Fixture is clean and matches the saved bytes: ") + Path,
				Expected && (!Package || (!Package->IsDirty() && Package->GetName().Equals(Path, ESearchCase::CaseSensitive))) &&
				*Expected == FMD5Hash::HashFile(*FileFor(Path)));
		}

		bool Unload(std::initializer_list<FString> Assets)
		{
			TArray<UPackage*> Packages;
			for (const FString& Path : Assets)
			{
				UPackage* Package = FindPackage(nullptr, *Path);
				if (!Test.TestNotNull(TEXT("Loaded package"), Package) || !Unchanged(Path)) { return false; }
				Packages.Add(Package);
			}
			UPackageTools::FUnloadPackageParams Params(Packages);
			Params.bResetTransBuffer = false;
			UPackageTools::UnloadPackages(Params);
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			for (const FString& Path : Assets)
			{
				const FString Object = Path + TEXT(".") + FPackageName::GetLongPackageAssetName(Path);
				if (!Test.TestNull(TEXT("Unloaded fixture before reload: ") + Path + TEXT(" ") + Params.OutErrorMessage.ToString(),
					FindObject<UObject>(nullptr, *Object))) { return false; }
				Unloaded.Add(Path);
			}
			return true;
		}

		~FCreatedPackages()
		{
			// Retain the complete dependency set if an unexpected edit needs inspection.
			for (const auto& Pair : Saved) { if (!Unchanged(Pair.Key)) { return; } }
			for (const auto& Pair : Saved)
			{
				const FString& Path = Pair.Key;
				// Only a previously unloaded and subsequently reloaded fixture can have
				// a reader holding its .uasset open. Do not reset other package loaders.
				if (UPackage* Package = FindPackage(nullptr, *Path); Package && Unloaded.Contains(Path) && Package->GetLinker())
				{
					ResetLoaders(Package);
				}
			}
			for (const auto& Pair : Saved)
			{
				const FString& Path = Pair.Key;
				if (!Unchanged(Path)) { continue; }
				const FString File = FileFor(Path);
				Test.TestTrue(TEXT("Removed isolated fixture asset: ") + Path,
					IFileManager::Get().Delete(*File, true, false, false) && !IFileManager::Get().FileExists(*File));
			}
		}
	};
}
