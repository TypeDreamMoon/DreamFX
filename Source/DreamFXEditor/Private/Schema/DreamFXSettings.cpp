#include "Schema/DreamFXSettings.h"
#include "Schema/DreamFXSettingsRecords.h"

#include "Dom/JsonObject.h"
#include "Misc/PackageName.h"
#include "Misc/EngineVersionComparison.h"
#include "Adapter/DreamFXNiagaraAdapter.h"

namespace UE::DreamFX::Editor
{
	namespace
	{
		const TCHAR* const SimTargetAliases[] = { TEXT("CPU"), TEXT("CPUSim"), TEXT("GPU"), TEXT("GPUComputeSim"), nullptr };
		const TCHAR* const AllocationAliases[] = { TEXT("Fixed"), TEXT("FixedCount"), TEXT("Automatic"), TEXT("AutomaticEstimate"), TEXT("Manual"), TEXT("ManualEstimate"), nullptr };

#if !UE_VERSION_OLDER_THAN(5, 8, 0)
		// The newer API checks EditCondition against the pre-edit object. Avoid emitting
		// a declaration it cannot reliably rebuild while the override is off.
		constexpr ESettingAccess ConditionalAccess = UE_VERSION_OLDER_THAN(5, 9, 0)
			? ESettingAccess::RoundTrip : ESettingAccess::ReadOnly;
#endif

		// Keep the historical export order. Source, asset and editor queries share these rows.
		const FSettingMapping SystemSettings[] =
		{
			{ TEXT("EffectType"), TEXT("EffectType"), ESettingOwner::System, ESettingKind::EffectType, nullptr, nullptr, ESettingAccess::RoundTrip, true },
			{ TEXT("WarmupTime"), TEXT("WarmupTime"), ESettingOwner::System, ESettingKind::Float },
			{ TEXT("FixedTickDelta"), TEXT("bFixedTickDelta"), ESettingOwner::System, ESettingKind::Bool },
			{ TEXT("FixedTickDeltaTime"), TEXT("FixedTickDeltaTime"), ESettingOwner::System, ESettingKind::Float },
			{ TEXT("Determinism"), TEXT("bDeterminism"), ESettingOwner::System, ESettingKind::Bool },
			{ TEXT("RandomSeed"), TEXT("RandomSeed"), ESettingOwner::System, ESettingKind::Integer },
			{ TEXT("InitialOwnerVelocityFromActor"), TEXT("bInitialOwnerVelocityFromActor"), ESettingOwner::System, ESettingKind::Bool },
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
			{ TEXT("SupportLargeWorldCoordinates"), TEXT("bSupportLargeWorldCoordinates"), ESettingOwner::System, ESettingKind::Bool, nullptr, nullptr, ESettingAccess::RoundTrip, true },
			{ TEXT("QualityLevelMask"), TEXT("Platforms.QualityLevelMask"), ESettingOwner::System, ESettingKind::Mask, nullptr, nullptr, ConditionalAccess, true },
			{ TEXT("PlatformSet"), TEXT("Platforms"), ESettingOwner::System, ESettingKind::PlatformSet, nullptr, nullptr, ConditionalAccess, true },
			{ TEXT("OverrideScalabilitySettings"), TEXT("bOverrideScalabilitySettings"), ESettingOwner::System, ESettingKind::Bool, nullptr, nullptr, ConditionalAccess, true },
			{ TEXT("OverrideAllowCullingForLocalPlayers"), TEXT("bOverrideAllowCullingForLocalPlayers"), ESettingOwner::System, ESettingKind::Bool, nullptr, nullptr, ConditionalAccess, true },
			{ TEXT("AllowCullingForLocalPlayersOverride"), TEXT("bAllowCullingForLocalPlayersOverride"), ESettingOwner::System, ESettingKind::Bool, nullptr, nullptr, ConditionalAccess, true },
			{ TEXT("ScalabilityOverrides"), TEXT("SystemScalabilityOverrides"), ESettingOwner::System, ESettingKind::SystemOverrides, nullptr, nullptr, ConditionalAccess, true },
			{ TEXT("OverrideCastShadow"), TEXT("bOverrideCastShadow"), ESettingOwner::System, ESettingKind::Bool, nullptr, nullptr, ConditionalAccess, true },
			{ TEXT("CastShadow"), TEXT("bCastShadow"), ESettingOwner::System, ESettingKind::Bool, nullptr, nullptr, ConditionalAccess, true },
#endif
			{ TEXT("UseFixedBounds"), TEXT("bFixedBounds"), ESettingOwner::System, ESettingKind::Bool },
			{ TEXT("FixedBounds"), TEXT("FixedBounds"), ESettingOwner::System, ESettingKind::Box, nullptr, TEXT("bFixedBounds") },
		};

