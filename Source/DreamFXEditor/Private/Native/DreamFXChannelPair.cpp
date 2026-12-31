#include "Native/DreamFXChannelPair.h"

#if DREAMFX_CHANNEL_API_AVAILABLE
#include "AssetRegistry/AssetRegistryModule.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/PackagePath.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Misc/ScopeExit.h"
#include "Native/DreamFXPackageRevision.h"
#include "NiagaraModule.h"
#include "NiagaraScript.h"
#include "Schema/DreamFXModuleLibraryCache.h"
#include "UObject/Linker.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "Workspace/DreamFXPullOnSave.h"

namespace UE::DreamFX::Editor::Channel
{
	static FString ConsumerRevision(const FPair& Pair)
	{
		const auto* Asset = Pair.Channel;
		if (!IsValid(Asset) || !Asset->Get() || Asset->GetOutermost()->IsDirty()
			|| !Asset->Get()->GetVersion().IsValid()) { return {}; }
		const FMD5Hash File = FMD5Hash::HashFile(*Pair.ChannelFile);
		if (!File.IsValid()) { return {}; }
		FString Text = TEXT("DreamFX.Channel.Pair.v1\n") + Pair.Decl.Fingerprint() + TEXT("\n") + LexToString(File)
			+ TEXT("\n") + Asset->Get()->GetVersion().ToString() + TEXT("\n") + Pair.WriterTarget + TEXT("\n") + Pair.ReaderTarget;
		for (const FNiagaraVariable& Value : Pair.Values)
		{
			Text += TEXT("\n") + BytesToHex(Value.GetData(), Value.GetAllocatedSizeInBytes());
		}
		const FTCHARToUTF8 Utf8(*Text);
		return FSHA1::HashBuffer(Utf8.Get(), Utf8.Length()).ToString();
	}

	static bool SourceUnchanged(const FPair& Pair, FString& Error)
	{
		if (!Pair.Decl.Matches(Pair.Channel, Error)
			|| !HasCurrentSavedPackage(Pair.Channel->GetOutermost(), Error)) { return false; }
		if (Pair.Digest.IsEmpty() || ConsumerRevision(Pair) != Pair.Digest)
		{
			Error = TEXT("Channel dependency changed. Re-read and review the pair again.");
			return false;
		}
		return true;
	}

	struct FConsumer
	{
		const FString Target;
		const bool bWriter;
		const TSharedRef<FJsonObject> Record = MakeShared<FJsonObject>();
		FString Filename;
		TStrongObjectPtr<UNiagaraScript> Module;
		TStrongObjectPtr<UNiagaraScript> Reloaded;
		bool bPublished = false;
		bool bDraft = false;

		FConsumer(const FString& InTarget, bool bInWriter)
			: Target(InTarget), bWriter(bInWriter)
		{
			Record->SetStringField(TEXT("role"), bWriter ? TEXT("writer") : TEXT("reader"));
			Record->SetStringField(TEXT("target"), Target);
			Record->SetBoolField(TEXT("saved"), false);
			Record->SetBoolField(TEXT("reloaded"), false);
			Record->SetStringField(TEXT("stage"), TEXT("pending"));
		}

		~FConsumer()
		{
			// Only release drafts created by this request. Retain every published package.
			if (bDraft && Module.IsValid() && !bPublished)
			{
				Module->ClearFlags(RF_Public | RF_Standalone);
				Module->SetFlags(RF_Transient);
				Module->GetOutermost()->SetDirtyFlag(false);
				Module->GetOutermost()->SetFlags(RF_Transient);
			}
		}

		bool Preflight(bool bVerify, FString& Error)
		{
			Record->SetStringField(TEXT("stage"), TEXT("preflight"));
			if (!bVerify) { return TargetAvailable(Target, Filename, Error); }
			if (!TargetName(Target, Filename, Error)) { return false; }
			const auto* Loaded = FindPackage(nullptr, *Target);
			if (Loaded && !HasCurrentSavedPackage(Loaded, Error)) { return false; }
			if ((Loaded && Loaded->IsDirty()) || !IFileManager::Get().FileExists(*Filename))
			{
				Error = TEXT("Expected a saved, clean consumer at ") + Target;
				return false;
			}
			return true;
		}

