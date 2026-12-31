#include "Native/DreamFXChannel.h"
#include "Native/DreamFXChannelInternal.h"
#include "Native/DreamFXChannelPair.h"

#if DREAMFX_CHANNEL_API_AVAILABLE

#include "AssetRegistry/AssetRegistryModule.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "NiagaraModule.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace UE::DreamFX::Editor::Channel
{
	constexpr int32 MaxFields = 64;

	// Game buffers use Niagara's large-world types. An NDC float, for example, is
	// stored as a double on the game side, even though simulation uses a float.
	static TArray<FFieldSpec> Types()
	{
		using T = FNiagaraTypeDefinition;
		using V = FNiagaraDataChannelVariable;
		return {
			{ {}, TEXT("bool"), T::GetBoolDef() },
			{ {}, TEXT("int"), T::GetIntDef() },
			{ {}, TEXT("float"), V::ToDataChannelType(T::GetFloatDef()) },
			{ {}, TEXT("vector"), V::ToDataChannelType(T::GetVec3Def()) },
			{ {}, TEXT("position"), T::GetPositionDef() }
		};
	}

	bool FStorage::Resolve()
	{
		Channel = FindFProperty<FObjectProperty>(UNiagaraDataChannelAsset::StaticClass(), TEXT("DataChannel"));
		Variables = FindFProperty<FArrayProperty>(UNiagaraDataChannel::StaticClass(), TEXT("ChannelVariables"));
		const FStructProperty* Inner = Variables ? CastField<FStructProperty>(Variables->Inner) : nullptr;
		return Channel && Channel->PropertyClass == UNiagaraDataChannel::StaticClass()
			&& Channel->HasAllPropertyFlags(CPF_Edit | CPF_InstancedReference)
			&& Inner && Inner->Struct == FNiagaraDataChannelVariable::StaticStruct()
			&& Variables->HasAllPropertyFlags(CPF_Edit) && !Variables->HasAnyPropertyFlags(CPF_EditConst | CPF_Transient);
	}

	static bool Identifier(const FString& Name)
	{
		if (Name.IsEmpty() || Name.Len() > 128 || Name.Equals(TEXT("None"), ESearchCase::IgnoreCase)
			|| FChar::IsDigit(Name[0]))
		{
			return false;
		}
		for (TCHAR C : Name)
		{
			if (C != TEXT('_') && !(C >= TEXT('a') && C <= TEXT('z')) && !(C >= TEXT('A') && C <= TEXT('Z'))
				&& !(C >= TEXT('0') && C <= TEXT('9')))
			{
				return false;
			}
		}
		return true;
	}

	static bool PackageName(const FString& Path)
	{
		return Path.Len() < NAME_SIZE && FPackageName::IsValidLongPackageName(Path)
			&& !FPackageName::GetShortName(Path).Equals(TEXT("None"), ESearchCase::IgnoreCase);
	}

	bool TargetName(const FString& Package, FString& Filename, FString& Error)
	{
		if (!Package.StartsWith(TEXT("/Game/"), ESearchCase::CaseSensitive) || !PackageName(Package)
			|| !Identifier(FPackageName::GetShortName(Package))
			|| !FPackageName::TryConvertLongPackageNameToFilename(Package, Filename, FPackageName::GetAssetPackageExtension())
			|| !FPaths::IsUnderDirectory(FPaths::ConvertRelativePathToFull(Filename),
				FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir())))
		{
			Error = TEXT("Expected an explicit /Game/.../AssetName package target with an identifier as its leaf.");
			return false;
		}
		return true;
	}

	bool TargetAvailable(const FString& Package, FString& Filename, FString& Error)
	{
		if (!TargetName(Package, Filename, Error)) { return false; }
		TArray<FAssetData> Existing;
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		Registry.GetAssetsByPackageName(FName(*Package), Existing, false, false);
		if (FindPackage(nullptr, *Package) || !Existing.IsEmpty() || FPackageName::DoesPackageExist(Package)
			|| IFileManager::Get().FileExists(*Filename))
		{
			Error = TEXT("Channel target is already loaded, registered or on disk. Choose a new package: ") + Package;
			return false;
		}
		return true;
	}

	static UNiagaraDataChannelAsset* ResolveAsset(const FString& Package, FString& Error)
	{
		if (!PackageName(Package))
		{
			Error = TEXT("Expected an explicit mounted Data Channel package name in 'asset'.");
			return nullptr;
		}
		const FString Path = Package + TEXT(".") + FPackageName::GetShortName(Package);
		auto* Asset = FindObject<UNiagaraDataChannelAsset>(nullptr, *Path);
		if (!Asset && FPackageName::DoesPackageExist(Package))
		{
			Asset = LoadObject<UNiagaraDataChannelAsset>(nullptr, *Path, nullptr, LOAD_NoRedirects | LOAD_NoWarn | LOAD_Quiet);
		}
		if (!IsValid(Asset) || Asset->GetPathName() != Path || !IsValid(Asset->Get()) || Asset->Get()->GetOuter() != Asset)
		{
			Error = TEXT("Missing Data Channel asset, wrong type or invalid owned channel at ") + Path;
			return nullptr;
		}
		return Asset;
	}

	static bool ParseDeclaration(const FJsonObject& Request, FDeclaration& Decl, FString& Error)
	{
		FString Kind;
		const TArray<TSharedPtr<FJsonValue>>* Fields;
		if (!Request.TryGetStringField(TEXT("channelType"), Kind) || Kind != TEXT("Global")
			|| !Request.TryGetArrayField(TEXT("fields"), Fields) || Fields->IsEmpty() || Fields->Num() > MaxFields)
		{
			Error = TEXT("Expected channelType Global and 1 to 64 ordered fields.");
			return false;
		}
		const TArray<FFieldSpec> Supported = Types();
		TSet<FName> Names;
		for (const auto& Value : *Fields)
		{
			const TSharedPtr<FJsonObject>* Item;
			FString Name, Type;
			if (!Value || !Value->TryGetObject(Item) || !Item->IsValid() || (*Item)->Values.Num() != 2
				|| !(*Item)->HasTypedField<EJson::String>(TEXT("name")) || !(*Item)->TryGetStringField(TEXT("name"), Name)
				|| !Identifier(Name) || Names.Contains(FName(*Name)) || !(*Item)->TryGetStringField(TEXT("type"), Type))
			{
				Error = FString::Printf(TEXT("fields[%d] requires exactly a unique identifier 'name' and supported 'type'."), Decl.Fields.Num());
				return false;
			}
			const auto* Spec = Supported.FindByPredicate([&](const FFieldSpec& Entry){ return Entry.Type == Type; });
			if (!Spec || !Spec->Native.IsValid() || !FNiagaraDataChannelVariable::IsAllowedType(Spec->Native))
			{
				Error = FString::Printf(TEXT("Unsupported Data Channel type '%s' for field '%s'."), *Type, *Name);
				return false;
			}
			Names.Add(FName(*Name));
			Decl.Fields.Add({Name, Type, Spec->Native});
		}
		return true;
	}

	FString FDeclaration::Fingerprint() const
	{
		FString Text = TEXT("DreamFX.Channel.Global.v1\n") + FPaths::ConvertRelativePathToFull(FPaths::ProjectDir())
			+ TEXT("\n") + Package;
		for (const FFieldSpec& Field : Fields)
		{
			Text += TEXT("\n") + Field.Name + TEXT(":") + Field.Type + TEXT(":") + GetPathNameSafe(Field.Native.ClassStructOrEnum.Get());
		}
		const FTCHARToUTF8 Utf8(*Text);
		return FSHA1::HashBuffer(Utf8.Get(), Utf8.Length()).ToString();
	}

	bool FDeclaration::Matches(const UNiagaraDataChannelAsset* Asset, FString& Error) const
	{
		const UNiagaraDataChannel* Channel = Asset ? Asset->Get() : nullptr;
		if (!Channel || Channel->GetOuter() != Asset || Channel->GetClass() != UNiagaraDataChannel_Global::StaticClass()
			|| !Channel->IsValid() || Channel->GetVariables().Num() != Fields.Num())
		{
			Error = TEXT("Expected a valid Global channel with the declared field count at ") + Package;
			return false;
		}
		for (int32 Index = 0; Index < Fields.Num(); ++Index)
		{
			const FNiagaraDataChannelVariable& Actual = Channel->GetVariables()[Index];
			const FFieldSpec& Expected = Fields[Index];
			if (Actual.GetName().ToString() != Expected.Name || Actual.GetType() != Expected.Native)
			{
				Error = FString::Printf(TEXT("%s fields[%d] expected %s (%s), found %s (%s). Re-read the channel schema."),
					*Package, Index, *Expected.Name, *Expected.Type, *Actual.GetName().ToString(), *Actual.GetType().GetName());
				return false;
			}
		}
		return true;
	}

	void Describe(const UNiagaraDataChannelAsset& Asset, FJsonObject& Result)
	{
		const UNiagaraDataChannel& Channel = *Asset.Get();
		const bool bGlobal = Channel.GetClass() == UNiagaraDataChannel_Global::StaticClass();
		Result.SetStringField(TEXT("asset"), Asset.GetOutermost()->GetName());
		Result.SetStringField(TEXT("channelType"), bGlobal ? TEXT("Global") : Channel.GetClass()->GetName());
		Result.SetStringField(TEXT("nativeClass"), Channel.GetClass()->GetPathName());
		Result.SetStringField(TEXT("channelVersion"), Channel.GetVersion().ToString());
		Result.SetBoolField(TEXT("dirty"), Asset.GetOutermost()->IsDirty());
		Result.SetBoolField(TEXT("layoutValid"), Channel.IsValid());
		Result.SetBoolField(TEXT("keepPreviousFrameData"), Channel.KeepPreviousFrameData());
		Result.SetBoolField(TEXT("enforceTickOrder"), Channel.ShouldEnforceTickGroupReadWriteOrder());
		Result.SetNumberField(TEXT("finalWriteTickGroup"), static_cast<int32>(Channel.GetFinalWriteTickGroup()));

		const TArray<FFieldSpec> Supported = Types();
		TArray<TSharedPtr<FJsonValue>> Fields, NativeFields, Gaps;
		TSet<FName> Names;
		if (!bGlobal) { Gaps.Add(MakeShared<FJsonValueString>(TEXT("Only Global channels support creation and probing."))); }
		else
		{
			const UNiagaraDataChannel* Defaults = GetDefault<UNiagaraDataChannel_Global>();
			if (Channel.KeepPreviousFrameData() != Defaults->KeepPreviousFrameData()
				|| Channel.ShouldEnforceTickGroupReadWriteOrder() != Defaults->ShouldEnforceTickGroupReadWriteOrder()
				|| Channel.GetFinalWriteTickGroup() != Defaults->GetFinalWriteTickGroup())
			{
				Gaps.Add(MakeShared<FJsonValueString>(TEXT("Non-default transfer settings are read-only.")));
			}
		}
		if (!Channel.IsValid() || Channel.GetVariables().Num() > MaxFields)
		{
			Gaps.Add(MakeShared<FJsonValueString>(TEXT("Invalid layout or unsupported field count.")));
		}
		for (const FNiagaraDataChannelVariable& Var : Channel.GetVariables())
		{
			const auto* Spec = Supported.FindByPredicate([&](const FFieldSpec& Type){ return Type.Native == Var.GetType(); });
			const FString Name = Var.GetName().ToString();
			auto Field = MakeShared<FJsonObject>();
			Field->SetStringField(TEXT("name"), Name);
			Field->SetStringField(TEXT("type"), Spec ? Spec->Type : TEXT("unsupported"));
			Fields.Add(MakeShared<FJsonValueObject>(Field));
			auto Native = MakeShared<FJsonObject>();
			Native->SetStringField(TEXT("name"), Name);
			Native->SetStringField(TEXT("nativeType"), GetPathNameSafe(Var.GetType().ClassStructOrEnum.Get()));
			// The UE 5.8 custom variable serializer writes Name and TypeDefHandle
			// only. This GUID may change after reload and is not a persistent ID.
			Native->SetStringField(TEXT("sessionVersion"), Var.Version.ToString());
			NativeFields.Add(MakeShared<FJsonValueObject>(Native));
			if (!Spec || !Identifier(Name) || Names.Contains(Var.GetName()))
			{
				Gaps.Add(MakeShared<FJsonValueString>(TEXT("Unsupported or ambiguous field: ") + Name));
			}
			Names.Add(Var.GetName());
		}
		Result.SetArrayField(TEXT("fields"), MoveTemp(Fields));
		Result.SetArrayField(TEXT("nativeFields"), MoveTemp(NativeFields));
		Result.SetArrayField(TEXT("gaps"), MoveTemp(Gaps));
	}
}
#endif

