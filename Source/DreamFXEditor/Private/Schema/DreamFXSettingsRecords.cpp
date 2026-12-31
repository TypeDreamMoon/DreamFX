#include "Schema/DreamFXSettingsRecords.h"

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Dom/JsonObject.h"
#include "DreamFXTypes.h"
#include "JsonObjectConverter.h"
#include "Misc/EngineVersionComparison.h"
#if !UE_VERSION_OLDER_THAN(5, 8, 0) && UE_VERSION_OLDER_THAN(5, 9, 0)
#include "NiagaraSettings.h"
#endif
#include "UObject/EnumProperty.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "WriteBack/DreamFXSourceValue.h"

namespace UE::DreamFX::Editor::SettingsRecords
{
	namespace
	{
		// These are finite records, not a property bag. A new persistent member or a changed
		// type requires review before the enclosing record can be written on that engine.
		enum class EMember : uint8 { Bool, Int, UInt, Float, Name, Enum, Record, Array };
		struct FRecord;
		struct FMember
		{
			const TCHAR* Key;
			EMember Kind;
			const FRecord* Child = nullptr;
			const TCHAR* EnumName = nullptr;
		};
		struct FRecord
		{
			const TCHAR* Native;
			const TCHAR* Call;
			TArrayView<const FMember> Members;
		};

		const FMember ProfileFields[] = {
			{ TEXT("ProfileName"), EMember::Name },
			{ TEXT("QualityLevelMask"), EMember::UInt },
			{ TEXT("SetQualityLevelMask"), EMember::UInt },
		};
		const FRecord Profile{ TEXT("NiagaraDeviceProfileStateEntry"), TEXT("profile"), ProfileFields };
		const FMember ConditionFields[] = {
			{ TEXT("CVarName"), EMember::Name },
			{ TEXT("PassResponse"), EMember::Enum, nullptr, TEXT("ENiagaraCVarConditionResponse") },
			{ TEXT("FailResponse"), EMember::Enum, nullptr, TEXT("ENiagaraCVarConditionResponse") },
			{ TEXT("Value"), EMember::Bool },
			{ TEXT("MinInt"), EMember::Int }, { TEXT("MaxInt"), EMember::Int },
			{ TEXT("MinFloat"), EMember::Float }, { TEXT("MaxFloat"), EMember::Float },
			{ TEXT("bUseMinInt"), EMember::Bool }, { TEXT("bUseMaxInt"), EMember::Bool },
			{ TEXT("bUseMinFloat"), EMember::Bool }, { TEXT("bUseMaxFloat"), EMember::Bool },
		};
		const FRecord Condition{ TEXT("NiagaraPlatformSetCVarCondition"), TEXT("condition"), ConditionFields };
		const FMember PlatformFields[] = {
			{ TEXT("QualityLevelMask"), EMember::Int },
			{ TEXT("DeviceProfileStates"), EMember::Array, &Profile },
			{ TEXT("CVarConditions"), EMember::Array, &Condition },
		};
		const FRecord Platform{ TEXT("NiagaraPlatformSet"), TEXT("platform"), PlatformFields };