		bool Build(const FPair& Pair, bool bCreate, FString& Error)
		{
			Record->SetStringField(TEXT("stage"), TEXT("building"));
			UPackage* Outer = GetTransientPackage();
			FName Name = NAME_None;
			EObjectFlags Flags = RF_Transient;
			if (bCreate)
			{
				if (!TargetAvailable(Target, Filename, Error)) { return false; }
				Outer = CreatePackage(*Target);
				if (!Outer) { Error = TEXT("Could not allocate ") + Target; return false; }
				Name = FName(*FPackageName::GetShortName(Target));
				Flags = RF_Public | RF_Standalone | RF_Transactional;
				bDraft = true;
			}
			Module.Reset(NewObject<UNiagaraScript>(Outer, Name, Flags));
			if (!Pair.BuildModule(*Module.Get(), bWriter, Error)) { return false; }
			Record->SetStringField(TEXT("stage"), TEXT("compiled"));
			return true;
		}

		bool Reload(const FPair& Pair, FString& Error)
		{
			Record->SetStringField(TEXT("stage"), TEXT("reloading"));
			const FString CopyName = TEXT("/Temp/DreamFXPair_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
			UPackage* Copy = CreatePackage(*CopyName);
			Copy->SetPackageFlags(PKG_ForDiffing);
			FLinkerInstancingContext Context;
			Context.AddPackageMapping(FName(*Target), Copy->GetFName());
			auto* Loaded = LoadPackage(Copy, *Target, LOAD_None, nullptr, &Context);
			ON_SCOPE_EXIT { ResetLoaders(Copy); };
			Copy->SetFlags(RF_Transient);
			auto* Script = FindObject<UNiagaraScript>(Copy, *FPackageName::GetShortName(Target));
			if (Loaded != Copy || !Script || Script == Module.Get() || Script->GetOuter() != Copy)
			{
				Error = TEXT("Could not independently load a Niagara script from ") + Target;
				return false;
			}
			Reloaded.Reset(Script);
			Script->ClearFlags(RF_Standalone);
			Script->SetFlags(RF_Transient);
			if (!Pair.CheckModule(*Script, bWriter, Error)) { return false; }
			Record->SetBoolField(TEXT("reloaded"), true);
			Record->SetStringField(TEXT("stage"), TEXT("verified"));
			return true;
		}

		bool Publish(const FPair& Pair, FString& Error)
		{
			Record->SetStringField(TEXT("stage"), TEXT("saving"));
			if (!SourceUnchanged(Pair, Error)) { return false; }
			UPackage* Package = Module->GetOutermost();
			const FString Staged = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("DreamFX/Channels"),
				FGuid::NewGuid().ToString(EGuidFormats::Digits) + FPackageName::GetAssetPackageExtension());
			FSavePackageArgs Args;
			Args.TopLevelFlags = RF_Public | RF_Standalone;
			Args.bSlowTask = false;
			Args.Error = GWarn;
			{
				const FPullOnSave::FSelfSaveScope SelfSave;
				if (!UPackage::SavePackage(Package, Module.Get(), *Staged, Args))
				{
					Error = TEXT("Could not stage consumer ") + Target;
					return false;
				}
			}
			Record->SetStringField(TEXT("stagedFile"), Staged);
			FIoHash StagedHash;
			if (!ReadStagedPackageHash(Staged, Target, StagedHash, Error)) { return false; }
			if (!SourceUnchanged(Pair, Error)) { return false; }
			if (FPackageName::DoesPackageExist(Target) || !IFileManager::Get().Move(*Filename, *Staged, false, false, false, true))
			{
				Error = TEXT("Could not publish without replacing a file. Inspect staged consumer for ") + Target;
				return false;
			}
			bPublished = true;
			Record->RemoveField(TEXT("stagedFile"));
			Record->SetBoolField(TEXT("saved"), true);
			Package->SetLoadedPath(FPackagePath::FromLocalPath(Filename));
			Package->SetSavedHash(StagedHash);
			FAssetRegistryModule::AssetCreated(Module.Get());
			FModuleLibraryCache::Invalidate(TEXT("a channel consumer was generated"));
			return HasCurrentSavedPackage(Package, Error) && Reload(Pair, Error);
		}
	};