		const FSettingMapping EmitterSettings[] =
		{
			{ TEXT("SimTarget"), TEXT("SimTarget"), ESettingOwner::Emitter, ESettingKind::Enum, SimTargetAliases },
			{ TEXT("LocalSpace"), TEXT("bLocalSpace"), ESettingOwner::Emitter, ESettingKind::Bool },
			{ TEXT("Determinism"), TEXT("bDeterminism"), ESettingOwner::Emitter, ESettingKind::Bool },
			{ TEXT("RandomSeed"), TEXT("RandomSeed"), ESettingOwner::Emitter, ESettingKind::Integer },
			{ TEXT("AllocationMode"), TEXT("AllocationMode"), ESettingOwner::Emitter, ESettingKind::Enum, AllocationAliases },
			{ TEXT("PreAllocationCount"), TEXT("PreAllocationCount"), ESettingOwner::Emitter, ESettingKind::Integer },
			{ TEXT("InterpolatedSpawning"), TEXT("InterpolatedSpawnMode"), ESettingOwner::Emitter, ESettingKind::Enum },
			{ TEXT("CalculateBoundsMode"), TEXT("CalculateBoundsMode"), ESettingOwner::Emitter, ESettingKind::Enum },
			{ TEXT("FixedBounds"), TEXT("FixedBounds"), ESettingOwner::Emitter, ESettingKind::Box },
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
			{ TEXT("Importance"), TEXT("Importance"), ESettingOwner::Emitter, ESettingKind::Enum, nullptr, nullptr, ESettingAccess::RoundTrip, true },
#endif
			{ TEXT("RequiresPersistentIDs"), TEXT("bRequiresPersistentIDs"), ESettingOwner::Emitter, ESettingKind::Bool },
			{ TEXT("Enabled"), TEXT("bIsEnabled"), ESettingOwner::Handle, ESettingKind::Bool },
			{ TEXT("QualityLevelMask"), TEXT("Platforms.QualityLevelMask"), ESettingOwner::Emitter, ESettingKind::Mask },
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
			{ TEXT("ScalabilityOverrides"), TEXT("ScalabilityOverrides"), ESettingOwner::Emitter, ESettingKind::EmitterOverrides, nullptr, nullptr, ConditionalAccess, true },
			{ TEXT("PlatformSet"), TEXT("Platforms"), ESettingOwner::Emitter, ESettingKind::PlatformSet, nullptr, nullptr, ConditionalAccess, true },
#endif
		};

		FString TranslateToken(const TCHAR* const* Aliases, const FString& Token, bool bToNative)
		{
			for (int32 Index = 0; Aliases && Aliases[Index]; Index += 2)
			{
				if (Token.Equals(Aliases[Index + (bToNative ? 0 : 1)], ESearchCase::IgnoreCase))
				{
					return Aliases[Index + (bToNative ? 1 : 0)];
				}
			}
			return Token;
		}
	}

	TArrayView<const FSettingMapping> GetSettingMappings(bool bSystemScope)
	{
		return bSystemScope ? TArrayView<const FSettingMapping>(SystemSettings)
			: TArrayView<const FSettingMapping>(EmitterSettings);
	}

	const FSettingMapping* FindSettingMapping(const FString& SettingName, bool bSystemScope)
	{
		return GetSettingMappings(bSystemScope).FindByPredicate([&SettingName](const FSettingMapping& Field)
		{
			return SettingName.Equals(Field.SourceName, ESearchCase::IgnoreCase);
		});
	}

	// Some providers normalize nested names to lower camel case. Require a single match at
	// each level and reject a truncated path, including a scalar in place of a struct.
	TSharedPtr<FJsonValue> FSettingMapping::Read(const TSharedPtr<FJsonObject>& Properties) const
	{
		TArray<FString> Path;
		FString(PropertyName).ParseIntoArray(Path, TEXT("."));
		TSharedPtr<FJsonObject> Object = Properties;
		for (int32 Index = 0; Object && Index < Path.Num(); ++Index)
		{
			TSharedPtr<FJsonValue> Value;
			for (const auto& Field : Object->Values)
			{
				if (FString(Field.Key).Equals(Path[Index], ESearchCase::IgnoreCase))
				{
					if (Value) { return nullptr; }
					Value = Field.Value;
				}
			}
			if (Index + 1 == Path.Num()) { return Value; }
			if (!Value || Value->Type != EJson::Object) { return nullptr; }
			Object = Value->AsObject();
		}
		return nullptr;
	}

