#include "Schema/DreamFXSettings.h"
#include "Schema/DreamFXSettingsRecords.h"

#include "Dom/JsonObject.h"
#include "Misc/EngineVersion.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSystem.h"
#include "UObject/EnumProperty.h"
#include "UObject/UnrealType.h"

namespace UE::DreamFX::Editor
{
	namespace SettingsSchema
	{
		const UStruct* OwnerType(ESettingOwner Owner)
		{
			switch (Owner)
			{
			case ESettingOwner::System: return UNiagaraSystem::StaticClass();
			case ESettingOwner::Handle: return FNiagaraEmitterHandle::StaticStruct();
			default: return FVersionedNiagaraEmitterData::StaticStruct();
			}
		}

		const TCHAR* KindName(ESettingKind Kind)
		{
			switch (Kind)
			{
			case ESettingKind::Bool: return TEXT("bool");
			case ESettingKind::SystemOverrides: return TEXT("systemOverride[]");
			case ESettingKind::EmitterOverrides: return TEXT("emitterOverride[]");
			case ESettingKind::PlatformSet: return TEXT("platform");
			case ESettingKind::Mask:
			case ESettingKind::Integer: return TEXT("int32");
			case ESettingKind::Float: return TEXT("float");
			case ESettingKind::Enum: return TEXT("enum");
			case ESettingKind::Box: return TEXT("box");
			case ESettingKind::EffectType: return TEXT("effectType");
			default: return TEXT("unknown");
			}
		}

		const UEnum* EnumType(const FProperty* Property)
		{
			if (const auto* Enum = CastField<FEnumProperty>(Property)) { return Enum->GetEnum(); }
			if (const auto* Byte = CastField<FByteProperty>(Property)) { return Byte->GetIntPropertyEnum(); }
			return nullptr;
		}

		bool MatchesKind(const FProperty* Property, ESettingKind Kind)
		{
			switch (Kind)
			{
			case ESettingKind::Bool: return Property->IsA<FBoolProperty>();
			case ESettingKind::SystemOverrides:
			case ESettingKind::EmitterOverrides:
			case ESettingKind::PlatformSet: return SettingsRecords::Matches(Property, Kind);
			case ESettingKind::Mask:
			case ESettingKind::Integer: return Property->IsA<FIntProperty>();
			case ESettingKind::Float: return Property->IsA<FFloatProperty>();
			case ESettingKind::Enum: return EnumType(Property) != nullptr;
			case ESettingKind::Box:
			{
				const auto* Box = CastField<FStructProperty>(Property);
				return Box && Box->Struct && Box->Struct->GetPathName() == TEXT("/Script/CoreUObject.Box");
			}
			case ESettingKind::EffectType:
			{
				const auto* Ref = CastField<FObjectProperty>(Property);
				return Ref && Ref->PropertyClass && Ref->PropertyClass->GetPathName() == TEXT("/Script/Niagara.NiagaraEffectType");
			}
			default: return false;
			}
		}

		const TCHAR* Exclusion(const FProperty* Property, bool bEnabledHandle)
		{
			if (Property->ArrayDim != 1) { return TEXT("fixed array"); }
			if (Property->HasAnyPropertyFlags(CPF_Deprecated)) { return TEXT("deprecated"); }
			if (Property->HasAnyPropertyFlags(CPF_Transient | CPF_DuplicateTransient | CPF_SkipSerialization))
			{
				return TEXT("transient or non-serialized");
			}
			if (Property->HasAnyPropertyFlags(CPF_EditorOnly)) { return TEXT("editor state"); }
			if (Property->HasAnyPropertyFlags(CPF_InstancedReference | CPF_ContainsInstancedReference))
			{
				return TEXT("instanced object lifetime");
			}
			if (Property->HasAnyPropertyFlags(CPF_EditConst)) { return TEXT("read-only property"); }
			// The Niagara edit API explicitly provides bIsEnabled via the handle, outside CPF_Edit.
			if (!bEnabledHandle && !Property->HasAnyPropertyFlags(CPF_Edit)) { return TEXT("not editable"); }
			return nullptr;
		}

		void AddNativeMetadata(const TSharedRef<FJsonObject>& Row, const FProperty* Property)
		{
			Row->SetStringField(TEXT("nativeType"), Property->GetCPPType());
			for (const TCHAR* Key : { TEXT("EditCondition"), TEXT("ClampMin"), TEXT("ClampMax"), TEXT("ForceUnits") })
			{
				if (Property->HasMetaData(Key)) { Row->SetStringField(Key, Property->GetMetaData(Key)); }
			}
			if (const UEnum* Enum = EnumType(Property))
			{
				TArray<TSharedPtr<FJsonValue>> Tokens;
				for (int32 Index = 0; Index < Enum->NumEnums(); ++Index)
				{
					const FString Name = Enum->GetNameStringByIndex(Index);
					if (!Enum->HasMetaData(TEXT("Hidden"), Index) && !Name.EndsWith(TEXT("_MAX")))
					{
						Tokens.Add(MakeShared<FJsonValueString>(Name));
					}
				}
				Row->SetArrayField(TEXT("nativeTokens"), Tokens);
			}
		}