namespace UE::DreamFX::Editor
{
	bool RunChannelAction(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		Error.Reset();
		FString Action;
		if (!IsInGameThread() || !Request->TryGetStringField(TEXT("action"), Action))
		{
			Error = TEXT("Channel operations require an action on the game thread.");
			return false;
		}
#if DREAMFX_CHANNEL_API_AVAILABLE
		using namespace Channel;
		FStorage Storage;
		if (Action == TEXT("channelSchema"))
		{
			Result->SetBoolField(TEXT("available"), true);
			Result->SetBoolField(TEXT("enabled"), INiagaraModule::DataChannelsEnabled());
			Result->SetBoolField(TEXT("writableLayout"), Storage.Resolve());
			Result->SetStringField(TEXT("channelType"), TEXT("Global"));
			Result->SetNumberField(TEXT("maxFields"), MaxFields);
			TArray<TSharedPtr<FJsonValue>> Supported;
			for (const FFieldSpec& Spec : Types())
			{
				Supported.Add(MakeShared<FJsonValueString>(Spec.Type));
			}
			Result->SetArrayField(TEXT("types"), MoveTemp(Supported));
			return true;
		}
		if (Action == TEXT("channelRead"))
		{
			FString Package;
			Request->TryGetStringField(TEXT("asset"), Package);
			const auto* Asset = ResolveAsset(Package, Error);
			if (!Asset) { return false; }
			Describe(*Asset, *Result);
			return true;
		}
		if (Action == TEXT("channelPairPreview") || Action == TEXT("channelPairCreate") || Action == TEXT("channelPairVerify"))
		{
			FPair Pair;
			Request->TryGetStringField(TEXT("asset"), Pair.Decl.Package);
			if (!ParseDeclaration(*Request, Pair.Decl, Error)) { return false; }
			Pair.Channel = ResolveAsset(Pair.Decl.Package, Error);
			if (!Pair.Channel || !Pair.Decl.Matches(Pair.Channel, Error)) { return false; }
			return RunPair(Pair, *Request, *Result, Error);
		}
		if (Action == TEXT("channelProbe"))
		{
			FDeclaration Decl;
			Request->TryGetStringField(TEXT("asset"), Decl.Package);
			const TSharedPtr<FJsonObject>* Payload;
			if (Request->HasField(TEXT("target")) || !Request->TryGetObjectField(TEXT("payload"), Payload) || !Payload->IsValid())
			{
				Error = TEXT("channelProbe requires an asset, its expected schema and one payload object.");
				return false;
			}
			if (!ParseDeclaration(*Request, Decl, Error)) { return false; }
			auto* Asset = ResolveAsset(Decl.Package, Error);
			if (!Asset || !Decl.Matches(Asset, Error)) { return false; }
			if (Request->HasField(TEXT("expectedVersion")))
			{
				FString Expected;
				if (!Request->TryGetStringField(TEXT("expectedVersion"), Expected) || Expected != Asset->Get()->GetVersion().ToString())
				{
					Error = TEXT("Channel version changed. Re-read the asset before probing.");
					return false;
				}
			}
			return Channel::Probe(Decl, *Asset, **Payload, *Result, Error);
		}
		if (Action == TEXT("channelPreview") || Action == TEXT("channelCreate"))
		{
			if (!INiagaraModule::DataChannelsEnabled() || !Storage.Resolve())
			{
				Error = TEXT("Niagara Data Channels are disabled or the native storage layout is unsupported.");
				return false;
			}
			FDeclaration Decl;
			FString Filename;
			Request->TryGetStringField(TEXT("target"), Decl.Package);
			if (!ParseDeclaration(*Request, Decl, Error) || !TargetAvailable(Decl.Package, Filename, Error)) { return false; }
			// Do not let a caller believe transfer options or other native properties
			// were applied when creation currently supports default settings only.
			for (const auto& Entry : Request->Values)
			{
				const FString Key(Entry.Key);
				if (Key != TEXT("action") && Key != TEXT("protocol") && Key != TEXT("requestId")
					&& Key != TEXT("target") && Key != TEXT("channelType") && Key != TEXT("fields") && Key != TEXT("previewId"))
				{
					Error = TEXT("Unsupported channel declaration property: ") + Key;
					return false;
				}
			}
			const FString Id = Decl.Fingerprint();
			if (Action == TEXT("channelCreate"))
			{
				FString Reviewed;
				if (!Request->TryGetStringField(TEXT("previewId"), Reviewed) || Reviewed != Id)
				{
					Error = TEXT("Missing or stale previewId. Review channelPreview again.");
					return false;
				}
				return Channel::Create(Decl, Storage, *Result, Error);
			}
			Result->SetStringField(TEXT("previewId"), Id);
			Result->SetStringField(TEXT("target"), Decl.Package);
			Result->SetStringField(TEXT("channelType"), TEXT("Global"));
			TArray<TSharedPtr<FJsonValue>> PreviewFields;
			for (const auto& Field : Request->GetArrayField(TEXT("fields")))
			{
				PreviewFields.Add(FJsonValue::Duplicate(Field));
			}
			Result->SetArrayField(TEXT("fields"), MoveTemp(PreviewFields));
			Result->SetBoolField(TEXT("saved"), false);
			return true;
		}
		Error = TEXT("Unknown Data Channel action: ") + Action;
#else
		Result->SetBoolField(TEXT("available"), false);
		Error = TEXT("Data Channels require UE 5.8 or later with Niagara channel headers.");
		Result->SetStringField(TEXT("reason"), Error);
		if (Action == TEXT("channelSchema")) { Error.Reset(); return true; }
#endif
		return false;
	}
}