		const FMember RampFields[] = {
			{ TEXT("StartX"), EMember::Float }, { TEXT("StartY"), EMember::Float },
			{ TEXT("EndX"), EMember::Float }, { TEXT("EndY"), EMember::Float },
		};
		const FRecord Ramp{ TEXT("NiagaraLinearRamp"), TEXT("ramp"), RampFields };
		const FMember BudgetFields[] = {
			{ TEXT("bCullByGlobalBudget"), EMember::Bool },
			{ TEXT("bScaleMaxDistanceByGlobalBudgetUse"), EMember::Bool },
			{ TEXT("bScaleMaxInstanceCountByGlobalBudgetUse"), EMember::Bool },
			{ TEXT("bScaleSystemInstanceCountByGlobalBudgetUse"), EMember::Bool },
			{ TEXT("MaxGlobalBudgetUsage"), EMember::Float },
			{ TEXT("MaxDistanceScaleByGlobalBudgetUse"), EMember::Record, &Ramp },
			{ TEXT("MaxInstanceCountScaleByGlobalBudgetUse"), EMember::Record, &Ramp },
			{ TEXT("MaxSystemInstanceCountScaleByGlobalBudgetUse"), EMember::Record, &Ramp },
		};
		const FRecord Budget{ TEXT("NiagaraGlobalBudgetScaling"), TEXT("budget"), BudgetFields };
		const FMember VisibilityFields[] = {
			{ TEXT("bCullWhenNotRendered"), EMember::Bool },
			{ TEXT("bCullByViewFrustum"), EMember::Bool },
			{ TEXT("bAllowPreCullingByViewFrustum"), EMember::Bool },
			{ TEXT("MaxTimeOutsideViewFrustum"), EMember::Float },
			{ TEXT("MaxTimeWithoutRender"), EMember::Float },
		};
		const FRecord Visibility{ TEXT("NiagaraSystemVisibilityCullingSettings"), TEXT("visibility"), VisibilityFields };
		const FMember SystemOverrideFields[] = {
			{ TEXT("Platforms"), EMember::Record, &Platform },
			{ TEXT("bOverrideDistanceSettings"), EMember::Bool },
			{ TEXT("bCullByDistance"), EMember::Bool }, { TEXT("MaxDistance"), EMember::Float },
			{ TEXT("bOverrideInstanceCountSettings"), EMember::Bool },
			{ TEXT("bCullMaxInstanceCount"), EMember::Bool }, { TEXT("MaxInstances"), EMember::Int },
			{ TEXT("bOverridePerSystemInstanceCountSettings"), EMember::Bool },
			{ TEXT("bCullPerSystemMaxInstanceCount"), EMember::Bool }, { TEXT("MaxSystemInstances"), EMember::Int },
			{ TEXT("bOverrideVisibilitySettings"), EMember::Bool },
			{ TEXT("VisibilityCulling"), EMember::Record, &Visibility },
			{ TEXT("bOverrideGlobalBudgetScalingSettings"), EMember::Bool },
			{ TEXT("BudgetScaling"), EMember::Record, &Budget },
			{ TEXT("bOverrideCullProxySettings"), EMember::Bool },
			{ TEXT("CullProxyMode"), EMember::Enum, nullptr, TEXT("ENiagaraCullProxyMode") },
			{ TEXT("MaxSystemProxies"), EMember::Int },
		};
		const FRecord SystemOverride{ TEXT("NiagaraSystemScalabilityOverride"), TEXT("systemOverride"), SystemOverrideFields };
		const FMember EmitterOverrideFields[] = {
			{ TEXT("Platforms"), EMember::Record, &Platform },
			{ TEXT("bOverrideSpawnCountScale"), EMember::Bool },
			{ TEXT("bScaleSpawnCount"), EMember::Bool },
			{ TEXT("SpawnCountScale"), EMember::Float },
		};
		const FRecord EmitterOverride{ TEXT("NiagaraEmitterScalabilityOverride"), TEXT("emitterOverride"), EmitterOverrideFields };

		// Niagara wraps each ordered array in a one-field structure. Validate its shape
		// as well as the element, but present the language with the array directly.
		const FMember SystemListFields[] = { { TEXT("Overrides"), EMember::Array, &SystemOverride } };
		const FRecord SystemList{ TEXT("NiagaraSystemScalabilityOverrides"), TEXT(""), SystemListFields };
		const FMember EmitterListFields[] = { { TEXT("Overrides"), EMember::Array, &EmitterOverride } };
		const FRecord EmitterList{ TEXT("NiagaraEmitterScalabilityOverrides"), TEXT(""), EmitterListFields };

		const FRecord* Spec(ESettingKind Kind)
		{
			switch (Kind)
			{
			case ESettingKind::PlatformSet: return &Platform;
			case ESettingKind::SystemOverrides: return &SystemList;
			case ESettingKind::EmitterOverrides: return &EmitterList;
			default: return nullptr;
			}
		}

		const UScriptStruct* ChildType(const FProperty* Property, EMember Kind)
		{
			if (Kind == EMember::Array)
			{
				const auto* Array = CastField<FArrayProperty>(Property);
				Property = Array ? Array->Inner : nullptr;
			}
			const auto* Struct = CastField<FStructProperty>(Property);
			return Struct ? Struct->Struct.Get() : nullptr;
		}