	FString FSettingMapping::ToNativeToken(const FString& Token) const
	{
		return TranslateToken(ValueAliases, Token, /*bToNative=*/true);
	}

	bool FSettingMapping::RenderValue(const TSharedPtr<FJsonValue>& Value,
		FString& OutSource, FString& OutWhy) const
	{
		// UE can expose a plain object path, an ExportText class reference or a refPath wrapper.
		// An absent property is different from a reference explicitly cleared to None.
		if (Kind == ESettingKind::EffectType && Value)
		{
			FString Raw;
			if (Value->IsNull() || (Value->Type == EJson::String && Value->AsString() == TEXT("None")))
			{
				OutSource = TEXT("None");
				return true;
			}
			if (Value->Type == EJson::Object && Value->AsObject()->Values.Num() == 1)
			{
				Value->AsObject()->TryGetStringField(TEXT("refPath"), Raw);
			}
			else if (Value->Type == EJson::String) { Raw = Value->AsString(); }
			const FString Path = FPackageName::ExportTextPathToObjectPath(Raw);
			if (Path == TEXT("None"))
			{
				OutSource = TEXT("None");
				return true;
			}
			if (!FPackageName::IsValidObjectPath(Path) || Path.Contains(TEXT(":")) || !Path.Contains(TEXT(".")))
			{
				OutWhy = TEXT("EffectType is not a top-level object path");
				return false;
			}
			OutSource = FString::Printf(TEXT("\"%s\""), *Path);
			return true;
		}
		if (!Value.IsValid() || Value->IsNull())
		{
			OutWhy = TEXT("the asset holds nothing there");
			return false;
		}

		if (IsRecord()) { return SettingsRecords::Render(*this, Value, OutSource, OutWhy); }
		if (!CheckExtensionValue(Value, OutWhy)) { return false; }

		switch (Value->Type)
		{
		case EJson::Boolean:
			OutSource = Value->AsBool() ? TEXT("true") : TEXT("false");
			return true;

		case EJson::Number:
		{
			const double Number = Value->AsNumber();
			OutSource = (Number >= MIN_int32 && Number <= MAX_int32 && Number == FMath::RoundToDouble(Number))
				? FString::Printf(TEXT("%lld"), static_cast<int64>(FMath::RoundToDouble(Number)))
				: FormatFloatLossless(static_cast<float>(Number));
			return true;
		}

		case EJson::String:
		{
			const FString Spelled = TranslateToken(ValueAliases, Value->AsString(), /*bToNative=*/false);
			OutSource = Spelled.StartsWith(TEXT("/"))
				? FString::Printf(TEXT("\"%s\""), *Spelled)
				: Spelled;
			return true;
		}

		case EJson::Object:
		{
			const TSharedPtr<FJsonObject>* Box = nullptr;
			const TSharedPtr<FJsonObject>* Min = nullptr;
			const TSharedPtr<FJsonObject>* Max = nullptr;
			if (!Value->TryGetObject(Box)
				|| !(*Box)->TryGetObjectField(TEXT("Min"), Min)
				|| !(*Box)->TryGetObjectField(TEXT("Max"), Max))
			{
				OutWhy = TEXT("it is a structured value with no settled spelling of its own");
				return false;
			}

			auto Axis = [](const TSharedPtr<FJsonObject>& Corner, const TCHAR* Name)
			{
				return FormatFloatLossless(static_cast<float>(Corner->GetNumberField(Name)));
			};

			OutSource = FString::Printf(TEXT("box(%s, %s, %s, %s, %s, %s)"),
				*Axis(*Min, TEXT("X")), *Axis(*Min, TEXT("Y")), *Axis(*Min, TEXT("Z")),
				*Axis(*Max, TEXT("X")), *Axis(*Max, TEXT("Y")), *Axis(*Max, TEXT("Z")));
			return true;
		}

		default:
			OutWhy = TEXT("it is a value type this language does not spell as a setting");
			return false;
		}
	}
}
