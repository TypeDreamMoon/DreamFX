#pragma once

#include "AssetRegistry/AssetRegistryModule.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "NiagaraSystem.h"
#include "PackageTools.h"
#include "UObject/Linker.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::StatelessTests
{
	struct FSampleFixture
	{
		FAutomationTestBase& Test;
		const FString Name;
		const FString Target;
		const FString Path;
		const FString File;

		explicit FSampleFixture(FAutomationTestBase& InTest, const TCHAR* Prefix = TEXT("NS_CopyTest_"))
			: Test(InTest)
			, Name(FString(Prefix) + FGuid::NewGuid().ToString(EGuidFormats::Digits))
			, Target(TEXT("/Game/DreamFXStateless/") + Name)
			, Path(Target + TEXT(".") + Name)
			, File(FPackageName::LongPackageNameToFilename(Target, FPackageName::GetAssetPackageExtension()))
		{
		}

		// Only called after creation succeeded at our unique, previously absent target.
		bool Record()
		{
			Instance = FindObject<UNiagaraSystem>(nullptr, *Path);
			if (!MatchesInstance() || !FFileHelper::LoadFileToArray(Owned, *File) || Owned.IsEmpty())
			{
				Test.AddError(TEXT("Could not establish ownership of the new fixture: ") + Path);
				return false;
			}
			bRecorded = true;
			return true;
		}

		bool Unload()
		{
			if (!Verify()) { return false; }
			FText Why;
			UPackageTools::UnloadPackages({ Instance->GetOutermost() }, Why);
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			if (FindObject<UNiagaraSystem>(nullptr, *Path) || Instance.IsValid())
			{
				Test.AddError(TEXT("Fixture did not unload: ") + Path + TEXT(" ") + Why.ToString());
				return false;
			}
			return true;
		}

		bool TrackReload(UNiagaraSystem* Loaded)
		{
			Instance = Loaded;
			return Verify();
		}

		UNiagaraSystem* Reload()
		{
			if (!Unload()) { return nullptr; }
			auto* Loaded = LoadObject<UNiagaraSystem>(nullptr, *Path, nullptr, LOAD_NoRedirects);
			return TrackReload(Loaded) ? Loaded : nullptr;
		}

		~FSampleFixture()
		{
			if (!bRecorded || !Verify()) { return; }
			// A cold load can hold the .uasset open on Windows. Never reset another
			// package's loader, even if a new object reuses the test's path.
			ResetLoaders(Instance->GetOutermost());
			if (!Verify()) { return; }
			if (!IFileManager::Get().Delete(*File, /*RequireExists=*/true))
			{
				const uint32 Code = FPlatformMisc::GetLastError();
				Test.AddError(FString::Printf(TEXT("Could not remove verified fixture '%s' after ResetLoaders (platform error %u)."), *File, Code));
				return;
			}
			FAssetRegistryModule::AssetDeleted(Instance.Get());
			Instance->ClearFlags(RF_Public | RF_Standalone);
		}

	private:
		TWeakObjectPtr<UNiagaraSystem> Instance;
		TArray<uint8> Owned;
		bool bRecorded = false;

		bool MatchesInstance() const
		{
			const UNiagaraSystem* Asset = Instance.Get();
			const UPackage* Package = Asset ? Asset->GetOutermost() : nullptr;
			return Asset && Package && Asset == FindObject<UNiagaraSystem>(nullptr, *Path)
				&& Asset->GetPathName().Equals(Path, ESearchCase::CaseSensitive)
				&& Package == FindPackage(nullptr, *Target) && Asset->GetOuter() == Package
				&& !Package->IsDirty();
		}

		bool Verify() const
		{
			TArray<uint8> Current;
			if (bRecorded && MatchesInstance() && FFileHelper::LoadFileToArray(Current, *File) && Current == Owned)
			{
				return true;
			}
			Test.AddError(FString::Printf(TEXT("Preserved fixture '%s': recorded=%d, live=%d, dirty=%d, saved bytes=%d, verified bytes=%d."),
				*Path, bRecorded, Instance.IsValid(), Instance.IsValid() && Instance->GetOutermost()->IsDirty(), Owned.Num(), Current.Num()));
			return false;
		}
	};
}