		struct FInventory
		{
			TArray<TSharedPtr<FJsonValue>> Rows;
			TMap<FString, int32> Counts;
			int32 Incompatible = 0;

			void Add(ESettingOwner Owner, const FString& Path, const FProperty* Property,
				const FSettingMapping* Field, const FString& Reason, const FString& Status)
			{
				const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
				const bool bSystem = Owner == ESettingOwner::System;
				Row->SetStringField(TEXT("scope"), bSystem ? TEXT("system") : TEXT("emitter"));
				Row->SetStringField(TEXT("owner"), OwnerType(Owner)->GetPathName());
				Row->SetStringField(TEXT("path"), Path);
				Row->SetStringField(TEXT("status"), Status);
				Row->SetBoolField(TEXT("canExport"), Field && Property && Field->CanExport());
				Row->SetBoolField(TEXT("canGenerate"), Field && Property && Field->CanGenerate());
				if (!Reason.IsEmpty()) { Row->SetStringField(TEXT("reason"), Reason); }
				if (Property) { AddNativeMetadata(Row, Property); }
				if (Field)
				{
					SettingsRecords::Describe(*Field, Row);
					Row->SetStringField(TEXT("name"), Field->SourceName);
					Row->SetStringField(TEXT("kind"), KindName(Field->Kind));
					Row->SetStringField(TEXT("defaultPolicy"), bSystem ? TEXT("classDefault") : TEXT("freshEmitterOrNativeParent"));
					Row->SetBoolField(TEXT("reviewImplicitReset"), Field->CanGenerate() && Field->bReviewImplicitReset);
					if (Field->CompanionBool) { Row->SetStringField(TEXT("impliesTrueUnlessDeclared"), Field->CompanionBool); }
					if (Field->ValueAliases)
					{
						const TSharedRef<FJsonObject> Aliases = MakeShared<FJsonObject>();
						for (int32 Index = 0; Field->ValueAliases[Index]; Index += 2)
						{
							Aliases->SetStringField(Field->ValueAliases[Index], Field->ValueAliases[Index + 1]);
						}
						Row->SetObjectField(TEXT("aliases"), Aliases);
					}
				}
				++Counts.FindOrAdd(Status);
				Rows.Add(MakeShared<FJsonValueObject>(Row));
			}

			void AddScope(bool bSystem)
			{
				for (const FSettingMapping& Field : GetSettingMappings(bSystem))
				{
					FString Reason;
					const FProperty* Property = Field.ResolveProperty(Reason);
					if (!Property) { ++Incompatible; }
					else if (!Field.CanGenerate()) { Reason = TEXT("writing this setting is not verified for this engine version"); }
					const TCHAR* Status = !Property ? TEXT("excluded") : !Field.CanGenerate() ? TEXT("readOnly")
						: !Field.CanExport() ? TEXT("generateOnly") : TEXT("roundTrip");
					Add(Field.Owner, Field.PropertyName, Property, &Field, Reason, Status);
				}
				if (bSystem) { Discover(ESettingOwner::System, UNiagaraSystem::StaticClass(), FString()); }
				else
				{
					Discover(ESettingOwner::Emitter, FVersionedNiagaraEmitterData::StaticStruct(), FString());
					Discover(ESettingOwner::Handle, FNiagaraEmitterHandle::StaticStruct(), FString());
				}
			}

			void Discover(ESettingOwner Owner, const UStruct* Type, const FString& Prefix)
			{
				const auto Mappings = GetSettingMappings(Owner == ESettingOwner::System);
				for (TFieldIterator<FProperty> It(Type); It; ++It)
				{
					const FProperty* Property = *It;
					const FString Path = Prefix + Property->GetName();
					if (Mappings.ContainsByPredicate([&](const FSettingMapping& Field)
						{ return Field.Owner == Owner && Path.Equals(Field.PropertyName, ESearchCase::IgnoreCase); })) { continue; }

					// Expand only registered structural paths, never recurse into arbitrary object graphs.
					if (const auto* Struct = CastField<FStructProperty>(Property))
					{
						if (Mappings.ContainsByPredicate([&](const FSettingMapping& Field)
							{ return Field.Owner == Owner && FString(Field.PropertyName).StartsWith(Path + TEXT(".")); }))
						{
							Discover(Owner, Struct->Struct, Path + TEXT("."));
							continue;
						}
					}
					const TCHAR* Reason = Exclusion(Property, false);
					if (!Reason && Owner == ESettingOwner::Handle) { Reason = TEXT("handle identity or structure"); }
					if (!Reason && Path == TEXT("WarmupTickCount")) { Reason = TEXT("coupled to WarmupTime"); }
					if (!Reason && (Property->IsA<FArrayProperty>() || Property->IsA<FMapProperty>()
						|| Property->IsA<FSetProperty>() || Property->IsA<FStructProperty>() || Property->IsA<FObjectPropertyBase>()))
					{
						Reason = TEXT("requires a dedicated structure or reference mapping");
					}
					Add(Owner, Path, Property, nullptr, Reason ? Reason : TEXT("no registered Settings spelling"),
						Reason ? TEXT("excluded") : TEXT("unclassified"));
				}
			}
		};
	}