		bool MatchesRecord(const UScriptStruct* Type, const FRecord& Record)
		{
			if (!Type || Type->GetPathName() != FString(TEXT("/Script/Niagara.")) + Record.Native) { return false; }
			int32 Persistent = 0;
			for (TFieldIterator<FProperty> It(Type); It; ++It)
			{
				if (!It->HasAnyPropertyFlags(CPF_Transient | CPF_Deprecated)) { ++Persistent; }
			}
			if (Persistent != Record.Members.Num()) { return false; }
			for (const FMember& Member : Record.Members)
			{
				const FProperty* P = Type->FindPropertyByName(Member.Key);
				if (!P || P->ArrayDim != 1 || !P->HasAnyPropertyFlags(CPF_Edit)
					|| P->HasAnyPropertyFlags(CPF_EditConst | CPF_Transient | CPF_Deprecated | CPF_EditorOnly
						| CPF_DuplicateTransient | CPF_SkipSerialization | CPF_InstancedReference | CPF_ContainsInstancedReference))
				{
					return false;
				}
				switch (Member.Kind)
				{
				case EMember::Bool: if (!P->IsA<FBoolProperty>()) { return false; } break;
				case EMember::Int: if (!P->IsA<FIntProperty>()) { return false; } break;
				case EMember::UInt: if (!P->IsA<FUInt32Property>()) { return false; } break;
				case EMember::Float: if (!P->IsA<FFloatProperty>()) { return false; } break;
				case EMember::Name: if (!P->IsA<FNameProperty>()) { return false; } break;
				case EMember::Enum:
				{
					const auto* Enum = CastField<FEnumProperty>(P);
					if (!Enum || !Enum->GetEnum() || Enum->GetEnum()->GetName() != Member.EnumName) { return false; }
					break;
				}
				default:
					if (!MatchesRecord(ChildType(P, Member.Kind), *Member.Child)) { return false; }
				}
			}
			return true;
		}

		const TCHAR* Argument(const FMember& Member)
		{
			return Member.Kind == EMember::Bool && Member.Key[0] == 'b' ? Member.Key + 1 : Member.Key;
		}

		TSharedRef<FJsonObject> DescribeRecord(const FRecord& Record)
		{
			const auto Result = MakeShared<FJsonObject>();
			Result->SetStringField(TEXT("type"), Record.Native);
			Result->SetStringField(TEXT("call"), Record.Call);
			TArray<TSharedPtr<FJsonValue>> Fields;
			for (const FMember& Member : Record.Members)
			{
				const auto Field = MakeShared<FJsonObject>();
				Field->SetStringField(TEXT("name"), Argument(Member));
				Field->SetStringField(TEXT("property"), Member.Key);
				const TCHAR* Kinds[] = { TEXT("bool"), TEXT("int32"), TEXT("uint32"), TEXT("float"),
					TEXT("name"), TEXT("enum"), TEXT("record"), TEXT("array") };
				Field->SetStringField(TEXT("kind"), Kinds[static_cast<uint8>(Member.Kind)]);
				if (Member.EnumName) { Field->SetStringField(TEXT("enum"), Member.EnumName); }
				if (Member.Child) { Field->SetObjectField(TEXT("record"), DescribeRecord(*Member.Child)); }
				Fields.Add(MakeShared<FJsonValueObject>(Field));
			}
			Result->SetArrayField(TEXT("arguments"), Fields);
			return Result;
		}

		TSharedPtr<FJsonObject> Defaults(const UScriptStruct* Type)
		{
			FStructOnScope Instance(Type);
			const auto Object = MakeShared<FJsonObject>();
			if (!FJsonObjectConverter::UStructToJsonObject(Type, Instance.GetStructMemory(), Object)) { return nullptr; }
			return Object;
		}

