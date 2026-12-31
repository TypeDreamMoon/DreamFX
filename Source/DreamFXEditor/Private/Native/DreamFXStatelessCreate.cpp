#include "Native/DreamFXStatelessCreate.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

#if DREAMFX_STATELESS_CREATE
#include "Adapter/DreamFXNiagaraAdapter.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "DreamFXParser.h"
#include "Generation/DreamFXGenerator.h"
#include "Materials/MaterialInterface.h"
#include "Misc/PackageName.h"
#include "NiagaraEmitterBase.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystem.h"
#include "Stateless/NiagaraStatelessDistribution.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#endif

namespace UE::DreamFX::Editor::Stateless
{
	using FSpecObject = TSharedRef<FJsonObject>;

	static bool Refuse(FString& Error, const FString& Reason)
	{
		Error = TEXT("DFX8017: ") + Reason;
		return false;
	}

#if DREAMFX_STATELESS_CREATE
	static constexpr const TCHAR* SpritePath = TEXT("/Niagara/DefaultAssets/DefaultSpriteMaterial.DefaultSpriteMaterial");
	static constexpr const TCHAR* DefaultTemplate = TEXT("/Script/Niagara.NiagaraStatelessEmitterDefault");

	static bool HasShape()
	{
		const UClass* Class = FindObject<UClass>(nullptr, TEXT("/Script/Niagara.NiagaraStatelessEmitter"));
		TArray<FString> Modules;
		return Class && ReadTemplate(Modules)
			&& FindFProperty<FObjectProperty>(Class, TEXT("EmitterTemplate"))
			&& FindFProperty<FStructProperty>(Class, TEXT("EmitterState"))
			&& FindFProperty<FStructProperty>(Class, TEXT("Platforms"))
			&& FindFProperty<FArrayProperty>(Class, TEXT("Modules"))
			&& FindFProperty<FArrayProperty>(Class, TEXT("SpawnInfos"))
			&& FindFProperty<FArrayProperty>(Class, TEXT("RendererProperties"));
	}

	static FSpecObject Example()
	{
		FSpecObject Spec = MakeShared<FJsonObject>();
		auto Add = [&](const TCHAR* Name, const TCHAR* Mode, std::initializer_list<double> Channels)
		{
			FSpecObject Field = MakeShared<FJsonObject>();
			Field->SetStringField(TEXT("mode"), Mode);
			TArray<TSharedPtr<FJsonValue>> Values;
			for (double Value : Channels) { Values.Add(MakeShared<FJsonValueNumber>(Value)); }
			Field->SetArrayField(TEXT("values"), Values);
			Spec->SetObjectField(Name, Field);
		};
		Add(TEXT("duration"), TEXT("UniformConstant"), { 1.5 });
		Add(TEXT("rate"), TEXT("UniformRange"), { 12, 20 });
		Add(TEXT("burst"), TEXT("UniformConstant"), { 8 });
		Add(TEXT("lifetime"), TEXT("UniformRange"), { 0.35, 0.7 });
		Add(TEXT("size"), TEXT("UniformRange"), { 2, 5 });
		Add(TEXT("velocity"), TEXT("NonUniformRange"), { -65, -65, 40, 65, 65, 120 });
		Add(TEXT("color"), TEXT("NonUniformConstant"), { 1, 0.5, 0.125, 1 });
		Spec->SetNumberField(TEXT("burstTime"), 0.125);
		Spec->SetNumberField(TEXT("qualityMask"), -1);
		Spec->SetBoolField(TEXT("rateEnabled"), true);
		Spec->SetBoolField(TEXT("burstEnabled"), true);
		Spec->SetBoolField(TEXT("velocityEnabled"), true);
		Spec->SetBoolField(TEXT("statelessFirst"), false);
		return Spec;
	}

	struct FDistribution
	{
		ENiagaraDistributionMode Mode = ENiagaraDistributionMode::UniformConstant;
		TArray<float> Values;

