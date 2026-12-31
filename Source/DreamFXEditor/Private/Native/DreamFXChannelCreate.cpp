#include "Native/DreamFXChannelInternal.h"

#if DREAMFX_CHANNEL_API_AVAILABLE

#include "AssetRegistry/AssetRegistryModule.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/PackagePath.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Native/DreamFXPackageRevision.h"
#include "UObject/Linker.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UnrealType.h"
#include "Workspace/DreamFXPullOnSave.h"

namespace UE::DreamFX::Editor::Channel
{
	// An independent linker prevents verification from returning our existing object.
	// UPackageTools::UnloadPackages would also clear the editor's selection.
	static bool CheckDisk(const FDeclaration& Decl, const UNiagaraDataChannelAsset& Original, FString& Error)
	{
		const FString CopyName = TEXT("/Temp/DreamFXChannel_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UPackage* Copy = CreatePackage(*CopyName);
		Copy->SetPackageFlags(PKG_ForDiffing);
		FLinkerInstancingContext Context;
		Context.AddPackageMapping(Original.GetOutermost()->GetFName(), Copy->GetFName());
		UPackage* Loaded = LoadPackage(Copy, *Decl.Package, LOAD_None, nullptr, &Context);
		// The instanced package's linker can keep the real .uasset open on
		// Windows until the next GC. Release only our private verification loader.
		ON_SCOPE_EXIT { ResetLoaders(Copy); };
		auto* ReadBack = FindObject<UNiagaraDataChannelAsset>(Copy, *Original.GetName());
		Copy->SetFlags(RF_Transient);
		if (ReadBack && ReadBack->GetOuter() == Copy)
		{
			ReadBack->ClearFlags(RF_Standalone);
			ReadBack->SetFlags(RF_Transient);
			if (ReadBack->Get() && ReadBack->Get()->GetOuter() == ReadBack)
			{
				ReadBack->Get()->SetFlags(RF_Transient);
			}
		}
		if (Loaded != Copy || !ReadBack || ReadBack == &Original || ReadBack->GetOuter() != Copy
			|| !Decl.Matches(ReadBack, Error))
		{
			Error = TEXT("Independent package reload failed. ") + Error;
			return false;
		}
		const UNiagaraDataChannel* Source = Original.Get();
		const UNiagaraDataChannel* Reloaded = ReadBack->Get();
		if (Source == Reloaded || !Reloaded->GetVersion().IsValid() || Source->GetVersion() != Reloaded->GetVersion()
			|| Source->KeepPreviousFrameData() != Reloaded->KeepPreviousFrameData()
			|| Source->ShouldEnforceTickGroupReadWriteOrder() != Reloaded->ShouldEnforceTickGroupReadWriteOrder()
			|| Source->GetFinalWriteTickGroup() != Reloaded->GetFinalWriteTickGroup())
		{
			Error = TEXT("Channel identity or transfer settings changed after reload.");
			return false;
		}
		return true;
	}

	bool Create(const FDeclaration& Decl, const FStorage& Storage, FJsonObject& Result, FString& Error)
	{
		Result.SetStringField(TEXT("target"), Decl.Package);
		Result.SetBoolField(TEXT("saved"), false);
		Result.SetBoolField(TEXT("reloaded"), false);
		FString Filename;
		if (!TargetAvailable(Decl.Package, Filename, Error)) { return false; }

		UPackage* Package = CreatePackage(*Decl.Package);
		if (!Package)
		{
			Error = TEXT("Could not create channel package: ") + Decl.Package;
			return false;
		}
		const FName Name(*FPackageName::GetShortName(Decl.Package));
		auto* Asset = NewObject<UNiagaraDataChannelAsset>(Package, Name, RF_Public | RF_Standalone | RF_Transactional);
		auto* Global = NewObject<UNiagaraDataChannel_Global>(Asset, NAME_None, RF_Transactional);

		bool bPublished = false;
		ON_SCOPE_EXIT
		{
			if (!bPublished)
			{
				// These objects were created solely for this operation. A failed write
				// must not leave a saveable asset shadowing a competing disk package.
				Asset->ClearFlags(RF_Public | RF_Standalone);
				Asset->SetFlags(RF_Transient);
				Global->SetFlags(RF_Transient);
				Package->SetDirtyFlag(false);
				Package->SetFlags(RF_Transient);
			}
		};
		Storage.Channel->SetObjectPropertyValue_InContainer(Asset, Global);
		auto& Variables = *Storage.Variables->ContainerPtrToValuePtr<TArray<FNiagaraDataChannelVariable>>(Global);
		for (const FFieldSpec& Field : Decl.Fields)
		{
			auto& Variable = Variables.AddDefaulted_GetRef();
			Variable.SetName(FName(*Field.Name));
			Variable.SetType(Field.Native);
		}
		// This change notification regenerates the engine version and compiled layouts.
		FPropertyChangedEvent Changed(Storage.Variables, EPropertyChangeType::ValueSet);
		Global->PostEditChangeProperty(Changed);
		if (!Decl.Matches(Asset, Error)) { return false; }

		// A second process may have created the destination during serialization. Save
		// privately, then move with replacement disabled, never save over a target.
		const FString Staged = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("DreamFX/Channels"),
			FGuid::NewGuid().ToString(EGuidFormats::Digits) + FPackageName::GetAssetPackageExtension());
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		Args.Error = GWarn;
		Args.bSlowTask = false;
		{
			const FPullOnSave::FSelfSaveScope SelfSave;
			if (!UPackage::SavePackage(Package, Asset, *Staged, Args))
			{
				Error = TEXT("Could not stage Data Channel package. Check project write access and retry with a fresh target.");
				return false;
			}
		}
		FIoHash StagedHash;
		if (!ReadStagedPackageHash(Staged, Decl.Package, StagedHash, Error))
		{
			Result.SetStringField(TEXT("stagedFile"), Staged);
			return false;
		}
		if (FPackageName::DoesPackageExist(Decl.Package) || !IFileManager::Get().Move(*Filename, *Staged,
			/*Replace=*/false, /*EvenIfReadOnly=*/false, /*Attributes=*/false, /*bDoNotRetryOrError=*/true))
		{
			Result.SetStringField(TEXT("stagedFile"), Staged);
			Error = TEXT("Cannot publish new channel without replacing a file. Staged package retained. Inspect the target before retrying.");
			return false;
		}
		bPublished = true;
		Package->SetLoadedPath(FPackagePath::FromLocalPath(Filename));
		Package->SetSavedHash(StagedHash);
		Result.SetBoolField(TEXT("saved"), true);
		FAssetRegistryModule::AssetCreated(Asset);
		if (!HasCurrentSavedPackage(Package, Error) || !CheckDisk(Decl, *Asset, Error))
		{
			Error += TEXT(" Saved package retained for inspection: ") + Decl.Package;
			return false;
		}
		Describe(*Asset, Result);
		Result.SetBoolField(TEXT("reloaded"), true);
		Result.SetStringField(TEXT("previewId"), Decl.Fingerprint());
		return true;
	}
}

#endif
