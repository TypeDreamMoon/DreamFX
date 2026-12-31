#include "Native/DreamFXStandalone.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "DreamFXTypes.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "Native/DreamFXStandaloneInternal.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"

namespace UE::DreamFX::Editor::Standalone
{
	bool CheckKeys(const FJsonObject& Object, std::initializer_list<const TCHAR*> Keys, FString& Error)
	{
		for (const auto& Pair : Object.Values)
		{
			bool bKnown = false;
			for (const TCHAR* Key : Keys) { bKnown |= Pair.Key == Key; }
			if (!bKnown)
			{
				Error = TEXT("Unsupported standalone declaration field ") + FString(Pair.Key);
				return false;
			}
		}
		return true;
	}

	static bool Describe(UObject* Object, const FString& Kind, const FString& ExpectedPath,
		const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		if (!Object || !Object->IsAsset() || Object->GetPathName() != ExpectedPath)
		{
			Error = TEXT("Expected an exact, top-level asset at ") + ExpectedPath;
			return false;
		}
		Result->SetStringField(TEXT("objectPath"), ExpectedPath);
		Result->SetStringField(TEXT("kind"), Kind);
		Result->SetBoolField(TEXT("dirty"), Object->GetOutermost()->IsDirty());
		// An asset summary is not a lossless source export or a hand-edit baseline.
		Result->SetBoolField(TEXT("canReplace"), false);
		Result->SetBoolField(TEXT("canRebuildFromSummary"), false);
		const bool bRead = Kind == TEXT("Emitter")
			? DescribeEmitter(Object, Result, Error)
			: DescribeFunction(Object, Result, Error);
		if (Result->GetBoolField(TEXT("dirty")) != Object->GetOutermost()->IsDirty())
		{
			Error = TEXT("The package dirty state changed during inspection: ") + ExpectedPath;
			return false;
		}
		return bRead;
	}

	static bool Available(const FString& Package, const FString& File, FString& Error)
	{
		if (FindPackage(nullptr, *Package) || FPackageName::DoesPackageExist(Package)
			|| IFileManager::Get().FileExists(*File))
		{
			Error = TEXT("Standalone creation never replaces an existing package, including unsaved edits. Choose a new path: ") + Package;
			return false;
		}
		return true;
	}

