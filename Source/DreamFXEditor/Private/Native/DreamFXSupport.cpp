#include "Native/DreamFXSupport.h"
#include "Native/DreamFXSupportInternal.h"

#if !UE_VERSION_OLDER_THAN(5, 8, 0)
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "NiagaraEffectType.h"
#include "Native/DreamFXSupportCollection.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "Workspace/DreamFXPullOnSave.h"

namespace UE::DreamFX::Editor::Support
{
	static FString FileFor(const FString& Path)
	{
		return FPackageName::LongPackageNameToFilename(Path, FPackageName::GetAssetPackageExtension());
	}

	bool ValidPath(const FString& Path, bool bCreate)
	{
		if (Path.Len() >= NAME_SIZE || !FPackageName::IsValidLongPackageName(Path, true)) { return false; }
		const FString Leaf = FPackageName::GetLongPackageAssetName(Path);
		if (Leaf.IsEmpty() || Leaf.Equals(TEXT("None"), ESearchCase::IgnoreCase) ||
			!FPackageName::IsValidObjectPath(Path + TEXT(".") + Leaf)) { return false; }
		if (!bCreate) { return true; }
		if (!Path.StartsWith(TEXT("/Game/"), ESearchCase::CaseSensitive) ||
			!FPackageName::IsValidLongPackageName(Path, false)) { return false; }
		const FString File = FPaths::ConvertRelativePathToFull(FileFor(Path));
		return FPaths::ValidatePath(File) && FPaths::IsUnderDirectory(File, FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir()));
	}

	UObject* LoadExact(const FString& Path, FString& Error)
	{
		if (!ValidPath(Path, false))
		{
			Error = TEXT("Expected a mounted long package name: ") + Path;
			return nullptr;
		}
		const FString ObjectPath = Path + TEXT(".") + FPackageName::GetLongPackageAssetName(Path);
		UObject* Asset = FindObject<UObject>(nullptr, *ObjectPath);
		if (!Asset && FPackageName::DoesPackageExist(Path))
		{
			Asset = LoadObject<UObject>(nullptr, *ObjectPath, nullptr, LOAD_NoWarn | LOAD_NoRedirects);
		}
		if (!IsValid(Asset) || !Asset->IsAsset() || Asset->GetPathName() != ObjectPath)
		{
			Error = TEXT("Missing, redirected or non-canonical asset: ") + ObjectPath;
			return nullptr;
		}
		return Asset;
	}

	static bool Inspect(UObject* Asset, const FObject& Snapshot, FString& Error)
	{
		if (Asset->GetClass() == UNiagaraEffectType::StaticClass()) { return InspectEffect(Asset, Snapshot, Error); }
		if (Asset->GetClass() == UNiagaraParameterCollection::StaticClass())
		{
			return Collection::InspectCollection(CastChecked<UNiagaraParameterCollection>(Asset), Snapshot, Error);
		}
		if (Asset->GetClass() == UNiagaraParameterCollectionInstance::StaticClass())
		{
			return Collection::InspectInstance(CastChecked<UNiagaraParameterCollectionInstance>(Asset), Snapshot, Error);
		}
		return Fail(Error, TEXT("Unsupported asset class: ") + Asset->GetClass()->GetName());
	}

	static bool Occupied(const FString& Path)
	{
		if (FindPackage(nullptr, *Path) || FPackageName::DoesPackageExist(Path) ||
			IFileManager::Get().FileExists(*FileFor(Path))) { return true; }
		TArray<FAssetData> Assets;
		FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get().GetAssetsByPackageName(FName(*Path), Assets);
		return !Assets.IsEmpty();
	}

	static FString ReviewId(const FString& Path, const FPlan& Plan)
	{
		// The offline preview and create commands can run in different editor processes.
		const FString Text = TEXT("support-v1\n") + FPaths::ConvertRelativePathToFull(FPaths::ProjectDir()) +
			TEXT("\n") + Path + TEXT("\n") + Canonical(Plan.Snapshot);
		const FTCHARToUTF8 Bytes(*Text);
		return FMD5::HashBytes(reinterpret_cast<const uint8*>(Bytes.Get()), Bytes.Length());
	}

	static bool SaveNew(const FString& Path, const FPlan& Plan, const FObject& Result, FString& Error)
	{
		const FString File = FileFor(Path);
		const FName Name(*FPackageName::GetLongPackageAssetName(Path));
		if (Occupied(Path)) { return Fail(Error, TEXT("Target is now occupied: ") + Path); }
		UPackage* Package = CreatePackage(*Path);
		if (!Package || Package->GetName() != Path || Package->IsDirty())
		{
			return Fail(Error, TEXT("Could not acquire a new package at ") + Path);
		}

		// Failures after allocation retain the new object for inspection. Never roll another
		// editor's changes back or silently replace an earlier package in a retry.
		Result->SetBoolField(TEXT("allocated"), true);
		UObject* Asset = Plan.Instantiate(Package, Name, Error);
		if (!Asset) { return false; }
		const auto Actual = MakeShared<FJsonObject>();
		if (!Inspect(Asset, Actual, Error)) { return false; }
		if (Canonical(Actual) != Canonical(Plan.Snapshot))
		{
			return Fail(Error, TEXT("Constructed asset differs from preview. Nothing saved: ") + Path);
		}
		if (FPackageName::DoesPackageExist(Path) || IFileManager::Get().FileExists(*File))
		{
			return Fail(Error, TEXT("Target appeared before save: ") + Path);
		}
		FAssetRegistryModule::AssetCreated(Asset);
		Package->MarkPackageDirty();
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		Args.Error = GWarn;
		const FPullOnSave::FSelfSaveScope SelfSave;
		if (!UPackage::SavePackage(Package, Asset, *File, Args) || IFileManager::Get().FileSize(*File) <= 0)
		{
			return Fail(Error, TEXT("Save failed. Inspect the newly allocated package before retrying: ") + Path);
		}
		Result->SetBoolField(TEXT("saved"), true);
		return true;
	}
}
#endif