		// Scalars are checked both ways. In particular a profile mask is uint32 and must
		// never pass through the language's float formatter or the current quality level.
		bool ScalarText(const FMember& Member, const FProperty* Property, const TSharedPtr<FJsonValue>& Value, FString& Text)
		{
			if (!Value) { return false; }
			switch (Member.Kind)
			{
			case EMember::Bool:
				if (Value->Type != EJson::Boolean) { return false; }
				Text = Value->AsBool() ? TEXT("true") : TEXT("false");
				return true;
			case EMember::Int:
			case EMember::UInt:
			case EMember::Float:
			{
				if (Value->Type != EJson::Number || !FMath::IsFinite(Value->AsNumber())) { return false; }
				const double Number = Value->AsNumber();
				if (Member.Kind == EMember::Float)
				{
					if (FMath::Abs(Number) > MAX_flt) { return false; }
					Text = FormatFloatLossless(static_cast<float>(Number));
					return true;
				}
				const bool bUnsigned = Member.Kind == EMember::UInt;
				if (Number < (bUnsigned ? 0.0 : static_cast<double>(MIN_int32))
					|| Number > (bUnsigned ? static_cast<double>(MAX_uint32) : static_cast<double>(MAX_int32))
					|| Number != FMath::RoundToDouble(Number)) { return false; }
				Text = FString::Printf(TEXT("%lld"), static_cast<int64>(Number));
				return true;
			}
			case EMember::Enum:
			{
				if (Value->Type != EJson::String) { return false; }
				const UEnum* Enum = CastFieldChecked<FEnumProperty>(Property)->GetEnum();
				Text = Value->AsString();
				const int32 Index = Enum->GetIndexByNameString(Text);
				return Index != INDEX_NONE && !Enum->HasMetaData(TEXT("Hidden"), Index)
					&& !Text.EndsWith(TEXT("_MAX")) && Enum->GetNameStringByIndex(Index) == Text;
			}
			case EMember::Name:
			{
				if (Value->Type != EJson::String) { return false; }
				const FString Name = Value->AsString();
				if (Name.IsEmpty() || Name.Len() >= NAME_SIZE || Name.Equals(TEXT("None"), ESearchCase::IgnoreCase)
					|| Name.TrimStartAndEnd() != Name || Name.Contains(TEXT("\n")) || Name.Contains(TEXT("\r"))) { return false; }
				Text = QuoteSourceString(Name);
				return true;
			}
			default: return false;
			}
		}

		bool LowerRecord(const FRecord& Record, const UScriptStruct* Type, const FValue& Value,
			const TSharedPtr<FJsonObject>& Object, FString& Error);

		bool LowerMember(const FMember& Member, const FProperty* Property, const FValue& Value,
			TSharedPtr<FJsonValue>& Json, FString& Error)
		{
			if (Member.Kind == EMember::Record)
			{
				return Json && Json->Type == EJson::Object && LowerRecord(*Member.Child, ChildType(Property, Member.Kind),
					Value, Json->AsObject(), Error);
			}
			if (Member.Kind == EMember::Array)
			{
				if (Value.Kind != EValueKind::Array) { return false; }
				const UScriptStruct* Type = ChildType(Property, Member.Kind);
				TArray<TSharedPtr<FJsonValue>> Items;
				for (const FValuePtr& Element : Value.Elements)
				{
					const auto Child = Defaults(Type);
					if (!Element || !LowerRecord(*Member.Child, Type, *Element, Child, Error)) { return false; }
					Items.Add(MakeShared<FJsonValueObject>(Child));
				}
				Json = MakeShared<FJsonValueArray>(Items);
				return true;
			}
			switch (Value.Kind)
			{
			case EValueKind::Number: Json = MakeShared<FJsonValueNumber>(Value.Number); break;
			case EValueKind::Bool: Json = MakeShared<FJsonValueBoolean>(Value.bBool); break;
			case EValueKind::String:
				if (Member.Kind != EMember::Name) { return false; }
				Json = MakeShared<FJsonValueString>(Value.Text);
				break;
			case EValueKind::Name:
				if (Member.Kind != EMember::Enum) { return false; }
				Json = MakeShared<FJsonValueString>(Value.Text);
				break;
			default: return false;
			}
			FString Text;
			return ScalarText(Member, Property, Json, Text);
		}