	const FProperty* FSettingMapping::ResolveProperty(FString& Why) const
	{
		Why.Reset();
		const UStruct* Type = SettingsSchema::OwnerType(Owner);
		TArray<FString> Path;
		FString(PropertyName).ParseIntoArray(Path, TEXT("."));
		for (int32 Index = 0; Index < Path.Num(); ++Index)
		{
			const FProperty* Property = Type->FindPropertyByName(*Path[Index]);
			if (!Property) { Why = TEXT("property unavailable in this engine"); return nullptr; }
			const bool bEnabled = Owner == ESettingOwner::Handle && Path[Index] == TEXT("bIsEnabled");
			if (const TCHAR* Reason = SettingsSchema::Exclusion(Property, bEnabled))
			{
				Why = Reason;
				return nullptr;
			}
			if (Index + 1 == Path.Num())
			{
				if (!SettingsSchema::MatchesKind(Property, Kind)) { Why = TEXT("native type changed"); return nullptr; }
				for (int32 Pair = 0; ValueAliases && ValueAliases[Pair]; Pair += 2)
				{
					const UEnum* Enum = SettingsSchema::EnumType(Property);
					if (!Enum || Enum->GetIndexByNameString(ValueAliases[Pair + 1]) == INDEX_NONE)
					{
						Why = TEXT("native enum token unavailable");
						return nullptr;
					}
				}
				return Property;
			}
			const FStructProperty* Struct = CastField<FStructProperty>(Property);
			if (!Struct || !Struct->Struct) { Why = TEXT("expected a nested structure"); return nullptr; }
			Type = Struct->Struct;
		}
		Why = TEXT("empty field path");
		return nullptr;
	}

	bool FSettingMapping::CheckExtensionValue(const TSharedPtr<FJsonValue>& Value, FString& Why) const
	{
		if (Kind == ESettingKind::Mask)
		{
			if (Value && Value->Type == EJson::Number && Value->AsNumber() >= MIN_int32 && Value->AsNumber() <= MAX_int32
				&& Value->AsNumber() == FMath::RoundToDouble(Value->AsNumber())) { return true; }
			Why = TEXT("expected a signed 32-bit quality mask");
			return false;
		}
		if (IsRecord())
		{
			FString Text;
			return SettingsRecords::Render(*this, Value, Text, Why);
		}
		// The asset path and class have their own checks in ResolveEffectType. The CDO
		// can expose a null object (or a wrapper) as the default for the same field.
		if (Kind == ESettingKind::EffectType || !bReviewImplicitReset) { return true; }
		const FProperty* Property = ResolveProperty(Why);
		if (!Property) { return false; }
		if (Kind == ESettingKind::Bool && Value && Value->Type == EJson::Boolean) { return true; }
		if (Kind == ESettingKind::Enum && Value && Value->Type == EJson::String)
		{
			const UEnum* Enum = SettingsSchema::EnumType(Property);
			const FString Token = Value->AsString();
			const int32 Index = Enum->GetIndexByNameString(Token);
			if (Index != INDEX_NONE && Enum->GetNameStringByIndex(Index).Equals(Token, ESearchCase::IgnoreCase)
				&& !Token.EndsWith(TEXT("_MAX")) && !Enum->HasMetaData(TEXT("Hidden"), Index))
			{
				return true;
			}
		}
		Why = FString::Printf(TEXT("expected a %s literal supported by %s"), SettingsSchema::KindName(Kind), *Property->GetCPPType());
		return false;
	}

	bool RunSettingsAction(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		Error.Reset();
		FString Action, Scope = TEXT("all");
		if (!Request->TryGetStringField(TEXT("action"), Action) || Action != TEXT("settingsSchema"))
		{
			Error = TEXT("Expected action settingsSchema.");
			return false;
		}
		if (Request->HasField(TEXT("scope")) && (!Request->TryGetStringField(TEXT("scope"), Scope)
			|| (Scope != TEXT("system") && Scope != TEXT("emitter") && Scope != TEXT("all"))))
		{
			Error = TEXT("settingsSchema scope must be system, emitter or all.");
			return false;
		}
		SettingsSchema::FInventory Inventory;
		if (Scope != TEXT("emitter")) { Inventory.AddScope(true); }
		if (Scope != TEXT("system")) { Inventory.AddScope(false); }
		const TSharedRef<FJsonObject> Counts = MakeShared<FJsonObject>();
		for (const TCHAR* Status : { TEXT("roundTrip"), TEXT("readOnly"), TEXT("generateOnly"), TEXT("excluded"), TEXT("unclassified") })
		{
			Counts->SetNumberField(Status, Inventory.Counts.FindRef(Status));
		}
		Result->SetStringField(TEXT("engine"), FEngineVersion::Current().ToString());
		Result->SetStringField(TEXT("scope"), Scope);
		Result->SetNumberField(TEXT("incompatibleMappings"), Inventory.Incompatible);
		Result->SetObjectField(TEXT("counts"), Counts);
		Result->SetArrayField(TEXT("fields"), Inventory.Rows);
		return true;
	}
}