		bool Parse(const FJsonObject& Spec, const TCHAR* Name, int32 Width, double Low, double High,
			FString& Error, bool bInteger = false)
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			FString Kind;
			const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
			if (!Spec.TryGetObjectField(Name, Object) || (*Object)->Values.Num() != 2
				|| !(*Object)->TryGetStringField(TEXT("mode"), Kind))
			{
				return Refuse(Error, FString(Name) + TEXT(" requires exactly mode and values."));
			}
			if (Width == 4 && Kind == TEXT("Binding"))
			{
				FString Parameter;
				if (!(*Object)->TryGetStringField(TEXT("parameter"), Parameter) || Parameter != TEXT("User.SparkTint"))
				{
					return Refuse(Error, TEXT("color binding requires the declared User.SparkTint color."));
				}
				Mode = ENiagaraDistributionMode::Binding;
				return true;
			}
			if (!(*Object)->TryGetArrayField(TEXT("values"), Array))
			{
				return Refuse(Error, FString(Name) + TEXT(" requires a channel array."));
			}
			const bool bGradient = Width == 4 && Kind == TEXT("ColorGradient");
			const bool bRange = Kind == TEXT("UniformRange") || Kind == TEXT("NonUniformRange");
			const bool bUniform = Kind == TEXT("UniformRange") || Kind == TEXT("UniformConstant");
			if ((!bRange && !bUniform && !bGradient && Kind != TEXT("NonUniformConstant"))
				|| (!bUniform && Width == 1) || (bUniform && Width == 3))
			{
				return Refuse(Error, FString(Name) + TEXT(" does not support ") + Kind);
			}
			Mode = bUniform
				? (bRange ? ENiagaraDistributionMode::UniformRange : ENiagaraDistributionMode::UniformConstant)
				: (bRange ? ENiagaraDistributionMode::NonUniformRange : ENiagaraDistributionMode::NonUniformConstant);
			const int32 Count = bUniform ? 1 : Width;
			if (bGradient)
			{
				if (Array->Num() < 8 || Array->Num() > 32 || Array->Num() % 4 != 0)
				{
					return Refuse(Error, TEXT("ColorGradient requires two to eight RGBA stops."));
				}
				Mode = ENiagaraDistributionMode::ColorGradient;
			}
			else if (Array->Num() != Count * (bRange ? 2 : 1))
			{
				return Refuse(Error, FString(Name) + TEXT(" has the wrong channel count."));
			}
			for (const auto& Item : *Array)
			{
				double Number = 0.0;
				if (!Item || Item->Type != EJson::Number || !Item->TryGetNumber(Number)
					|| !FMath::IsFinite(Number) || Number < Low || Number > High
					|| (bInteger && static_cast<int32>(Number) != Number)
					|| (bRange && Values.Num() >= Count && Number < (*Array)[Values.Num() - Count]->AsNumber()))
				{
					return Refuse(Error, FString(Name) + TEXT(" has an invalid channel or inverted range."));
				}
				Values.Add(static_cast<float>(Number));
			}
			return true;
		}

