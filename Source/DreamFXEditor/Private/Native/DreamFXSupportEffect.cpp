#include "Native/DreamFXSupportInternal.h"

#if !UE_VERSION_OLDER_THAN(5, 8, 0)
#include "DeviceProfiles/DeviceProfileManager.h"
#include "NiagaraEffectType.h"
#include "NiagaraSettings.h"
#include "UObject/UnrealType.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::Support
{
	namespace Effect
	{
		using FSettings = FNiagaraSystemScalabilitySettings;
		const TArray<FString> Frequencies = { TEXT("SpawnOnly"), TEXT("Low"), TEXT("Medium"), TEXT("High"), TEXT("Continuous") };
		const TArray<FString> Reactions = { TEXT("Deactivate"), TEXT("DeactivateImmediate"), TEXT("DeactivateResume"),
			TEXT("DeactivateImmediateResume"), TEXT("PauseResume") };

		bool Number(const FObject& Json, const TCHAR* Key, double& Value)
		{
			return Json->HasTypedField<EJson::Number>(Key) && Json->TryGetNumberField(Key, Value);
		}

		bool ParseRow(const FObject& Row, FSettings& Out, FString& Error)
		{
			if (!Fields(Row, {TEXT("qualityMask"), TEXT("profiles"), TEXT("maxDistance"), TEXT("maxInstances"),
				TEXT("maxSystemInstances"), TEXT("maxGlobalBudgetUsage")}, Error)) { return false; }
			double Value = 0;
			const int32 Levels = GetDefault<UNiagaraSettings>()->QualityLevels.Num();
			if (Levels < 1 || Levels > 31) { return Fail(Error, TEXT("Unsupported Niagara quality level count.")); }
			const int32 FullMask = FNiagaraPlatformSet::GetFullQualityLevelMask(Levels);
			if (!Number(Row, TEXT("qualityMask"), Value) || !InRange(Value, -1, FullMask))
			{
				return Fail(Error, TEXT("qualityMask must be -1 (all) or a project quality bit mask."));
			}
			Out.Platforms.QualityLevelMask = int32(Value);
			if (Row->HasField(TEXT("profiles")))
			{
				const FValues* Profiles = nullptr;
				if (!Row->TryGetArrayField(TEXT("profiles"), Profiles)) { return Fail(Error, TEXT("profiles must be an array.")); }
				TSet<FName> Seen;
				for (const auto& Item : *Profiles)
				{
					const TSharedPtr<FJsonObject>* Profile = nullptr;
					if (!Item || !Item->TryGetObject(Profile)) { return Fail(Error, TEXT("Expected a device profile object.")); }
					const FObject Entry = Profile->ToSharedRef();
					if (!Fields(Entry, {TEXT("name"), TEXT("setMask"), TEXT("enabledMask")}, Error)) { return false; }
					FString Name;
					double Set = 0, Enabled = 0;
					if (!String(Entry, TEXT("name"), Name) || Name.IsEmpty() || Name.Len() >= NAME_SIZE ||
						!UDeviceProfileManager::Get().FindProfile(Name, false) || Seen.Contains(FName(*Name)) ||
						!Number(Entry, TEXT("setMask"), Set) || !InRange(Set, 1, FullMask) ||
						!Number(Entry, TEXT("enabledMask"), Enabled) || !InRange(Enabled, 0, FullMask) ||
						(uint32(Enabled) & ~uint32(Set)) != 0)
					{
						return Fail(Error, TEXT("Unknown or duplicate profile, or invalid profile masks: ") + Name);
					}
					FNiagaraDeviceProfileStateEntry& State = Out.Platforms.DeviceProfileStates.AddDefaulted_GetRef();
					State.ProfileName = FName(*Name);
					Seen.Add(State.ProfileName);
					State.SetQualityLevelMask = uint32(Set);
					State.QualityLevelMask = uint32(Enabled);
				}
			}
			if (Out.Platforms.QualityLevelMask == 0 && !Out.Platforms.DeviceProfileStates.ContainsByPredicate(
				[](const FNiagaraDeviceProfileStateEntry& Entry) { return Entry.QualityLevelMask != 0; }))
			{
				return Fail(Error, TEXT("A qualityMask of zero needs an enabled device profile."));
			}

			if (Row->HasField(TEXT("maxDistance")))
			{
				if (!Number(Row, TEXT("maxDistance"), Value) || !IsFloat(Value) || Value <= 0)
				{
					return Fail(Error, TEXT("Expected positive maxDistance in cm."));
				}
				Out.bCullByDistance = true;
				Out.MaxDistance = float(Value);
			}
			if (Row->HasField(TEXT("maxGlobalBudgetUsage")))
			{
				if (!Number(Row, TEXT("maxGlobalBudgetUsage"), Value) || !IsFloat(Value) || Value <= 0)
				{
					return Fail(Error, TEXT("Expected positive maxGlobalBudgetUsage."));
				}
				Out.BudgetScaling.bCullByGlobalBudget = true;
				Out.BudgetScaling.MaxGlobalBudgetUsage = float(Value);
			}
			if (Row->HasField(TEXT("maxInstances")))
			{
				if (!Number(Row, TEXT("maxInstances"), Value) || !InRange(Value, 1, MAX_int32))
				{
					return Fail(Error, TEXT("Expected positive integer maxInstances."));
				}
				Out.bCullMaxInstanceCount = true;
				Out.MaxInstances = int32(Value);
			}
			if (Row->HasField(TEXT("maxSystemInstances")))
			{
				if (!Number(Row, TEXT("maxSystemInstances"), Value) || !InRange(Value, 1, MAX_int32))
				{
					return Fail(Error, TEXT("Expected positive integer maxSystemInstances."));
				}
				Out.bCullPerSystemMaxInstanceCount = true;
				Out.MaxSystemInstances = int32(Value);
			}
			return Out.bCullByDistance || Out.bCullMaxInstanceCount || Out.bCullPerSystemMaxInstanceCount ||
				Out.BudgetScaling.bCullByGlobalBudget || Fail(Error, TEXT("No culling or budget limit supplied."));
		}

		void Describe(const TArray<FSettings>& Settings, int32 Frequency, int32 Reaction, bool bLocal, const FObject& Snapshot)
		{
			const auto Declaration = MakeShared<FJsonObject>();
			Declaration->SetStringField(TEXT("kind"), TEXT("effectType"));
			Declaration->SetStringField(TEXT("frequency"), Frequencies.IsValidIndex(Frequency) ? Frequencies[Frequency] : TEXT("Unknown"));
			Declaration->SetStringField(TEXT("reaction"), Reactions.IsValidIndex(Reaction) ? Reactions[Reaction] : TEXT("Unknown"));
			Declaration->SetBoolField(TEXT("allowLocalPlayers"), bLocal);
			FValues Rows;
			for (const FSettings& Setting : Settings)
			{
				const auto Row = MakeShared<FJsonObject>();
				Row->SetNumberField(TEXT("qualityMask"), Setting.Platforms.QualityLevelMask);
				FValues Profiles;
				for (const auto& State : Setting.Platforms.DeviceProfileStates)
				{
					const auto Entry = MakeShared<FJsonObject>();
					Entry->SetStringField(TEXT("name"), State.ProfileName.ToString());
					Entry->SetNumberField(TEXT("setMask"), State.SetQualityLevelMask);
					Entry->SetNumberField(TEXT("enabledMask"), State.QualityLevelMask);
					Profiles.Add(MakeShared<FJsonValueObject>(Entry));
				}
				Row->SetArrayField(TEXT("profiles"), Profiles);
				if (Setting.bCullByDistance) { Row->SetNumberField(TEXT("maxDistance"), Setting.MaxDistance); }
				if (Setting.bCullMaxInstanceCount) { Row->SetNumberField(TEXT("maxInstances"), Setting.MaxInstances); }
				if (Setting.bCullPerSystemMaxInstanceCount) { Row->SetNumberField(TEXT("maxSystemInstances"), Setting.MaxSystemInstances); }
				if (Setting.BudgetScaling.bCullByGlobalBudget)
				{
					Row->SetNumberField(TEXT("maxGlobalBudgetUsage"), Setting.BudgetScaling.MaxGlobalBudgetUsage);
				}
				Rows.Add(MakeShared<FJsonValueObject>(Row));
			}
			Declaration->SetArrayField(TEXT("settings"), Rows);
			Snapshot->SetObjectField(TEXT("declaration"), Declaration);
			Snapshot->SetArrayField(TEXT("gaps"), FValues());
		}
	}

	bool PlanEffect(const FObject& Declaration, FPlan& Plan, FString& Error)
	{
		using namespace Effect;
		if (!Fields(Declaration, {TEXT("kind"), TEXT("settings"), TEXT("frequency"), TEXT("reaction"), TEXT("allowLocalPlayers")}, Error)) { return false; }
		FString Frequency = TEXT("SpawnOnly"), Reaction = TEXT("DeactivateImmediate");
		bool bLocal = false;
		if ((Declaration->HasField(TEXT("frequency")) && !String(Declaration, TEXT("frequency"), Frequency)) ||
			(Declaration->HasField(TEXT("reaction")) && !String(Declaration, TEXT("reaction"), Reaction)) ||
			(Declaration->HasField(TEXT("allowLocalPlayers")) && (!Declaration->HasTypedField<EJson::Boolean>(TEXT("allowLocalPlayers")) ||
				!Declaration->TryGetBoolField(TEXT("allowLocalPlayers"), bLocal))) ||
			!Frequencies.Contains(Frequency) || !Reactions.Contains(Reaction))
		{
			return Fail(Error, TEXT("Invalid frequency, reaction or allowLocalPlayers."));
		}
		const FValues* Rows = nullptr;
		if (!Declaration->TryGetArrayField(TEXT("settings"), Rows) || Rows->IsEmpty() || Rows->Num() > 32)
		{
			return Fail(Error, TEXT("Expected 1 to 32 effect settings rows."));
		}
		TArray<FSettings> Settings;
		Settings.Reserve(Rows->Num());
		TArray<const FNiagaraPlatformSet*> Sets;
		for (const auto& Value : *Rows)
		{
			const TSharedPtr<FJsonObject>* Row = nullptr;
			if (!Value || !Value->TryGetObject(Row)) { return Fail(Error, TEXT("Expected an effect settings object.")); }
			FSettings& Setting = Settings.AddDefaulted_GetRef();
			if (!ParseRow(Row->ToSharedRef(), Setting, Error))
			{
				Error = FString::Printf(TEXT("settings[%d]: %s"), Sets.Num(), *Error);
				return false;
			}
			Sets.Add(&Setting.Platforms);
		}
		TArray<FNiagaraPlatformSetConflictInfo> Conflicts;
		if (FNiagaraPlatformSet::GatherConflicts(Sets, Conflicts))
		{
			return Fail(Error, FString::Printf(TEXT("Overlapping settings[%d] and settings[%d] on %s."),
				Conflicts[0].SetAIndex, Conflicts[0].SetBIndex, *Conflicts[0].Conflicts[0].ProfileName.ToString()));
		}
		const int32 FrequencyIndex = Frequencies.IndexOfByKey(Frequency);
		const int32 ReactionIndex = Reactions.IndexOfByKey(Reaction);
		Describe(Settings, FrequencyIndex, ReactionIndex, bLocal, Plan.Snapshot);
		Plan.Instantiate = [Settings = MoveTemp(Settings), FrequencyIndex, ReactionIndex, bLocal](UPackage* Package, FName Name, FString&)
		{
			auto* Asset = NewObject<UNiagaraEffectType>(Package, Name, RF_Public | RF_Standalone | RF_Transactional);
			Asset->bAllowCullingForLocalPlayers = bLocal;
			Asset->UpdateFrequency = ENiagaraScalabilityUpdateFrequency(FrequencyIndex);
			Asset->CullReaction = ENiagaraCullReaction(ReactionIndex);
			Asset->SystemScalabilitySettings.Settings = Settings;
			return Asset;
		};
		return true;
	}

	bool InspectEffect(UObject* Asset, const FObject& Snapshot, FString& Error)
	{
		const auto* Type = CastChecked<UNiagaraEffectType>(Asset);
		const auto& Settings = Type->SystemScalabilitySettings.Settings;
		Effect::Describe(Settings, int32(Type->UpdateFrequency), int32(Type->CullReaction), Type->bAllowCullingForLocalPlayers, Snapshot);
		FValues Gaps;
		const auto Gap = [&Gaps](const FString& Reason) { Gaps.Add(MakeShared<FJsonValueString>(Reason)); };
		for (TFieldIterator<FProperty> It(Type->GetClass()); It; ++It)
		{
			const FString Key = It->GetName();
			if (It->HasAnyPropertyFlags(CPF_Edit) && Key != TEXT("UpdateFrequency") && Key != TEXT("CullReaction") &&
				Key != TEXT("bAllowCullingForLocalPlayers") && Key != TEXT("SystemScalabilitySettings") &&
				!It->Identical_InContainer(Type, GetDefault<UNiagaraEffectType>()))
			{
				Gap(Key);
			}
		}

		// Compare the projected rows with the actual reflected rows. This catches disabled but
		// non-default values, visibility settings, curves and future fields outside the writer.
		FPlan Projection;
		FString Reason;
		if (!PlanEffect(Snapshot->GetObjectField(TEXT("declaration")).ToSharedRef(), Projection, Reason))
		{
			Gap(Reason);
		}
		const auto* Container = FindFProperty<FStructProperty>(Type->GetClass(), TEXT("SystemScalabilitySettings"));
		const auto* Array = Container ? FindFProperty<FArrayProperty>(Container->Struct, TEXT("Settings")) : nullptr;
		const auto* Inner = Array ? CastField<FStructProperty>(Array->Inner) : nullptr;
		if (!Inner) { return Fail(Error, TEXT("Cannot inspect effect scalability layout on this engine.")); }
		const auto& Rows = Snapshot->GetObjectField(TEXT("declaration"))->GetArrayField(TEXT("settings"));
		for (int32 Index = 0; Index < Settings.Num(); ++Index)
		{
			Effect::FSettings Projected;
			if (!Effect::ParseRow(Rows[Index]->AsObject().ToSharedRef(), Projected, Reason)) { continue; }
			for (TFieldIterator<FProperty> It(Inner->Struct); It; ++It)
			{
				if (It->HasAnyPropertyFlags(CPF_Edit) && !It->Identical_InContainer(&Settings[Index], &Projected))
				{
					Gap(FString::Printf(TEXT("settings[%d].%s"), Index, *It->GetName()));
				}
			}
		}
		Snapshot->SetArrayField(TEXT("gaps"), Gaps);
		return true;
	}
}
#endif
