#include "Native/DreamFXChannelPair.h"

#if DREAMFX_CHANNEL_API_AVAILABLE

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "FXSystem.h"
#include "DynamicRHI.h"
#include "Engine/World.h"
#include "Misc/App.h"
#include "Misc/ScopeExit.h"
#include "NiagaraComponent.h"
#include "NiagaraDataChannelAccessor.h"
#include "NiagaraDataChannelFunctionLibrary.h"
#include "NiagaraDataSet.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemFactoryNew.h"
#include "NiagaraSystemInstance.h"
#include "NiagaraSystemInstanceController.h"
#include "PreviewScene.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::DreamFX::Editor::Channel
{
	static bool PrepareSystem(UNiagaraSystem& System, UNiagaraScript& Consumer, FString& Error)
	{
		UNiagaraSystemFactoryNew::InitializeSystem(&System, true);
		System.SetTrimAttributesOnCook(false);
		auto* State = LoadObject<UNiagaraScript>(nullptr, TEXT("/Niagara/Modules/Emitter/EmitterState.EmitterState"));
		auto* Burst = LoadObject<UNiagaraScript>(nullptr, TEXT("/Niagara/Modules/Emitter/SpawnBurst_Instantaneous.SpawnBurst_Instantaneous"));
		if (!State || !Burst)
		{
			Error = TEXT("Consumer execution needs the Niagara EmitterState and SpawnBurst_Instantaneous modules.");
			return false;
		}
		const FName EmitterName(TEXT("ChannelParticle"));
		const auto Emitter = FStackAddress(&System).WithEmitter(EmitterName);
		const auto Update = Emitter.WithScript(TEXT("EmitterUpdateScript"));
		FName Added;
		TArray<FString> Errors;
		// Stack paths require the native name ("Spawn Count" in UE 5.8).
		FModuleSchema Schema;
		if (!FNiagaraAdapter::GetModuleSchema(Burst, Schema, Errors))
		{
			Error = TEXT("Cannot inspect SpawnBurst_Instantaneous. ") + FString::Join(Errors, TEXT(" | "));
			return false;
		}
		TArray<const FInputSchema*> Candidates;
		Schema.FindInputsByIdentifier(TEXT("SpawnCount"), Candidates);
		if (Candidates.Num() != 1 || Candidates[0]->bIsStaticSwitch || Candidates[0]->Type != FNiagaraTypeDefinition::GetIntDef())
		{
			Error = TEXT("SpawnBurst_Instantaneous requires exactly one non-static int input matching SpawnCount.");
			return false;
		}
		const int32 Count = 1;
		const auto One = FInputValue::MakeLiteral(Candidates[0]->Type.GetScriptStruct(), &Count);
		if (!FNiagaraAdapter::AddEmitter(&System, EmitterName, Errors)
			|| !FNiagaraAdapter::AddModule(Update, State, Added, Errors)
			|| !FNiagaraAdapter::AddModule(Update, Burst, Added, Errors)
			|| !FNiagaraAdapter::SetInput(Update.WithModule(Added).WithInput(Candidates[0]->Name), One, Errors)
			|| !FNiagaraAdapter::AddModule(Emitter.WithScript(TEXT("ParticleSpawnScript")), &Consumer, Added, Errors))
		{
			Error = TEXT("Cannot assemble isolated CPU system for ") + Consumer.GetName() + TEXT(". ") + FString::Join(Errors, TEXT(" | "));
			return false;
		}
		FCompileStateInfo Compile;
		if (!FNiagaraAdapter::CompileAndWait(&System, false, Compile, Errors) || Compile.bHasErrors || !System.IsReadyToRun())
		{
			for (const auto& Event : Compile.Events) { Errors.Add(Event.Message); }
			Error = TEXT("CPU consumer system is not ready: ") + Consumer.GetName() + TEXT(". ") + FString::Join(Errors, TEXT(" | "));
			return false;
		}
		return true;
	}

	static const FNiagaraVariableLayoutInfo* Attribute(const FNiagaraDataSet& Set, const FString& Name, const FNiagaraTypeDefinition& Type)
	{
		const auto* Short = Set.GetVariableLayout(FNiagaraVariableBase(Type, FName(*Name)));
		const auto* Qualified = Set.GetVariableLayout(FNiagaraVariableBase(Type, FName(*(TEXT("Particles.") + Name))));
		return Short && Qualified ? nullptr : (Short ? Short : Qualified);
	}

	static bool ReadParticle(const FNiagaraDataSet& Set, const FNiagaraVariable& Expected, FJsonObject& Received)
	{
		const FString Name = Expected.GetName().ToString();
		const auto& Type = Expected.GetType();
		const auto* Layout = Attribute(Set, TEXT("DFX_") + Name, Type);
		const auto* Buffer = Set.GetCurrentData();
		if (!Layout || !Buffer || Buffer->GetNumInstances() != 1) { return false; }
		if (Type == FNiagaraTypeDefinition::GetIntDef() || Type == FNiagaraTypeDefinition::GetBoolDef())
		{
			if (Layout->GetNumInt32Components() != 1) { return false; }
			const int32 Value = *Buffer->GetInstancePtrInt32(Layout->GetInt32ComponentStart(), 0);
			if (Type == FNiagaraTypeDefinition::GetBoolDef())
			{
				Received.SetBoolField(Name, Value != 0);
				return (Value != 0) == Expected.GetValue<FNiagaraBool>().GetValue();
			}
			Received.SetNumberField(Name, Value);
			return Value == Expected.GetValue<int32>();
		}
		if (Type == FNiagaraTypeDefinition::GetFloatDef())
		{
			if (Layout->GetNumFloatComponents() != 1) { return false; }
			const float Value = *Buffer->GetInstancePtrFloat(Layout->GetFloatComponentStart(), 0);
			Received.SetNumberField(Name, Value);
			return Value == Expected.GetValue<float>();
		}
		if (Layout->GetNumFloatComponents() != 3) { return false; }
		const FVector3f Triple = Expected.GetValue<FVector3f>();
		TArray<TSharedPtr<FJsonValue>> Components;
		for (uint32 Index = 0; Index < 3; ++Index)
		{
			const float Value = *Buffer->GetInstancePtrFloat(Layout->GetFloatComponentStart() + Index, 0);
			if (Value != Triple[Index]) { return false; }
			Components.Add(MakeShared<FJsonValueNumber>(Value));
		}
		Received.SetArrayField(Name, MoveTemp(Components));
		return true;
	}

	struct FParticleRun
	{
		const FNiagaraDataSet* Spawn(FPreviewScene& Scene, UNiagaraSystem& System, float Step, const FString& Status, FString& Error)
		{
			// Tick_GameThread dereferences the override store. Let the Niagara component
			// own it and its controller for the full lifetime of this preview scene.
			auto* Component = NewObject<UNiagaraComponent>(Scene.GetWorld(), NAME_None, RF_Transient);
			Component->SetAutoActivate(false);
			Component->SetForceSolo(true);
			Component->SetAllowScalability(false);
			Component->SetAsset(&System);
			Scene.AddComponent(Component, FTransform::Identity);
			Component->Activate(true);
			if (!Component->IsActive())
			{
				Error = TEXT("Cannot activate the CPU consumer for ") + Status;
				return nullptr;
			}
			const auto Controller = Component->GetSystemInstanceController();
			const auto* Initial = Controller && Controller->IsValid() && Controller->IsSolo()
				? Controller->GetSoloSystemInstance() : nullptr;
			if (!Initial || Initial->GetAttachComponent() != Component
				|| Initial->GetOverrideParameters() != &Component->GetOverrideParameters())
			{
				Error = TEXT("Missing component-owned Niagara parameter store before ticking ") + Status;
				return nullptr;
			}
			Component->AdvanceSimulation(1, Step);
			if (!Controller->IsValid() || Controller != Component->GetSystemInstanceController())
			{
				Error = TEXT("Niagara controller changed during the CPU step for ") + Status;
				return nullptr;
			}
			Controller->WaitForConcurrentTickAndFinalize();
			const auto* Instance = Controller->IsValid() && Controller->IsSolo() ? Controller->GetSoloSystemInstance() : nullptr;
			if (!Instance || Instance->IsComplete())
			{
				Error = TEXT("No live particle instance after the CPU step for ") + Status;
				return nullptr;
			}
			const auto Emitters = Instance->GetEmitters();
			if (Emitters.Num() != 1 || Emitters[0]->GetSimTarget() != ENiagaraSimTarget::CPUSim
				|| Emitters[0]->IsDisabled() || Emitters[0]->GetNumParticles() != 1)
			{
				Error = TEXT("Expected a single CPU particle for ") + Status;
				return nullptr;
			}
			const auto& Set = Emitters[0]->GetParticleData();
			const auto* Flag = Attribute(Set, Status, FNiagaraTypeDefinition::GetBoolDef());
			const auto* Buffer = Set.GetCurrentData();
			if (!Buffer || Buffer->GetNumInstances() != 1 || !Flag || Flag->GetNumInt32Components() != 1
				|| *Buffer->GetInstancePtrInt32(Flag->GetInt32ComponentStart(), 0) == 0)
			{
				Error = TEXT("Missing or false particle Data Channel status: ") + Status;
				return nullptr;
			}
			return &Set;
		}
	};

	bool FPair::Execute(UNiagaraScript& Writer, UNiagaraScript& Reader, FJsonObject& Result, FString& Error) const
	{
		Result.SetBoolField(TEXT("executed"), false);
		if (!FApp::CanEverRender() || GUsingNullRHI || !GDynamicRHI)
		{
			Error = TEXT("Particle execution requires a rendering RHI. Run with -AllowCommandletRendering and without -NullRHI.");
			return false;
		}
		if (Channel->Get()->ShouldEnforceTickGroupReadWriteOrder())
		{
			Error = TEXT("Single-step verification cannot satisfy a channel with enforced tick order.");
			return false;
		}
		TStrongObjectPtr<UNiagaraSystem> Send(NewObject<UNiagaraSystem>(GetTransientPackage(), NAME_None, RF_Transient));
		TStrongObjectPtr<UNiagaraSystem> Receive(NewObject<UNiagaraSystem>(GetTransientPackage(), NAME_None, RF_Transient));
		if (!PrepareSystem(*Send.Get(), Writer, Error) || !PrepareSystem(*Receive.Get(), Reader, Error)) { return false; }

		FPreviewScene Scene(FPreviewScene::ConstructionValues().SetTransactional(false).SetCreateDefaultLighting(false));
		UWorld* World = Scene.GetWorld();
		if (!World || !World->Scene) { Error = TEXT("The channel preview needs an initialized world scene."); return false; }
		if (!World->FXSystem)
		{
			World->FXSystem = FFXSystemInterface::Create(World->GetFeatureLevel(), World->Scene);
		}
		if (!World->FXSystem) { Error = TEXT("Could not initialize the private world's FX system."); return false; }
		using Library = UNiagaraDataChannelLibrary;
		auto* Handler = Library::GetNiagaraDataChannel(World, Channel);
		if (!Handler || Handler->GetWorld() != World) { Error = TEXT("No private Data Channel handler."); return false; }
		constexpr float Step = 1.0f / 60.0f;
		Handler->BeginFrame(Step);
		ON_SCOPE_EXIT { Handler->EndFrame(Step); };
		auto* Observer = Library::ReadFromNiagaraDataChannel_WithContext(World, Channel,
			Library::GetUsableAccessContextFromNDC(Channel), false);
		if (!Observer || Observer->Num() != 0) { Error = TEXT("Expected an empty channel before execution."); return false; }

		// No game-side writes here. Only the persisted writer's CPU particle can publish.
		FParticleRun Publisher, Subscriber;
		if (!Publisher.Spawn(Scene, *Send.Get(), Step, TEXT("DFXSent"), Error)) { return false; }
		Handler->Tick(Step, TG_PrePhysics);
		if (Observer->Num() != 1) { Error = TEXT("The CPU writer did not publish exactly one record."); return false; }
		const auto* Particles = Subscriber.Spawn(Scene, *Receive.Get(), Step, TEXT("DFXReceived"), Error);
		if (!Particles) { return false; }
		auto Received = MakeShared<FJsonObject>();
		for (const FNiagaraVariable& Value : Values)
		{
			if (!ReadParticle(*Particles, Value, *Received))
			{
				Error = TEXT("Missing or different CPU particle attribute DFX_") + Value.GetName().ToString();
				return false;
			}
		}
		Result.SetStringField(TEXT("transport"), TEXT("particleCPU"));
		Result.SetNumberField(TEXT("records"), Observer->Num());
		Result.SetObjectField(TEXT("received"), Received);
		Result.SetBoolField(TEXT("executed"), true);
		return true;
	}
}

#endif