		bool LowerRecord(const FRecord& Record, const UScriptStruct* Type, const FValue& Value,
			const TSharedPtr<FJsonObject>& Object, FString& Error)
		{
			if (!Object || Value.Kind != EValueKind::Call || Value.Text != Record.Call
				|| !Value.Elements.IsEmpty() || !Value.VersionPin.IsEmpty())
			{
				Error = FString::Printf(TEXT("expected %s(...) with named arguments"), Record.Call);
				return false;
			}
			TSet<FString> Seen;
			for (const FNamedArgument& Arg : Value.Arguments)
			{
				const FMember* Member = Record.Members.FindByPredicate([&](const FMember& Candidate)
					{ return Arg.Name == Argument(Candidate); });
				if (!Member || !Arg.Value || Seen.Contains(Arg.Name))
				{
					Error = FString::Printf(TEXT("unknown or duplicate %s.%s"), Record.Call, *Arg.Name);
					return false;
				}
				Seen.Add(Arg.Name);
				const FString Key = FJsonObjectConverter::StandardizeCase(Member->Key);
				TSharedPtr<FJsonValue> Json = Object->TryGetField(Key);
				if (!Json || !LowerMember(*Member, Type->FindPropertyByName(Member->Key), *Arg.Value, Json, Error))
				{
					if (Error.IsEmpty()) { Error = FString::Printf(TEXT("invalid literal for %s.%s"), Record.Call, *Arg.Name); }
					return false;
				}
				Object->SetField(Key, Json);
			}
			return true;
		}

		bool RenderRecord(const FRecord& Record, const UScriptStruct* Type, const TSharedPtr<FJsonObject>& Object,
			const TSharedPtr<FJsonObject>& Base, FString& Out, FString& Error);

		bool RenderArray(const FRecord& Record, const UScriptStruct* Type, const TSharedPtr<FJsonValue>& Value,
			FString& Out, FString& Error)
		{
			if (!Value || Value->Type != EJson::Array) { return false; }
			const auto Base = Defaults(Type);
			TArray<FString> Items;
			TSet<FString> Profiles;
			for (const auto& Item : Value->AsArray())
			{
				FString Text;
				if (!Item || Item->Type != EJson::Object || !RenderRecord(Record, Type, Item->AsObject(), Base, Text, Error))
				{
					Error = FString::Printf(TEXT("%s[%d] %s"), Record.Call, Items.Num(), *Error);
					return false;
				}
				if (&Record == &Profile)
				{
					const FString Name = Item->AsObject()->GetStringField(TEXT("profileName")).ToLower();
					if (Profiles.Contains(Name)) { Error = TEXT("duplicate device profile ") + Name; return false; }
					Profiles.Add(Name);
#if !UE_VERSION_OLDER_THAN(5, 8, 0) && UE_VERSION_OLDER_THAN(5, 9, 0)
					// PostLoad can rewrite these profile entries into other profiles or conditions.
					for (const auto& Redirect : GetDefault<UNiagaraSettings>()->PlatformSetRedirects)
					{
						if (Redirect.ProfileNames.Contains(FName(*Name, FNAME_Find)))
						{
							Error = TEXT("device profile redirected on load: ") + Name;
							return false;
						}
					}
#endif
				}
				Items.Add(Text);
			}
			Out = TEXT("[") + FString::Join(Items, TEXT(", ")) + TEXT("]");
			return true;
		}

		bool RenderRecord(const FRecord& Record, const UScriptStruct* Type, const TSharedPtr<FJsonObject>& Object,
			const TSharedPtr<FJsonObject>& Base, FString& Out, FString& Error)
		{
			if (!Object || !Base || Object->Values.Num() != Record.Members.Num())
			{
				Error = FString::Printf(TEXT("incomplete or unknown fields in %s"), Record.Call);
				return false;
			}
			TArray<FString> Arguments;
			for (const FMember& Member : Record.Members)
			{
				const FString Key = FJsonObjectConverter::StandardizeCase(Member.Key);
				const auto Value = Object->TryGetField(Key);
				const auto Default = Base->TryGetField(Key);
				const FProperty* Property = Type->FindPropertyByName(Member.Key);
				FString Text;
				bool bOk = false;
				if (Value && Default)
				{
					if (Member.Kind == EMember::Record)
					{
						bOk = Value->Type == EJson::Object && Default->Type == EJson::Object
							&& RenderRecord(*Member.Child, ChildType(Property, Member.Kind), Value->AsObject(),
								Default->AsObject(), Text, Error);
					}
					else if (Member.Kind == EMember::Array)
					{
						bOk = RenderArray(*Member.Child, ChildType(Property, Member.Kind), Value, Text, Error);
					}
					else { bOk = ScalarText(Member, Property, Value, Text); }
				}
				if (!bOk)
				{
					Error = FString::Printf(TEXT("%s.%s missing or unsupported. %s"), Record.Call, Argument(Member), *Error);
					return false;
				}
				if (!FJsonValue::CompareEqual(*Value, *Default))
				{
					Arguments.Add(FString::Printf(TEXT("%s = %s"), Argument(Member), *Text));
				}
			}
			Out = FString::Printf(TEXT("%s(%s)"), Record.Call, *FString::Join(Arguments, TEXT(", ")));
			return true;
		}
	}