		bool Apply(const UStruct* Type, void* Owner, const TCHAR* Name, const TCHAR* Expected, FString& Error) const
		{
			const FStructProperty* Property = FindFProperty<FStructProperty>(Type, Name);
			const UScriptStruct* Base = FindObject<UScriptStruct>(nullptr, TEXT("/Script/Niagara.NiagaraDistributionBase"));
			if (!Property || !Base || !Property->Struct->IsChildOf(Base) || Property->Struct->GetName() != Expected)
			{
				return Refuse(Error, FString(Name) + TEXT(" distribution shape changed."));
			}
			auto* Native = Property->ContainerPtrToValuePtr<FNiagaraDistributionBase>(Owner);
			if (!Native->AllowDistributionMode(Mode, Property))
			{
				return Refuse(Error, FString(Name) + TEXT(" disallows this distribution mode."));
			}
			Native->Mode = Mode;
			if (Mode == ENiagaraDistributionMode::Binding)
			{
				Native->ParameterBinding = FNiagaraVariableBase(FNiagaraTypeDefinition::GetColorDef(), FName(TEXT("User.SparkTint")));
				return true;
			}
			if (Mode == ENiagaraDistributionMode::ColorGradient)
			{
				Native->SetLookupValueMode(static_cast<uint8>(ENiagaraDistributionInitialLookupValueMode::Random));
				Native->ChannelCurves.Reset();
				Native->ChannelCurves.SetNum(4);
				const int32 Stops = Values.Num() / 4;
				for (int32 Channel = 0; Channel < 4; ++Channel)
				{
					FRichCurve& Curve = Native->ChannelCurves[Channel];
					for (int32 Index = 0; Index < Stops; ++Index)
					{
						const float Time = static_cast<float>(Index) / (Stops - 1);
						const FKeyHandle Key = Curve.AddKey(Time, Values[Index * 4 + Channel]);
						Curve.SetKeyInterpMode(Key, RCIM_Linear);
					}
				}
			}
			else { Native->ChannelConstantsAndRanges = Values; }
			Native->UpdateValuesFromDistribution();
			return true;
		}
	};

	struct FSpec
	{
		FDistribution Duration, Rate, Burst, Lifetime, Size, Velocity, Color;
		double BurstTime = 0;
		int32 Mask = -1;
		bool bRate = false, bBurst = false, bVelocity = false, bFirst = false;

		bool Parse(const FJsonObject& Spec, FString& Error)
		{
			double MaskValue = 0;
			if (Spec.Values.Num() != Example()->Values.Num()
				|| !Spec.HasTypedField<EJson::Number>(TEXT("qualityMask")) || !Spec.TryGetNumberField(TEXT("qualityMask"), MaskValue)
				|| !FMath::IsFinite(MaskValue) || MaskValue < -1 || MaskValue > MAX_int32
				|| MaskValue == 0 || static_cast<int32>(MaskValue) != MaskValue
				|| !Spec.HasTypedField<EJson::Number>(TEXT("burstTime")) || !Spec.TryGetNumberField(TEXT("burstTime"), BurstTime)
				|| !Spec.HasTypedField<EJson::Boolean>(TEXT("rateEnabled")) || !Spec.TryGetBoolField(TEXT("rateEnabled"), bRate)
				|| !Spec.HasTypedField<EJson::Boolean>(TEXT("burstEnabled")) || !Spec.TryGetBoolField(TEXT("burstEnabled"), bBurst)
				|| !Spec.HasTypedField<EJson::Boolean>(TEXT("velocityEnabled")) || !Spec.TryGetBoolField(TEXT("velocityEnabled"), bVelocity)
				|| !Spec.HasTypedField<EJson::Boolean>(TEXT("statelessFirst")) || !Spec.TryGetBoolField(TEXT("statelessFirst"), bFirst)
				|| (!bRate && !bBurst))
			{
				return Refuse(Error, TEXT("Expected the complete spark spec with a valid quality mask and at least one enabled spawn."));
			}
			Mask = static_cast<int32>(MaskValue);
			if (!Duration.Parse(Spec, TEXT("duration"), 1, 0.1, 60, Error)
				|| !Rate.Parse(Spec, TEXT("rate"), 1, 0.1, 512, Error)
				|| !Burst.Parse(Spec, TEXT("burst"), 1, 1, 512, Error, true)
				|| !Lifetime.Parse(Spec, TEXT("lifetime"), 1, 0.01, 5, Error)
				|| !Size.Parse(Spec, TEXT("size"), 2, 0.01, 100, Error)
				|| !Velocity.Parse(Spec, TEXT("velocity"), 3, -500, 500, Error)
				|| !Color.Parse(Spec, TEXT("color"), 4, 0, 16, Error))
			{
				return false;
			}
			if (!FMath::IsFinite(BurstTime) || BurstTime < 0 || static_cast<float>(BurstTime) >= Duration.Values[0])
			{
				return Refuse(Error, TEXT("burstTime must be inside the shortest loop."));
			}
			return true;
		}
	};

	static bool PopulateSpawn(UObject& Emitter, const FSpec& Spec, FString& Error)
	{
		const FArrayProperty* Array = FindFProperty<FArrayProperty>(Emitter.GetClass(), TEXT("SpawnInfos"));
		const FStructProperty* Element = Array ? CastField<FStructProperty>(Array->Inner) : nullptr;
		if (!Element || Element->Struct->GetName() != TEXT("NiagaraStatelessSpawnInfo"))
		{
			return Refuse(Error, TEXT("Unexpected SpawnInfos element type."));
		}
		const UStruct* Type = Element->Struct;
		const FEnumProperty* Kind = FindFProperty<FEnumProperty>(Type, TEXT("Type"));
		const FFloatProperty* Time = FindFProperty<FFloatProperty>(Type, TEXT("SpawnTime"));
		const FBoolProperty* Enabled = FindFProperty<FBoolProperty>(Type, TEXT("bEnabled"));
		const FStructProperty* Amount = FindFProperty<FStructProperty>(Type, TEXT("Amount"));
		const FStructProperty* Id = FindFProperty<FStructProperty>(Type, TEXT("SourceId"));
		if (!Kind || !Time || !Enabled || !Id || Id->Struct != TBaseStructure<FGuid>::Get()
			|| !Amount || Amount->Struct->GetPathName() != TEXT("/Script/Niagara.NiagaraDistributionRangeInt"))
		{
			return Refuse(Error, TEXT("Incompatible spawn fields."));
		}
		const int64 Rate = Kind->GetEnum()->GetValueByNameString(TEXT("Rate"));
		const int64 Burst = Kind->GetEnum()->GetValueByNameString(TEXT("Burst"));
		FScriptArrayHelper Items(Array, Array->ContainerPtrToValuePtr<void>(&Emitter));
		if (Rate == INDEX_NONE || Burst == INDEX_NONE || Items.Num() != 0)
		{
			return Refuse(Error, TEXT("Expected an empty Rate/Burst spawn list."));
		}
		Items.AddValues(2);
		void* First = Items.GetRawPtr(0);
		void* Second = Items.GetRawPtr(1);
		*Id->ContainerPtrToValuePtr<FGuid>(First) = FGuid::NewGuid();
		*Id->ContainerPtrToValuePtr<FGuid>(Second) = FGuid::NewGuid();
		Kind->GetUnderlyingProperty()->SetIntPropertyValue(Kind->ContainerPtrToValuePtr<void>(First), Rate);
		Kind->GetUnderlyingProperty()->SetIntPropertyValue(Kind->ContainerPtrToValuePtr<void>(Second), Burst);
		Enabled->SetPropertyValue_InContainer(First, Spec.bRate);
		Enabled->SetPropertyValue_InContainer(Second, Spec.bBurst);
		Time->SetPropertyValue_InContainer(Second, static_cast<float>(Spec.BurstTime));
		auto* Count = Amount->ContainerPtrToValuePtr<FNiagaraDistributionRangeInt>(Second);
		Count->Mode = Spec.Burst.Mode;
		Count->Min = static_cast<int32>(Spec.Burst.Values[0]);
		Count->Max = static_cast<int32>(Spec.Burst.Values.Last());
		return Spec.Rate.Apply(Type, First, TEXT("Rate"), TEXT("NiagaraDistributionRangeFloat"), Error);
	}

	static bool PopulateModules(UObject& Emitter, const FSpec& Spec, FString& Error)
	{
		FObjectProperty* Template = FindFProperty<FObjectProperty>(Emitter.GetClass(), TEXT("EmitterTemplate"));
		UClass* Default = FindObject<UClass>(nullptr, DefaultTemplate);
		if (!Default || !Template || !Default->IsChildOf(Template->PropertyClass))
		{
			return Refuse(Error, TEXT("Default template unavailable."));
		}
		// Let Niagara instantiate the engine's ordered module list, including its required solver.
		Template->SetObjectPropertyValue_InContainer(&Emitter, Default->GetDefaultObject());
		FPropertyChangedEvent Event(Template, EPropertyChangeType::ValueSet);
		Emitter.PostEditChangeProperty(Event);
		const FArrayProperty* Array = FindFProperty<FArrayProperty>(Emitter.GetClass(), TEXT("Modules"));
		const FObjectProperty* Object = Array ? CastField<FObjectProperty>(Array->Inner) : nullptr;
		if (!Object) { return Refuse(Error, TEXT("Unexpected template module type.")); }
		FScriptArrayHelper Modules(Array, Array->ContainerPtrToValuePtr<void>(&Emitter));
		UObject* Init = nullptr;
		UObject* Velocity = nullptr;
		bool bSolved = false;
		for (int32 Index = 0; Index < Modules.Num(); ++Index)
		{
			UObject* Module = Object->GetObjectPropertyValue(Modules.GetRawPtr(Index));
			if (!Module) { return Refuse(Error, TEXT("Missing template module.")); }
			const FBoolProperty* Enabled = FindFProperty<FBoolProperty>(Module->GetClass(), TEXT("bModuleEnabled"));
			if (!Enabled) { return Refuse(Error, TEXT("Missing module enable switch.")); }
			const FString Name = Module->GetClass()->GetName();
			if (Name == TEXT("NiagaraStatelessModule_InitializeParticle") && !Init && Enabled->GetPropertyValue_InContainer(Module))
			{
				Init = Module;
			}
			else if (Name == TEXT("NiagaraStatelessModule_AddVelocity") && Init && !Velocity)
			{
				Velocity = Module;
				Enabled->SetPropertyValue_InContainer(Module, Spec.bVelocity);
			}
			else if (Name == TEXT("NiagaraStatelessModule_SolveVelocitiesAndForces") && Velocity && !bSolved
				&& Enabled->GetPropertyValue_InContainer(Module))
			{
				bSolved = true;
			}
			else if (Enabled->GetPropertyValue_InContainer(Module))
			{
				return Refuse(Error, TEXT("Unexpected active or out-of-order module: ") + Name);
			}
		}
		if (!Init || !Velocity || !bSolved) { return Refuse(Error, TEXT("No initializer, velocity or solver in the default template.")); }
		return Spec.Lifetime.Apply(Init->GetClass(), Init, TEXT("LifetimeDistribution"), TEXT("NiagaraDistributionRangeFloat"), Error)
			&& Spec.Size.Apply(Init->GetClass(), Init, TEXT("SpriteSizeDistribution"), TEXT("NiagaraDistributionRangeVector2"), Error)
			&& Spec.Color.Apply(Init->GetClass(), Init, TEXT("ColorDistribution"), TEXT("NiagaraDistributionColor"), Error)
			&& Spec.Velocity.Apply(Velocity->GetClass(), Velocity, TEXT("LinearVelocityDistribution"), TEXT("NiagaraDistributionRangeVector3"), Error);
	}

	static bool Attach(UNiagaraSystem& System, FNiagaraEmitterHandle& Handle, const FSpec& Spec, FString& Error)
	{
		UClass* Class = FindObject<UClass>(nullptr, TEXT("/Script/Niagara.NiagaraStatelessEmitter"));
		const UScriptStruct* HandleType = FindObject<UScriptStruct>(nullptr, TEXT("/Script/Niagara.NiagaraEmitterHandle"));
		const FObjectProperty* Slot = HandleType ? FindFProperty<FObjectProperty>(HandleType, TEXT("StatelessEmitter")) : nullptr;
		if (!Class || !Class->IsChildOf(UNiagaraEmitterBase::StaticClass()) || !Slot || Slot->PropertyClass != Class
			|| Slot->GetObjectPropertyValue_InContainer(&Handle) || Handle.GetEmitterMode() != ENiagaraEmitterMode::Standard)
		{
			return Refuse(Error, TEXT("Invalid lightweight handle slot."));
		}
		const FStructProperty* State = FindFProperty<FStructProperty>(Class, TEXT("EmitterState"));
		const FStructProperty* Platforms = FindFProperty<FStructProperty>(Class, TEXT("Platforms"));
		const FIntProperty* Mask = Platforms ? FindFProperty<FIntProperty>(Platforms->Struct, TEXT("QualityLevelMask")) : nullptr;
		const FBoolProperty* Deterministic = FindFProperty<FBoolProperty>(Class, TEXT("bDeterministic"));
		const FArrayProperty* Renderers = FindFProperty<FArrayProperty>(Class, TEXT("RendererProperties"));
		const FObjectProperty* Renderer = Renderers ? CastField<FObjectProperty>(Renderers->Inner) : nullptr;
		if (!State || !Mask || !Deterministic || !Renderer || !UNiagaraSpriteRendererProperties::StaticClass()->IsChildOf(Renderer->PropertyClass))
		{
			return Refuse(Error, TEXT("Missing state, platform mask or sprite renderer support."));
		}
		UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, SpritePath, nullptr, LOAD_NoWarn | LOAD_NoRedirects);
		if (!Material || Material->GetPathName() != SpritePath) { return Refuse(Error, TEXT("Missing Niagara default sprite material.")); }

		// SetEmitterMode starts compilation immediately. Prepare the entire subobject first, off the handle.
		TStrongObjectPtr<UNiagaraEmitterBase> Emitter(NewObject<UNiagaraEmitterBase>(&System, Class, NAME_None, RF_Transactional));
		Emitter->SetUniqueEmitterName(Handle.GetName().ToString());
		Deterministic->SetPropertyValue_InContainer(Emitter.Get(), true);
		Mask->SetPropertyValue_InContainer(Platforms->ContainerPtrToValuePtr<void>(Emitter.Get()), Spec.Mask);
		if (!Spec.Duration.Apply(State->Struct, State->ContainerPtrToValuePtr<void>(Emitter.Get()), TEXT("LoopDuration"),
				TEXT("NiagaraDistributionRangeFloat"), Error)
			|| !PopulateSpawn(*Emitter.Get(), Spec, Error) || !PopulateModules(*Emitter.Get(), Spec, Error))
		{
			return false;
		}
		FScriptArrayHelper Items(Renderers, Renderers->ContainerPtrToValuePtr<void>(Emitter.Get()));
		if (Items.Num()) { return Refuse(Error, TEXT("Unexpected default renderer.")); }
		auto* Sprite = NewObject<UNiagaraSpriteRendererProperties>(Emitter.Get(), NAME_None, RF_Transactional);
		Sprite->Material = Material;
		Renderer->SetObjectPropertyValue(Items.GetRawPtr(Items.AddValue()), Sprite);
		Slot->SetObjectPropertyValue_InContainer(&Handle, Emitter.Get());
		Handle.SetEmitterMode(System, ENiagaraEmitterMode::Stateless);
		if (Handle.GetEmitterMode() != ENiagaraEmitterMode::Stateless || Handle.GetEmitterBase() != Emitter.Get())
		{
			return Refuse(Error, TEXT("Lightweight mode was not installed."));
		}
		return true;
	}

	static UNiagaraSystem* BuildTransient(const FSpec& Spec, FString& Error)
	{
		const FString Standard = TEXT(
			"Emitter Core { Settings = { SimTarget = CPU; Determinism = true; RandomSeed = 7; } "
			"EmitterUpdate = { EmitterState(LifeCycleMode = Self, LoopBehavior = Infinite, LoopDuration = 1.5); "
			"SpawnBurst_Instantaneous(SpawnCount = 3, SpawnTime = 0.0); } "
			"ParticleSpawn = { Spawn/Initialization/V2/InitializeParticle(LifetimeMode = DirectSet, Lifetime = 1.0, "
			"SpriteSizeMode = Uniform, UniformSpriteSize = 8.0); SystemLocation(); } "
			"ParticleUpdate = { ParticleState(); } SpriteRenderer Glow { FacingMode = FaceCamera; } } ");
		const FString Slot = TEXT("Emitter Sparks {} ");
		const FString Properties = Spec.Color.Mode == ENiagaraDistributionMode::Binding
			? TEXT("Properties = { Color SparkTint = (1.0, 0.5, 0.125, 1.0); } ") : TEXT("");
		const FString Source = FString(TEXT("System(Name=\"NS_S08\", Root=\"Game\") { ")) + Properties
			+ (Spec.bFirst ? Slot + Standard : Standard + Slot) + TEXT("}");
		FDocument Document;
		FDiagnosticSink Diagnostics;
		if (!FParser::ParseText(Source, TEXT("NS_S08.dfs"), Document, Diagnostics))
		{
			Error = Diagnostics.FormatAll();
			return nullptr;
		}
		FGenerateOptions Options;
		Options.bSave = false;
		Options.bTemplatePreview = true;
		const FGenerateResult Built = FGenerator::Generate(Document, Options, Diagnostics);
		if (!Built.bSucceeded || !Built.System || Diagnostics.HasErrors())
		{
			Error = Diagnostics.FormatAll();
			return nullptr;
		}
		TStrongObjectPtr<UNiagaraSystem> System(Built.System);
		TArray<FNiagaraEmitterHandle>& Handles = System->GetEmitterHandles();
		const int32 Index = Spec.bFirst ? 0 : 1;
		if (System->GetOutermost() != GetTransientPackage() || Handles.Num() != 2
			|| Handles[Index].GetName() != TEXT("Sparks") || Handles[1 - Index].GetName() != TEXT("Core"))
		{
			Refuse(Error, TEXT("Unexpected system or emitter order during transient generation."));
			return nullptr;
		}
		if (Spec.Color.Mode == ENiagaraDistributionMode::Binding)
		{
			const FNiagaraVariableBase Tint(FNiagaraTypeDefinition::GetColorDef(), FName(TEXT("User.SparkTint")));
			if (!System->GetExposedParameters().FindParameterOffset(Tint))
			{
				Refuse(Error, TEXT("Could not resolve the User.SparkTint color parameter."));
				return nullptr;
			}
		}
		if (!Attach(*System.Get(), Handles[Index], Spec, Error)) { return nullptr; }
		FCompileStateInfo State;
		TArray<FString> Errors;
		FNiagaraAdapter::RequestCompileAsync(System.Get(), true);
		if (!FNiagaraAdapter::WaitAndCollect(System.Get(), false, State, Errors))
		{
			Error = TEXT("Mixed system compile failed: ") + State.StatusName + TEXT(" ") + FString::Join(Errors, TEXT(" | "));
			return nullptr;
		}
		return System.Get();
	}

	bool TargetAvailable(const FString& Target, FString& Error)
	{
		const FString Prefix = TEXT("/Game/DreamFXStateless/NS_");
		if (!Target.StartsWith(Prefix, ESearchCase::CaseSensitive) || Target.Len() <= Prefix.Len()
			|| Target.Len() > Prefix.Len() + 64 || !FPackageName::IsValidLongPackageName(Target))
		{
			return Refuse(Error, TEXT("Specify a new /Game/DreamFXStateless/NS_<name> target package."));
		}
		for (const TCHAR C : Target.Mid(Prefix.Len()))
		{
			if (C != TEXT('_') && !FChar::IsAlnum(C)) { return Refuse(Error, TEXT("Invalid target name.")); }
		}
		if (FindPackage(nullptr, *Target) || FPackageName::DoesPackageExist(Target))
		{
			return Refuse(Error, TEXT("Target package already exists. Refusing replacement."));
		}
		return true;
	}
