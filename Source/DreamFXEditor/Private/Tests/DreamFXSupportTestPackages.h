#pragma once

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/SecureHash.h"
#include "NiagaraParameterCollection.h"
#include "PackageTools.h"
#include "UObject/Linker.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace UE::DreamFX::Editor::SupportTests
{
	/** Owns only successful fixture saves under this test's GUID. Never scans a directory. */
	struct FCreatedPackages
	{
		FAutomationTestBase& Test;
		const FString Root;
		TMap<FString, FMD5Hash> Saved;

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
			}
			return true;
		}

		/** Simulate editing just the namespace in an isolated collection, then discard and read disk afresh. */
		bool CheckPendingRename(const FString& Path, FName NewName, TFunctionRef<void()> Check)
		{
			if (!Unchanged(Path)) { return false; }
			const FString Object = Path + TEXT(".") + FPackageName::GetLongPackageAssetName(Path);
			auto* Collection = FindObject<UNiagaraParameterCollection>(nullptr, *Object);
			auto* Field = FindFProperty<FNameProperty>(UNiagaraParameterCollection::StaticClass(), TEXT("Namespace"));
			if (!Test.TestNotNull(TEXT("Collection fixture"), Collection) || !Test.TestNotNull(TEXT("Namespace field"), Field)) { return false; }
			auto& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
			Registry.ScanFilesSynchronous({FileFor(Path)}, /*bForceRescan=*/true);
			const FName Original = Collection->GetNamespace();
			Field->SetPropertyValue_InContainer(Collection, NewName);
			Collection->GetOutermost()->SetDirtyFlag(true);
			Check();
			if (!Test.TestTrue(TEXT("Preflight preserved the pending rename"),
				Collection->GetNamespace() == NewName && Collection->GetOutermost()->IsDirty())) { return false; }
			// Revert only the field we touched. No saves or dirty-package unloading.
			Field->SetPropertyValue_InContainer(Collection, Original);
			Collection->GetOutermost()->SetDirtyFlag(false);
			if (!Unload({Path})) { return false; }
			auto* Reloaded = LoadObject<UNiagaraParameterCollection>(nullptr, *Object);
			return Test.TestNotNull(TEXT("Discarded rename reloads"), Reloaded) &&
				Test.TestTrue(TEXT("Original namespace persisted"), Reloaded->GetNamespace() == Original) && Unchanged(Path);
		}

		~FCreatedPackages()
		{
			// Retain the complete dependency set if an unexpected edit needs inspection.
			for (const auto& Pair : Saved) { if (!Unchanged(Pair.Key)) { return; } }
			for (const auto& Pair : Saved)
			{
				const FString& Path = Pair.Key;
				// A saved asset may be resolved again by a dependent build without
				// an explicit unload. Only release this test's unchanged, clean fixtures.
				if (UPackage* Package = FindPackage(nullptr, *Path))
				{
					ResetLoaders(Package);
				}
			}
			for (const auto& Pair : Saved)
			{
				const FString& Path = Pair.Key;
				if (!Unchanged(Path)) { continue; }
				const FString File = FileFor(Path);
				IPlatformFile& Platform = FPlatformFileManager::Get().GetPlatformFile();
				uint32 LastError = 0;
				bool bDeleted = false;
				// Discovery can have the newly saved file open briefly. A bounded retry
				// must not widen the set of owned paths or delete a third-party edit.
				for (int32 Attempt = 0; Attempt < 12; ++Attempt)
				{
					if (Attempt && !Unchanged(Path)) { return; }
					if (Platform.DeleteFile(*File)) { bDeleted = true; break; }
					LastError = FPlatformMisc::GetLastError();
					if (LastError != 32 || !Platform.FileExists(*File)) { break; }
					FPlatformProcess::SleepNoStats(0.025f);
				}
				Test.TestTrue(FString::Printf(TEXT("Removed isolated fixture %s (platform error %u)"), *Path, LastError),
					bDeleted && !Platform.FileExists(*File));
			}
		}
	};
}
