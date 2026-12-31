#include "Misc/AutomationTest.h"
#include "Native/DreamFXStatelessCreate.h"

#if WITH_AUTOMATION_TESTS && DREAMFX_STATELESS_CREATE

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Tests/DreamFXStatelessFixture.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "DynamicRHI.h"
#include "DreamFXParser.h"
#include "Generation/DreamFXGenerator.h"
#include "Engine/World.h"
#include "FXSystem.h"
#include "Misc/App.h"
#include "NiagaraComponent.h"
#include "NiagaraEmitterInstance.h"
#include "NiagaraSystemInstanceController.h"
#include "PreviewScene.h"
#include "Materials/MaterialInterface.h"
#include "Misc/PackageName.h"
#include "Native/DreamFXStateless.h"
#include "NiagaraEmitterBase.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystem.h"
#include "Stateless/NiagaraStatelessDistribution.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace UE::DreamFX::Editor::StatelessTests
{
	static bool PlayBurst(FAutomationTestBase& Test, UNiagaraSystem& System)
	{
		FPreviewScene Scene(FPreviewScene::ConstructionValues().SetTransactional(false));
		UWorld* World = Scene.GetWorld();
		if (!Test.TestTrue(TEXT("private preview world"), World && World->Scene)) { return false; }
		if (!World->FXSystem)
		{
			World->FXSystem = FFXSystemInterface::Create(World->GetFeatureLevel(), World->Scene);
		}
		UNiagaraComponent* Component = NewObject<UNiagaraComponent>(World);
		Component->SetAutoActivate(false);
		Component->SetForceSolo(true);
		Component->SetAllowScalability(false);
		Component->SetAsset(&System);
		Scene.AddComponent(Component, FTransform::Identity);
		Component->Activate(true);
		if (!Test.TestTrue(TEXT("mixed system activated"), Component->IsActive())) { return false; }
		auto Count = [&](int32 Steps, int32 Expected)
		{
			Component->AdvanceSimulation(Steps, 1.f / 60.f);
			const auto Controller = Component->GetSystemInstanceController();
			if (!Test.TestTrue(TEXT("solo simulation"), Controller && Controller->IsValid() && Controller->IsSolo())) { return false; }
			Controller->WaitForConcurrentTickAndFinalize();
			const FNiagaraSystemInstance* Instance = Controller->IsValid() && Controller->IsSolo() ? Controller->GetSoloSystemInstance() : nullptr;
			if (!Test.TestNotNull(TEXT("solo instance"), Instance)) { return false; }
			int32 Sparks = INDEX_NONE;
			int32 Core = INDEX_NONE;
			for (const FNiagaraEmitterInstanceRef& Emitter : Instance->GetEmitters())
			{
				const FName Name = Emitter->GetEmitterHandle().GetName();
				if (Name == TEXT("Sparks")) { Sparks = Emitter->GetNumParticles(); }
				if (Name == TEXT("Core")) { Core = Emitter->GetNumParticles(); }
			}
			Test.AddInfo(FString::Printf(TEXT("S08 age %.3f: Sparks %d, Core %d"), Instance->GetAge(), Sparks, Core));
			if (Expected > 0) { Test.TestEqual(TEXT("standard burst plays"), Core, 3); }
			return Test.TestEqual(TEXT("lightweight active particle count"), Sparks, Expected);
		};
		// One burst of eight at 0.125 s. Shortest lifetime 0.35 s, longest 0.7 s.
		// With rate disabled and a 1.5 s loop none should remain at 1.0 s.
		return Count(15, 8) && Count(45, 0);
	}

	template<typename T>
	static const T* Read(const UStruct* Type, const void* Owner, const TCHAR* Field, const TCHAR* Expected)
	{
		const FStructProperty* Property = FindFProperty<FStructProperty>(Type, Field);
		if (!Property || Property->Struct->GetName() != Expected || Property->Struct->GetStructureSize() != static_cast<int32>(sizeof(T)))
		{
			return nullptr;
		}
		return Property->ContainerPtrToValuePtr<T>(Owner);
	}

	// Read runtime Min/Max and the color values directly. Comparing only the editor channels or
	// re-exported text would miss a failure to refresh Niagara's runtime distribution storage.
	static bool Check(FAutomationTestBase& Test, UNiagaraSystem& System, const FString& Variant)
	{
		const auto& Handles = System.GetEmitterHandles();
		if (!Test.TestEqual(TEXT("emitter count"), Handles.Num(), 2)) { return false; }
		Test.TestTrue(TEXT("Sparks first"), Handles[0].GetName() == TEXT("Sparks") && Handles[0].GetEmitterMode() == ENiagaraEmitterMode::Stateless);
		Test.TestTrue(TEXT("Core second"), Handles[1].GetName() == TEXT("Core") && Handles[1].GetEmitterMode() == ENiagaraEmitterMode::Standard);
		const UObject* Emitter = Handles[0].GetEmitterBase();
		if (!Test.TestTrue(TEXT("owned lightweight instance"), Emitter && Emitter->GetOuter() == &System)) { return false; }
		const UClass* Class = Emitter->GetClass();
		const FStructProperty* State = FindFProperty<FStructProperty>(Class, TEXT("EmitterState"));
		const FStructProperty* Platforms = FindFProperty<FStructProperty>(Class, TEXT("Platforms"));
		const FIntProperty* Mask = Platforms ? FindFProperty<FIntProperty>(Platforms->Struct, TEXT("QualityLevelMask")) : nullptr;
		const FArrayProperty* Spawns = FindFProperty<FArrayProperty>(Class, TEXT("SpawnInfos"));
		const FStructProperty* Element = Spawns ? CastField<FStructProperty>(Spawns->Inner) : nullptr;
		if (!Test.TestTrue(TEXT("native state, platform, spawn fields"), State && Mask && Element)) { return false; }
		Test.TestEqual(TEXT("quality mask"), Mask->GetPropertyValue_InContainer(Platforms->ContainerPtrToValuePtr<void>(Emitter)), 31);
		const auto* Duration = Read<FNiagaraDistributionRangeFloat>(State->Struct, State->ContainerPtrToValuePtr<void>(Emitter),
			TEXT("LoopDuration"), TEXT("NiagaraDistributionRangeFloat"));
		Test.TestTrue(TEXT("fixed loop duration"), Duration && Duration->IsConstant() && Duration->Min == 1.5f && Duration->Max == 1.5f);
		FScriptArrayHelper SpawnList(Spawns, Spawns->ContainerPtrToValuePtr<void>(Emitter));
		if (!Test.TestEqual(TEXT("both spawn records"), SpawnList.Num(), 2)) { return false; }
		const auto* Rate = Read<FNiagaraDistributionRangeFloat>(Element->Struct, SpawnList.GetRawPtr(0), TEXT("Rate"), TEXT("NiagaraDistributionRangeFloat"));
		const auto* Burst = Read<FNiagaraDistributionRangeInt>(Element->Struct, SpawnList.GetRawPtr(1), TEXT("Amount"), TEXT("NiagaraDistributionRangeInt"));
		const FBoolProperty* Enabled = FindFProperty<FBoolProperty>(Element->Struct, TEXT("bEnabled"));
		const FFloatProperty* Time = FindFProperty<FFloatProperty>(Element->Struct, TEXT("SpawnTime"));
		Test.TestTrue(TEXT("disabled rate keeps range"), Rate && Rate->IsRange() && Rate->Min == 12 && Rate->Max == 20
			&& Enabled && !Enabled->GetPropertyValue_InContainer(SpawnList.GetRawPtr(0)));
		Test.TestTrue(TEXT("burst amount and time"), Burst && Burst->IsConstant() && Burst->Min == 8 && Burst->Max == 8
			&& Enabled && Enabled->GetPropertyValue_InContainer(SpawnList.GetRawPtr(1))
			&& Time && Time->GetPropertyValue_InContainer(SpawnList.GetRawPtr(1)) == 0.125f);

		auto Objects = [&](const TCHAR* Name)
		{
			TArray<UObject*> Found;
			const FArrayProperty* Array = FindFProperty<FArrayProperty>(Class, Name);
			const FObjectProperty* Inner = Array ? CastField<FObjectProperty>(Array->Inner) : nullptr;
			if (Inner)
			{
				FScriptArrayHelper Items(Array, Array->ContainerPtrToValuePtr<void>(Emitter));
				for (int32 I = 0; I < Items.Num(); ++I)
				{
					UObject* Item = Inner->GetObjectPropertyValue(Items.GetRawPtr(I));
					if (Test.TestTrue(TEXT("owned subobject"), Item && Item->GetOuter() == Emitter)) { Found.Add(Item); }
				}
			}
			return Found;
		};
		const TArray<UObject*> Modules = Objects(TEXT("Modules"));
		const TArray<UObject*> Sprites = Objects(TEXT("RendererProperties"));
		const auto* Sprite = Sprites.Num() == 1 ? Cast<UNiagaraSpriteRendererProperties>(Sprites[0]) : nullptr;
		Test.TestTrue(TEXT("Niagara sprite material"), Sprite && Sprite->Material
			&& Sprite->Material->GetPathName() == TEXT("/Niagara/DefaultAssets/DefaultSpriteMaterial.DefaultSpriteMaterial"));
		int32 Initializer = INDEX_NONE, Velocity = INDEX_NONE;
		for (int32 I = 0; I < Modules.Num(); ++I)
		{
			const FString Name = Modules[I]->GetClass()->GetName();
			if (Name == TEXT("NiagaraStatelessModule_InitializeParticle")) { Initializer = I; }
			if (Name == TEXT("NiagaraStatelessModule_AddVelocity")) { Velocity = I; }
		}
		if (!Test.TestTrue(TEXT("template order"), Initializer != INDEX_NONE && Velocity > Initializer)) { return false; }
		const UObject* Init = Modules[Initializer];
		const UObject* Add = Modules[Velocity];
		const auto* Lifetime = Read<FNiagaraDistributionRangeFloat>(Init->GetClass(), Init, TEXT("LifetimeDistribution"), TEXT("NiagaraDistributionRangeFloat"));
		const auto* Size = Read<FNiagaraDistributionRangeVector2>(Init->GetClass(), Init, TEXT("SpriteSizeDistribution"), TEXT("NiagaraDistributionRangeVector2"));
		const auto* Color = Read<FNiagaraDistributionColor>(Init->GetClass(), Init, TEXT("ColorDistribution"), TEXT("NiagaraDistributionColor"));
		const auto* Speed = Read<FNiagaraDistributionRangeVector3>(Add->GetClass(), Add, TEXT("LinearVelocityDistribution"), TEXT("NiagaraDistributionRangeVector3"));
		const auto* Active = FindFProperty<FBoolProperty>(Add->GetClass(), TEXT("bModuleEnabled"));
		Test.TestTrue(TEXT("lifetime range"), Lifetime && Lifetime->IsRange() && Lifetime->Min == 0.35f && Lifetime->Max == 0.7f);
		Test.TestTrue(TEXT("uniform sprite size"), Size && Size->Mode == ENiagaraDistributionMode::UniformRange
			&& Size->Min == FVector2f(2, 2) && Size->Max == FVector2f(5, 5));
		if (Variant == TEXT("Gradient"))
		{
			Test.TestTrue(TEXT("random initial gradient with preserved curve keys"), Color && Color->IsGradient()
				&& Color->LookupValueMode == static_cast<uint8>(ENiagaraDistributionInitialLookupValueMode::Random)
				&& Color->ChannelCurves.Num() == 4 && Color->ChannelCurves[1].GetNumKeys() == 3
				&& Color->ChannelCurves[1].Eval(0.5f) == 0.75f && Color->Values.Num() >= 3
				&& Color->Values[0].Equals(FLinearColor(1, 0, 0, 1)) && Color->Values.Last().Equals(FLinearColor(0, 0, 1, 1)));
		}
		else if (Variant == TEXT("Binding"))
		{
			const FNiagaraVariableBase Tint(FNiagaraTypeDefinition::GetColorDef(), FName(TEXT("User.SparkTint")));
			Test.TestTrue(TEXT("local user color resolves"), Color && Color->IsBinding()
				&& Color->ParameterBinding == Tint && System.GetExposedParameters().FindParameterOffset(Tint));
		}
		else
		{
			Test.TestTrue(TEXT("color runtime values"), Color && Color->Mode == ENiagaraDistributionMode::NonUniformConstant
				&& Color->Values.Num() == 2 && Color->Values[0] == FLinearColor(1, 0.5f, 0.125f, 1) && Color->Values[0] == Color->Values[1]);
		}
		Test.TestTrue(TEXT("velocity range and enabled state"), Speed && Speed->Mode == ENiagaraDistributionMode::NonUniformRange
			&& Speed->Min == FVector3f(-65, -65, 40) && Speed->Max == FVector3f(65, 65, 120)
			&& Active && Active->GetPropertyValue_InContainer(Add));
		return true;
	}
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FDreamFXStatelessReloadTest,
	"DreamFX.Native.Stateless.MixedReload",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

void FDreamFXStatelessReloadTest::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	Names = { TEXT("Constant"), TEXT("Gradient"), TEXT("Binding") };
	Commands = Names;
}

bool FDreamFXStatelessReloadTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const auto Request = MakeShared<FJsonObject>();
	const auto Schema = MakeShared<FJsonObject>();
	FString Error;
	Request->SetStringField(TEXT("operation"), TEXT("schema"));
	if (!RunStatelessAction(Request, Schema, Error)) { AddError(Error); return false; }
	const auto Spec = Schema->GetObjectField(TEXT("example"));
	Spec->SetBoolField(TEXT("rateEnabled"), false);
	Spec->SetBoolField(TEXT("statelessFirst"), true);
	Spec->SetNumberField(TEXT("qualityMask"), 31);
	const auto Color = Spec->GetObjectField(TEXT("color"));
	if (Parameters == TEXT("Gradient"))
	{
		Color->SetStringField(TEXT("mode"), TEXT("ColorGradient"));
		TArray<TSharedPtr<FJsonValue>> Stops;
		for (double Value : { 1., 0., 0., 1., 0., 0.75, 0., 1., 0., 0., 1., 1. })
		{
			Stops.Add(MakeShared<FJsonValueNumber>(Value));
		}
		Color->SetArrayField(TEXT("values"), Stops);
	}
	else if (Parameters == TEXT("Binding"))
	{
		Color->SetStringField(TEXT("mode"), TEXT("Binding"));
		Color->RemoveField(TEXT("values"));
		Color->SetStringField(TEXT("parameter"), TEXT("User.SparkTint"));
	}
	StatelessTests::FSampleFixture Fixture(*this, TEXT("NS_Automation_"));
	const FString& Path = Fixture.Path;
	const FString& Target = Fixture.Target;
	Request->SetStringField(TEXT("operation"), TEXT("create"));
	Request->SetStringField(TEXT("target"), Target);
	Request->SetObjectField(TEXT("spec"), Spec);
	const auto Result = MakeShared<FJsonObject>();
	if (!RunStatelessAction(Request, Result, Error)) { AddError(Error); return false; }
	if (!TestEqual(TEXT("exact target"), Result->GetStringField(TEXT("asset")), Path)) { return false; }
	if (!Fixture.Record()) { return false; }
	UNiagaraSystem* Before = FindObject<UNiagaraSystem>(nullptr, *Path);
	if (!TestNotNull(TEXT("created system"), Before) || !StatelessTests::Check(*this, *Before, Parameters)) { return false; }
	TestFalse(TEXT("reject existing asset"), RunStatelessAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("collision explained"), Error.Contains(TEXT("already exists")));
	if (!Fixture.Unload()) { return false; }
	TestFalse(TEXT("reject package on disk"), RunStatelessAction(Request, MakeShared<FJsonObject>(), Error));
	TestNull(TEXT("collision never loads target"), FindObject<UNiagaraSystem>(nullptr, *Path));
	const auto Inspect = MakeShared<FJsonObject>();
	Inspect->SetStringField(TEXT("operation"), TEXT("inspect"));
	Inspect->SetStringField(TEXT("asset"), Path);
	const auto Read = MakeShared<FJsonObject>();
	if (!RunStatelessAction(Inspect, Read, Error)) { AddError(Error); return false; }
	UNiagaraSystem* After = FindObject<UNiagaraSystem>(nullptr, *Path);
	if (!TestNotNull(TEXT("cold reload"), After) || !Fixture.TrackReload(After)) { return false; }
	TestFalse(TEXT("read leaves package clean"), After->GetOutermost()->IsDirty());
	if (Parameters == TEXT("Constant"))
	{
		using namespace UE::DreamFX;
		FDocument Doc;
		FDiagnosticSink Sink;
		const FString Source = FString::Printf(
			TEXT("System(Name=\"DreamFXStateless/%s\", Root=\"Game\") { Emitter Replacement {} }"), *Fixture.Name);
		if (!FParser::ParseText(Source, TEXT("MixedCollision.dfs"), Doc, Sink)) { AddError(Sink.FormatAll()); return false; }
		for (bool bForce : { false, true })
		{
			Sink.Reset();
			FGenerateOptions Options;
			Options.bForce = bForce;
			Options.bSave = true;
			const FGenerateResult Collision = FGenerator::Generate(Doc, Options, Sink);
			if (!TestFalse(TEXT("normal source cannot take over a mixed asset"), Collision.bSucceeded)) { return false; }
			TestTrue(TEXT("refusal identifies the incompatible mode"), Sink.FormatAll().Contains(TEXT("DFX8017")));
			TestNull(TEXT("no mutable target exposed"), Collision.System);
			TestFalse(TEXT("no dirty package on refusal"), After->GetOutermost()->IsDirty());
			TestEqual(TEXT("both emitters kept"), After->GetEmitterHandles().Num(), 2);
		}
	}
	TArray<FString> Errors;
	FCompileStateInfo State;
	if (!FNiagaraAdapter::CompileAndWait(After, false, State, Errors))
	{
		AddError(State.StatusName + TEXT(" ") + FString::Join(Errors, TEXT(" | ")));
		return false;
	}
	if (!StatelessTests::Check(*this, *After, Parameters)) { return false; }
	if (GUsingNullRHI || !GDynamicRHI || !FApp::CanEverRender())
	{
		AddInfo(TEXT("S08 playback not run. A rendering RHI is required for the particle-count assertions."));
		return true;
	}
	return StatelessTests::PlayBurst(*this, *After);
}

#endif