	bool RunPair(FPair& Pair, const FJsonObject& Request, FJsonObject& Result, FString& Error)
	{
		const FString Action = Request.GetStringField(TEXT("action"));
		const bool bVerify = Action == TEXT("channelPairVerify");
		const bool bCreate = Action == TEXT("channelPairCreate");
		bool bExecute = bVerify;
		if (Request.HasField(TEXT("execute")) && (!bVerify || !Request.HasTypedField<EJson::Boolean>(TEXT("execute"))
			|| !Request.TryGetBoolField(TEXT("execute"), bExecute)))
		{
			Error = TEXT("Only channelPairVerify accepts the optional boolean 'execute'.");
			return false;
		}
		Result.SetBoolField(TEXT("executed"), false);
		const TSharedPtr<FJsonObject>* Payload;
		for (const auto& Entry : Request.Values)
		{
			const FString Key(Entry.Key);
			if (Key != TEXT("action") && Key != TEXT("protocol") && Key != TEXT("requestId") && Key != TEXT("asset")
				&& Key != TEXT("channelType") && Key != TEXT("fields") && Key != TEXT("payload") && Key != TEXT("previewId")
				&& Key != TEXT("writerTarget") && Key != TEXT("readerTarget") && Key != TEXT("expectedVersion") && Key != TEXT("execute"))
			{
				Error = TEXT("Unknown pair option: ") + Key;
				return false;
			}
		}
		if (!INiagaraModule::DataChannelsEnabled() || !Request.TryGetStringField(TEXT("writerTarget"), Pair.WriterTarget)
			|| !Request.TryGetStringField(TEXT("readerTarget"), Pair.ReaderTarget)
			|| Pair.WriterTarget.Equals(Pair.ReaderTarget, ESearchCase::IgnoreCase)
			|| Pair.WriterTarget.Equals(Pair.Decl.Package, ESearchCase::IgnoreCase)
			|| Pair.ReaderTarget.Equals(Pair.Decl.Package, ESearchCase::IgnoreCase)
			|| !Request.TryGetObjectField(TEXT("payload"), Payload) || !Payload->IsValid())
		{
			Error = TEXT("Enable Data Channels and provide a payload and two distinct consumer targets separate from the channel.");
			return false;
		}
		TStrongObjectPtr<UNiagaraDataChannelAsset> Hold(Pair.Channel);
		FConsumer Writer(Pair.WriterTarget, true), Reader(Pair.ReaderTarget, false);
		TArray<TSharedPtr<FJsonValue>> Records;
		Records.Add(MakeShared<FJsonValueObject>(Writer.Record));
		Records.Add(MakeShared<FJsonValueObject>(Reader.Record));
		Result.SetArrayField(TEXT("packages"), MoveTemp(Records));
		Result.SetStringField(TEXT("asset"), Pair.Decl.Package);
		if (!Writer.Preflight(bVerify, Error) || !Reader.Preflight(bVerify, Error) || !Pair.SetPayload(**Payload, Error)) { return false; }
		if (!HasCurrentSavedPackage(Pair.Channel->GetOutermost(), Error)) { return false; }
		if (!FPackageName::DoesPackageExist(Pair.Decl.Package, &Pair.ChannelFile) || (Pair.Digest = ConsumerRevision(Pair)).IsEmpty())
		{
			Error = TEXT("A consumer pair requires an existing, clean, versioned channel on disk.");
			return false;
		}
		const FString Version = Pair.Channel->Get()->GetVersion().ToString();
		FString Expected;
		if (Request.HasField(TEXT("expectedVersion"))
			&& (!Request.TryGetStringField(TEXT("expectedVersion"), Expected) || Expected != Version))
		{
			Error = TEXT("Expected channel version differs from the loaded channel.");
			return false;
		}
		if (bCreate && (!Request.TryGetStringField(TEXT("previewId"), Expected) || Expected != Pair.Digest))
		{
			Error = TEXT("Consumer preview is missing or stale. Review both channel targets and payload again.");
			return false;
		}
		Result.SetStringField(TEXT("channelVersion"), Version);
		if (!bVerify)
		{
			// Compile both graphs before publishing either one. A preview only uses transient scripts.
			if (!Writer.Build(Pair, bCreate, Error) || !Reader.Build(Pair, bCreate, Error)) { return false; }
			if (bCreate && (!Writer.Publish(Pair, Error) || !Reader.Publish(Pair, Error))) { return false; }
		}
		else
		{
			if (!Writer.Reload(Pair, Error) || !Reader.Reload(Pair, Error)) { return false; }
			Result.SetBoolField(TEXT("graphsVerified"), true);
			if (bExecute && !Pair.Execute(*Writer.Reloaded.Get(), *Reader.Reloaded.Get(), Result, Error)) { return false; }
		}
		if (!SourceUnchanged(Pair, Error)) { return false; }
		Result.SetStringField(TEXT("previewId"), Pair.Digest);
		return true;
	}
}
#endif