namespace UE::DreamFX::Editor
{
	bool RunSupportAction(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		Error.Reset();
#if UE_VERSION_OLDER_THAN(5, 8, 0)
		Error = TEXT("Native support assets require Niagara 5.8 or later.");
		return false;
#else
		using namespace Support;
		if (!IsInGameThread()) { return Fail(Error, TEXT("Support actions require the editor game thread.")); }
		FString Action, Path;
		if (!String(Request, TEXT("action"), Action) || !String(Request, TEXT("asset"), Path) || !ValidPath(Path, false))
		{
			return Fail(Error, TEXT("Expected action and mounted asset long package name."));
		}
		Result->SetStringField(TEXT("asset"), Path);
		Result->SetBoolField(TEXT("saved"), false);
		Result->SetBoolField(TEXT("allocated"), false);
		if (Action == TEXT("readSupport"))
		{
			UObject* Asset = LoadExact(Path, Error);
			if (!Asset) { return false; }
			Result->SetBoolField(TEXT("dirty"), Asset->GetOutermost()->IsDirty());
			return Inspect(Asset, Result, Error);
		}
		const bool bCreate = Action == TEXT("createSupport");
		if (!bCreate && Action != TEXT("previewSupport")) { return Fail(Error, TEXT("Unknown support action.")); }
		if (!ValidPath(Path, true)) { return Fail(Error, TEXT("Expected an explicit /Game/ creation target.")); }
		const TSharedPtr<FJsonObject>* Json = nullptr;
		if (!Request->TryGetObjectField(TEXT("declaration"), Json)) { return Fail(Error, TEXT("Missing support declaration.")); }
		const auto Declaration = Json->ToSharedRef();
		FString Kind;
		if (!String(Declaration, TEXT("kind"), Kind)) { return Fail(Error, TEXT("Expected declaration.kind.")); }
		FPlan Plan;
		if (Kind == TEXT("effectType"))
		{
			if (!PlanEffect(Declaration, Plan, Error)) { return false; }
		}
		else if (Kind == TEXT("collection"))
		{
			if (!Collection::PlanCollection(Path, Declaration, Plan, Error)) { return false; }
		}
		else if (Kind == TEXT("instance"))
		{
			if (!Collection::PlanInstance(Path, Declaration, Plan, Error)) { return false; }
		}
		else { return Fail(Error, TEXT("Unknown support declaration kind: ") + Kind); }

		Result->SetObjectField(TEXT("after"), Plan.Snapshot);
		if (Occupied(Path))
		{
			Result->SetBoolField(TEXT("canCreate"), false);
			if (bCreate) { return Fail(Error, TEXT("Refusing to overwrite occupied target: ") + Path); }
			UObject* Existing = LoadExact(Path, Error);
			const auto Before = MakeShared<FJsonObject>();
			if (!Existing || !Inspect(Existing, Before, Error)) { return false; }
			Result->SetObjectField(TEXT("before"), Before);
			Result->SetBoolField(TEXT("dirty"), Existing->GetOutermost()->IsDirty());
			Result->SetBoolField(TEXT("changed"), Canonical(Before) != Canonical(Plan.Snapshot));
			return true;
		}
		Result->SetField(TEXT("before"), MakeShared<FJsonValueNull>());
		Result->SetBoolField(TEXT("changed"), true);
		Result->SetBoolField(TEXT("canCreate"), true);
		const FString Id = ReviewId(Path, Plan);
		if (!bCreate)
		{
			Result->SetStringField(TEXT("reviewId"), Id);
			return true;
		}
		FString Reviewed;
		if (!String(Request, TEXT("reviewId"), Reviewed) || Reviewed != Id)
		{
			return Fail(Error, TEXT("Missing or stale reviewId. Preview the target and its dependencies again."));
		}
		return SaveNew(Path, Plan, Result, Error);
#endif
	}
}