	static bool Publish(const FBuild& Build, const FString& Kind, const FString& File,
		const FString& ObjectPath, const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		// Planning and compilation may pump editor work. Recheck just before claiming the name.
		if (!Available(Build.Package, File, Error)) { return false; }
		UPackage* Package = CreatePackage(*Build.Package);
		if (!Package) { Error = TEXT("Could not create ") + Build.Package; return false; }

		// The only input here is the fresh, compiled candidate built from this request.
		// An existing package, preview system or its private scripts cannot be selected as source.
		const FString Name = FPackageName::GetShortName(Build.Package);
		UObject* Asset = StaticDuplicateObject(Build.Candidate.Get(), Package, FName(*Name), ~RF_Transient);
		bool bSaved = false;
		ON_SCOPE_EXIT
		{
			if (!bSaved)
			{
				if (Asset)
				{
					Asset->ClearFlags(RF_Public | RF_Standalone);
					Asset->SetFlags(RF_Transient);
				}
				Package->SetDirtyFlag(false);
				const FString Discard = TEXT("/Temp/DreamFXDiscard_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
				if (!Package->Rename(*Discard, nullptr, REN_DontCreateRedirectors | REN_NonTransactional))
				{
					Error += TEXT(" The failed candidate still occupies the requested name in memory.");
				}
			}
		};
		if (!Asset) { Error = TEXT("Could not instantiate ") + ObjectPath; return false; }
		Asset->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
		Package->SetAssetAccessSpecifier(EAssetAccessSpecifier::Public);
		if (Kind == TEXT("Emitter") && !PrepareEmitter(Asset, Build, Error)) { return false; }
		if (!Describe(Asset, Kind, ObjectPath, Result, Error)) { return false; }
		if (Result->GetStringField(TEXT("version")) != Build.Version.ToString())
		{
			Error = TEXT("The native asset lost its exposed version.");
			return false;
		}

		TArray<FString> Keys;
		Build.Dependencies.GetKeys(Keys);
		Keys.Sort();
		TSharedRef<FJsonObject> Dependencies = MakeShared<FJsonObject>();
		FString Inputs = Kind + TEXT("|") + Build.Version.ToString() + TEXT("|") + Build.SourceDigest;
		for (const FString& Key : Keys)
		{
			const FString& Value = Build.Dependencies.FindChecked(Key);
			Dependencies->SetStringField(Key, Value);
			Inputs += TEXT("\n") + Key + TEXT("=") + Value;
		}
		const FString Digest = HashSourceText(Inputs);
		Package->GetMetaData().SetValue(Asset, TEXT("DreamFX.Standalone.InputDigest"), *Digest);
		Package->MarkPackageDirty();
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		Args.Error = GWarn;
		if (!RecheckDependencies(Build, Error)) { return false; }
		if (FPackageName::DoesPackageExist(Build.Package) || IFileManager::Get().FileExists(*File)
			|| !UPackage::SavePackage(Package, Asset, *File, Args))
		{
			Error = TEXT("Could not save new standalone package. Inspect the destination before retrying: ") + Build.Package;
			return false;
		}
		bSaved = true;
		FAssetRegistryModule::AssetCreated(Asset);
		Result->SetBoolField(TEXT("saved"), true);
		Result->SetBoolField(TEXT("dirty"), Package->IsDirty());
		Result->SetStringField(TEXT("inputDigest"), Digest);
		Result->SetObjectField(TEXT("dependencies"), Dependencies);
		return true;
	}
}

namespace UE::DreamFX::Editor
{
	bool RunStandaloneAction(const TSharedRef<FJsonObject>& Request,
		const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		using namespace Standalone;
		Error.Reset();
		Result->SetBoolField(TEXT("saved"), false);
		if (!IsInGameThread()) { Error = TEXT("Standalone actions require the game thread."); return false; }

		FString Action, Kind, Package, File;
		Request->TryGetStringField(TEXT("action"), Action);
		Request->TryGetStringField(TEXT("kind"), Kind);
		Request->TryGetStringField(TEXT("asset"), Package);
		if (Kind != TEXT("Function") && Kind != TEXT("Emitter"))
		{
			Error = TEXT("Expected standalone kind Emitter or Function.");
			return false;
		}
		if (!Package.StartsWith(TEXT("/Game/"), ESearchCase::CaseSensitive)
			|| Package.Len() >= NAME_SIZE || !FPackageName::IsValidLongPackageName(Package)
			|| !FPackageName::TryConvertLongPackageNameToFilename(Package, File, FPackageName::GetAssetPackageExtension()))
		{
			Error = TEXT("Expected a project-local /Game/... long package name in asset.");
			return false;
		}
		const FString ObjectPath = Package + TEXT(".") + FPackageName::GetShortName(Package);
		if (!FPackageName::IsValidObjectPath(ObjectPath))
		{
			Error = TEXT("Invalid standalone object path ") + ObjectPath;
			return false;
		}
		if (Action == TEXT("standaloneRead"))
		{
			if (Request->HasField(TEXT("declaration")) || Request->HasField(TEXT("version")))
			{
				Error = TEXT("Read returns the exposed version only. Omit version and declaration.");
				return false;
			}
			UObject* Object = FindObject<UObject>(nullptr, *ObjectPath);
			if (!Object && FPackageName::DoesPackageExist(Package))
			{
				Object = LoadObject<UObject>(nullptr, *ObjectPath, nullptr, LOAD_NoRedirects | LOAD_NoWarn);
			}
			return Describe(Object, Kind, ObjectPath, Result, Error);
		}
		if (Action != TEXT("standaloneCreate"))
		{
			Error = TEXT("Specify standaloneRead or standaloneCreate.");
			return false;
		}

		FBuild Build;
		Build.Package = Package;
		FString Version;
		const TSharedPtr<FJsonObject>* Declaration = nullptr;
		if (!Request->TryGetObjectField(TEXT("declaration"), Declaration) || !Declaration || !Declaration->IsValid()
			|| !Request->TryGetStringField(TEXT("version"), Version) || !FGuid::Parse(Version, Build.Version)
			|| !Build.Version.IsValid())
		{
			Error = TEXT("Creation requires a standalone declaration and a nonzero version GUID.");
			return false;
		}
		if (!Available(Package, File, Error)) { return false; }
		const bool bReady = Kind == TEXT("Emitter")
			? BuildEmitter(**Declaration, Build, Error)
			: BuildFunction(**Declaration, Build, Error);
		if (!bReady) { return false; }
		return Publish(Build, Kind, File, ObjectPath, Result, Error);
	}
}
