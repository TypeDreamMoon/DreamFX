#include "Schema/DreamFXSettingsRecords.h"

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Dom/JsonObject.h"
#include "JsonObjectConverter.h"
#include "Misc/EngineVersionComparison.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/UnrealType.h"

namespace UE::DreamFX::Editor::SettingsRecords
{
#if !UE_VERSION_OLDER_THAN(5, 8, 0) && UE_VERSION_OLDER_THAN(5, 9, 0)
	namespace
	{
		struct FRecordWrite
		{
			const FSettingMapping* Mapping;
			TSharedPtr<FJsonValue> Before;
			TSharedPtr<FJsonValue> Expected;
			bool bMaskOnly = false;
		};

		// Read the backing field itself. The provider accepting JSON is insufficient proof
		// that a nested value survived, particularly under an inactive edit condition.
		TSharedPtr<FJsonValue> ReadNative(const FStackAddress& Address, const FSettingMapping& Field)
		{
			if (Address.EmitterName.IsNone())
			{
				FProperty* P = Address.System->GetClass()->FindPropertyByName(Field.PropertyName);
				return P ? FJsonObjectConverter::UPropertyToJsonValue(P, P->ContainerPtrToValuePtr<void>(Address.System)) : nullptr;
			}
			const FVersionedNiagaraEmitterData* Data = nullptr;
			for (const FNiagaraEmitterHandle& Handle : Address.System->GetEmitterHandles())
			{
				if (Handle.GetName() == Address.EmitterName)
				{
					if (Data) { return nullptr; }
					Data = Handle.GetEmitterData();
					if (!Data) { return nullptr; }
				}
			}
			FProperty* P = FVersionedNiagaraEmitterData::StaticStruct()->FindPropertyByName(Field.PropertyName);
			return Data && P ? FJsonObjectConverter::UPropertyToJsonValue(P, P->ContainerPtrToValuePtr<void>(Data)) : nullptr;
		}

		bool PrepareWrites(const FStackAddress& Address, const FString& Json, TArray<FRecordWrite>& Writes, TArray<FString>& Errors)
		{
			TSharedPtr<FJsonObject> Planned;
			if (!Address.System || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Planned) || !Planned)
			{
				Errors.Add(TEXT("Cannot read the planned settings."));
				return false;
			}
			for (const FSettingMapping& Field : GetSettingMappings(Address.EmitterName.IsNone()))
			{
				if (!Field.IsRecord() || !Field.CanGenerate()) { continue; }
				const auto Expected = Field.Read(Planned);
				if (!Expected) { continue; }
				const auto Before = ReadNative(Address, Field);
				if (!Before || Before->Type != EJson::Object || Expected->Type != EJson::Object)
				{
					Errors.Add(FString::Printf(TEXT("Cannot verify %s before the write."), Field.SourceName));
					return false;
				}
				FRecordWrite& Write = Writes.Add_GetRef(FRecordWrite{ &Field, Before, Expected });
				if (Field.Kind == ESettingKind::PlatformSet && Expected->AsObject()->Values.Num() == 1)
				{
					const auto Mask = Expected->AsObject()->TryGetField(TEXT("QualityLevelMask"));
					if (!Mask || Mask->Type != EJson::Number)
					{
						Errors.Add(TEXT("Invalid mask-only platform write."));
						return false;
					}
					// Verify the whole old set with only its mask replaced, including arrays that
					// the source never declared. A provider resetting a sibling must fail this build.
					const auto Patched = MakeShared<FJsonObject>(*Before->AsObject());
					Patched->SetField(TEXT("qualityLevelMask"), Mask);
					Write.Expected = MakeShared<FJsonValueObject>(Patched);
					Write.bMaskOnly = true;
				}
			}
			return true;
		}

		bool VerifyWrites(const FStackAddress& Address, const TArray<FRecordWrite>& Writes, TArray<FString>& Errors)
		{
			bool bChanged = false;
			bool bOk = true;
			for (const auto& Write : Writes)
			{
				const auto Actual = ReadNative(Address, *Write.Mapping);
				bChanged |= !Actual || !FJsonValue::CompareEqual(*Write.Before, *Actual);
				if (Actual && FJsonValue::CompareEqual(*Write.Expected, *Actual)) { continue; }

				// Numbers in source are doubles, while thresholds are native floats. Compare
				// canonical float spellings after type and complete record validation.
				FString PlannedText, ActualText, Reason;
				if (!Write.bMaskOnly && Render(*Write.Mapping, Write.Expected, PlannedText, Reason)
					&& Render(*Write.Mapping, Actual, ActualText, Reason) && PlannedText == ActualText) { continue; }
				Errors.Add(FString::Printf(TEXT("%s did not retain the planned %s. %s"),
					Address.EmitterName.IsNone() ? TEXT("System") : *Address.EmitterName.ToString(),
					Write.Mapping->SourceName, *Reason));
				bOk = false;
			}
			// External JSON import does not issue the platform set's editor change notification.
			// The next native IsActive() must reconsider masks and cached CVar bindings.
			if (bChanged) { FNiagaraPlatformSet::InvalidateCachedData(); }
			return bOk;
		}
	}
#endif

	bool Apply(const FStackAddress& Address, bool bSystemScope, const FString& Json, TArray<FString>& Errors)
	{
		if (!Address.System || Address.EmitterName.IsNone() != bSystemScope)
		{
			Errors.Add(TEXT("The settings address does not match its system or emitter scope."));
			return false;
		}
#if !UE_VERSION_OLDER_THAN(5, 8, 0) && UE_VERSION_OLDER_THAN(5, 9, 0)
		TArray<FRecordWrite> Writes;
		if (!PrepareWrites(Address, Json, Writes, Errors)) { return false; }
#endif
		const bool bApplied = bSystemScope
			? FNiagaraAdapter::SetSystemProperties(Address.System, Json, Errors)
			: FNiagaraAdapter::SetEmitterProperties(Address, Json, Errors);
#if !UE_VERSION_OLDER_THAN(5, 8, 0) && UE_VERSION_OLDER_THAN(5, 9, 0)
		// The provider can fail after applying a subset. A failed write still invalidates
		// stale selections, and a failed verification never overrides the adapter's error.
		return VerifyWrites(Address, Writes, Errors) && bApplied;
#else
		return bApplied;
#endif
	}
}