#endif

	void CreationSchema(const FSpecObject& Result)
	{
#if DREAMFX_STATELESS_CREATE
		Result->SetBoolField(TEXT("create"), HasShape());
		Result->SetObjectField(TEXT("example"), Example());
		Result->SetStringField(TEXT("material"), SpritePath);
		FSpecObject Modes = MakeShared<FJsonObject>();
		for (const TCHAR* Field : { TEXT("rate"), TEXT("burst"), TEXT("duration"), TEXT("lifetime"),
			TEXT("size"), TEXT("velocity"), TEXT("color") })
		{
			const FString Key = Field;
			TArray<TSharedPtr<FJsonValue>> Allowed;
			auto Add = [&](const TCHAR* Name) { Allowed.Add(MakeShared<FJsonValueString>(Name)); };
			if (Key != TEXT("velocity")) { Add(TEXT("UniformConstant")); Add(TEXT("UniformRange")); }
			if (Key == TEXT("size") || Key == TEXT("velocity") || Key == TEXT("color"))
			{
				Add(TEXT("NonUniformConstant"));
				Add(TEXT("NonUniformRange"));
			}
			if (Key == TEXT("color")) { Add(TEXT("ColorGradient")); Add(TEXT("Binding")); }
			Modes->SetArrayField(Key, Allowed);
		}
		Result->SetObjectField(TEXT("distributionModes"), Modes);
#else
		Result->SetBoolField(TEXT("create"), false);
#endif
	}

	bool Create(const FSpecObject& Request, const FSpecObject& Result, bool bSave,
		TFunctionRef<bool()> SourceUnchanged, FString& Error)
	{
		Result->SetBoolField(TEXT("saved"), false);
#if DREAMFX_STATELESS_CREATE
		if (!HasShape()) { return Refuse(Error, TEXT("The installed Niagara template or emitter shape is unavailable.")); }
		const TSharedPtr<FJsonObject>* Object = nullptr;
		if (Request->HasField(TEXT("asset")) || !Request->TryGetObjectField(TEXT("spec"), Object))
		{
			return Refuse(Error, TEXT("Supply a complete spec. Existing assets cannot be used as creation inputs."));
		}
		FSpec Spec;
		if (!Spec.Parse(**Object, Error)) { return false; }
		FString Target;
		Request->TryGetStringField(TEXT("target"), Target);
		if (bSave && !TargetAvailable(Target, Error)) { return false; }
		TStrongObjectPtr<UNiagaraSystem> Preview(BuildTransient(Spec, Error));
		if (!Preview || !SourceUnchanged()) { return false; }
		if (!bSave)
		{
			DescribeSystem(*Preview.Get(), Result);
			return true;
		}

		FString Dependencies;
		if (!SampleDependencies(*Preview.Get(), Dependencies, Error)) { return false; }
		auto Recheck = [&](UNiagaraSystem& System)
		{
			FString Current;
			if (!SampleDependencies(System, Current, Error)) { return false; }
			return Current == Dependencies || Refuse(Error, TEXT("Sample dependencies changed during compilation."));
		};
		// Awaiting Niagara compilation can pump editor work. Recheck both memory and disk before
		// allocating the only named package. No existing asset enters this path, even as a template.
		if (!TargetAvailable(Target, Error)) { return false; }
		UPackage* Package = CreatePackage(*Target);
		if (!Package) { return Refuse(Error, TEXT("Could not allocate the new package.")); }
		const FString Name = FPackageName::GetLongPackageAssetName(Target);
		TStrongObjectPtr<UNiagaraSystem> Copy(DuplicateObject<UNiagaraSystem>(Preview.Get(), Package, *Name));
		if (!Copy) { return Refuse(Error, TEXT("Could not duplicate the validated system.")); }
		Copy->ClearFlags(RF_Transient);
		Copy->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
		FCompileStateInfo State;
		TArray<FString> Errors;
		FNiagaraAdapter::RequestCompileAsync(Copy.Get(), true);
		if (!FNiagaraAdapter::WaitAndCollect(Copy.Get(), false, State, Errors)
			|| !StampSample(*Copy.Get(), Object->ToSharedRef(), Error) || !SourceUnchanged() || !Recheck(*Copy.Get())
			|| FPackageName::DoesPackageExist(Target) || !FNiagaraAdapter::SaveSystem(Copy.Get(), Errors))
		{
			Copy->ClearFlags(RF_Public | RF_Standalone);
			Copy->SetFlags(RF_Transient);
			Package->SetDirtyFlag(false);
			if (!Error.IsEmpty()) { return false; }
			Error = TEXT("New package compilation, collision check or save failed: ") + State.StatusName
				+ TEXT(" ") + FString::Join(Errors, TEXT(" | "));
			return false;
		}
		FAssetRegistryModule::AssetCreated(Copy.Get());
		Result->SetStringField(TEXT("asset"), Copy->GetPathName());
		Result->SetBoolField(TEXT("saved"), true);
		DescribeSystem(*Copy.Get(), Result);
		return true;
#else
		return Refuse(Error, TEXT("Lightweight creation requires the supported UE 5.8 Niagara backend."));
#endif
	}
}