	bool Matches(const FProperty* Property, ESettingKind Kind)
	{
		const FRecord* Record = Spec(Kind);
		return Record && MatchesRecord(ChildType(Property, EMember::Record), *Record);
	}

	void Describe(const FSettingMapping& Field, const TSharedRef<FJsonObject>& Row)
	{
		if (const FRecord* Record = Spec(Field.Kind))
		{
			Row->SetObjectField(TEXT("record"), DescribeRecord(Field.IsOverrides() ? *Record->Members[0].Child : *Record));
			Row->SetBoolField(TEXT("array"), Field.IsOverrides());
		}
		if (Field.Kind == ESettingKind::PlatformSet || Field.Kind == ESettingKind::Mask)
		{
			Row->SetStringField(TEXT("exclusiveWith"), Field.Kind == ESettingKind::Mask ? TEXT("PlatformSet") : TEXT("QualityLevelMask"));
		}
	}

	bool Lower(const FSettingMapping& Field, const FValue& Source, TSharedPtr<FJsonValue>& Out, FString& Error)
	{
		const FProperty* Property = Field.ResolveProperty(Error);
		const FRecord* Record = Spec(Field.Kind);
		if (!Property || !Record || !Field.CanGenerate()) { return false; }
		const auto* Type = ChildType(Property, EMember::Record);
		const auto Object = Defaults(Type);
		if (!Object) { Error = TEXT("missing structure defaults"); return false; }
		if (Field.IsOverrides())
		{
			TSharedPtr<FJsonValue> List;
			if (!LowerMember(Record->Members[0], Type->FindPropertyByName(TEXT("Overrides")), Source, List, Error))
			{
				if (Error.IsEmpty()) { Error = TEXT("expected a typed array of overrides"); }
				return false;
			}
			Object->SetField(TEXT("overrides"), List);
		}
		else if (!LowerRecord(*Record, Type, Source, Object, Error)) { return false; }
		Out = MakeShared<FJsonValueObject>(Object);
		return true;
	}

	bool Render(const FSettingMapping& Field, const TSharedPtr<FJsonValue>& Value, FString& Out, FString& Error)
	{
		const FProperty* Property = Field.ResolveProperty(Error);
		const FRecord* Record = Spec(Field.Kind);
		if (!Property || !Record) { return false; }
		const auto* Type = ChildType(Property, EMember::Record);
		if (!Value || Value->Type != EJson::Object) { Error = TEXT("expected a structure"); return false; }
		if (Field.IsOverrides())
		{
			const auto Object = Value->AsObject();
			const auto* Inner = ChildType(Type->FindPropertyByName(TEXT("Overrides")), EMember::Array);
			if (!Object || Object->Values.Num() != 1 || !RenderArray(*Record->Members[0].Child, Inner,
				Object->TryGetField(TEXT("overrides")), Out, Error))
			{
				if (Error.IsEmpty()) { Error = TEXT("incomplete or unknown override container"); }
				return false;
			}
			return true;
		}
		return RenderRecord(*Record, Type, Value->AsObject(), Defaults(Type), Out, Error);
	}

	bool NeedsFullPlatform(const TSharedPtr<FJsonObject>& Settings)
	{
		if (!Settings) { return false; }
		const TSharedPtr<FJsonObject>* Object = nullptr;
		if (!Settings->TryGetObjectField(TEXT("Platforms"), Object) || !Object || !*Object) { return true; }
		// A mask cannot represent extra members, profile filters or CVar conditions. Neither
		// can it clear a nonempty inherited array. In all these cases use the full record.
		if ((*Object)->Values.Num() != Platform.Members.Num()) { return true; }
		for (const TCHAR* Key : { TEXT("deviceProfileStates"), TEXT("cVarConditions") })
		{
			const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
			if (!(*Object)->TryGetArrayField(Key, Array) || !Array || !Array->IsEmpty()) { return true; }
		}
		return false;
	}
}
