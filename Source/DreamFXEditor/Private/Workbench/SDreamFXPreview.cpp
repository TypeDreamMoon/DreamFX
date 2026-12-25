#include "Workbench/SDreamFXPreview.h"

#include "Engine/World.h"
#include "NiagaraComponent.h"
#include "NiagaraEmitterInstance.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemEditorData.h"
#include "NiagaraSystemInstanceController.h"
#include "PreviewScene.h"
#include "PrimitiveDrawingUtils.h"
#include "Workbench/DreamFXTuning.h"

namespace UE::DreamFX::Editor
{
	// The scene must outlive FEditorViewportClient, including its destructor.
	class FWorkbenchScene
	{
	protected:
		FPreviewScene Stage{FPreviewScene::ConstructionValues().SetTransactional(false)};
	};

	class FWorkbenchViewportClient final : private FWorkbenchScene, public FEditorViewportClient
	{
	public:
		explicit FWorkbenchViewportClient(const TSharedRef<SEditorViewport>& Widget)
			: FEditorViewportClient(nullptr, &Stage, Widget)
		{
			bSetListenerPosition = false;
			SetRealtime(true);
			SetIsSimulateInEditorViewport(true);
			ShowWidget(false);
			SetViewMode(VMI_Lit);
			EngineShowFlags.SetGrid(false);
			DrawHelper.bDrawGrid = true;
			DrawHelper.bDrawPivot = false;
			DrawHelper.bDrawWorldBox = false;
			EngineShowFlags.SetMotionBlur(false);
			SetViewLocation(FVector(219, -228, 230));
			SetLookAtLocation(FVector(0, 0, 32));
			SetViewRotation((FVector(0, 0, 32) - GetViewLocation()).Rotation());
			Effect = NewObject<UNiagaraComponent>(GetTransientPackage(), NAME_None, RF_Transient);
			Effect->SetAutoActivate(false);
			Effect->SetForceSolo(true);
			Effect->SetAllowScalability(false);
			Effect->SetAgeUpdateMode(ENiagaraAgeUpdateMode::DesiredAge);
			Effect->SetCanRenderWhileSeeking(true);
			Effect->SetSeekDelta(1.f / 60.f);
			Stage.AddComponent(Effect, FTransform::Identity);
		}

		virtual FLinearColor GetBackgroundColor() const override
		{
			return FLinearColor(.006f, .009f, .017f);
		}

		virtual void Draw(const FSceneView* View, FPrimitiveDrawInterface* PDI) override
		{
			FEditorViewportClient::Draw(View, PDI);
			if (bCaptureStats && Effect->GetAsset())
			{
				DrawWireBox(PDI, Effect->Bounds.GetBox(), FLinearColor(.06f, .33f, .38f), SDPG_World);
			}
		}

		virtual void Tick(float DeltaSeconds) override
		{
			FEditorViewportClient::Tick(DeltaSeconds);
			if (!Effect->GetAsset() || !IsVisible()) { return; }
			if (bPlaying)
			{
				Seconds += FMath::Min(.1f, DeltaSeconds) * Rate;
				if (Seconds > EndTime || (Effect->IsComplete() && !bResimulate))
				{
					Seconds = 0;
					bResimulate = true;
				}
			}
			if (bResimulate)
			{
				// Coalesce spinner edits. A spawn-only override should affect existing particles too.
				Effect->ReinitializeSystem();
				bResimulate = false;
			}
			Effect->SetDesiredAge(Seconds);
			Stage.GetWorld()->Tick(LEVELTICK_All, DeltaSeconds);
			if (bCaptureStats)
			{
				CaptureStats();
			}
		}

		void ClearStats()
		{
			Stats = FText::GetEmpty();
			Particles = INDEX_NONE;
			bGpuEstimate = false;
		}

		void CaptureStats()
		{
			ClearStats();
			const auto Controller = Effect->GetSystemInstanceController();
			if (!Controller || !Controller->IsValid() || !Controller->IsSolo())
			{
				Stats = FText::FromString(TEXT("Waiting for Niagara"));
				return;
			}
			Controller->WaitForConcurrentTickAndFinalize();
			if (!Controller->IsValid() || !Controller->IsSolo()) { return; }
			const FNiagaraSystemInstance* Instance = Controller->GetSoloSystemInstance();
			if (!Instance) { return; }
			const FVector Size = Effect->Bounds.BoxExtent * 2;
			FString Label = FString::Printf(TEXT("%.2f s   |   %.0f x %.0f x %.0f cm"),
				Instance->GetAge(), Size.X, Size.Y, Size.Z);
			Particles = 0;
			for (const FNiagaraEmitterInstanceRef& Emitter : Instance->GetEmitters())
			{
				const bool bGpu = Emitter->GetSimTarget() == ENiagaraSimTarget::GPUComputeSim;
				const int32 Count = Emitter->GetNumParticles();
				bGpuEstimate |= bGpu;
				Particles += Count;
				Label += FString::Printf(TEXT("\n%s   |   %s   |   %d particles"), *Emitter->GetEmitterHandle().GetName().ToString(),
					bGpu ? TEXT("GPU estimate") : TEXT("CPU"), Count);
			}
			Stats = FText::FromString(Label);
		}

		UNiagaraComponent* Effect = nullptr; // held by Stage
		float Seconds = 0;
		float EndTime = SDreamFXPreview::Duration;
		float Rate = 1.f;
		bool bPlaying = false;
		bool bResimulate = false;
		bool bCaptureStats = false;
		bool bGpuEstimate = false;
		int32 Particles = INDEX_NONE;
		FText Stats;
	};

	void SDreamFXPreview::Construct(const FArguments& Args)
	{
		SEditorViewport::Construct(SEditorViewport::FArguments());
	}

	TSharedRef<FEditorViewportClient> SDreamFXPreview::MakeEditorViewportClient()
	{
		Preview = MakeShared<FWorkbenchViewportClient>(SharedThis(this));
		Preview->VisibilityDelegate.BindSP(this, &SDreamFXPreview::IsVisible);
		return Preview.ToSharedRef();
	}

	void SDreamFXPreview::Load(UNiagaraSystem* Asset)
	{
		Component()->DeactivateImmediate();
		Component()->SetAsset(nullptr);
		Component()->SetDesiredAge(0.f);
		Preview->ClearStats();
		Preview->Seconds = 0;
		Preview->EndTime = Duration;
		Preview->bPlaying = false;
		Preview->bResimulate = false;
		if (!Asset || !Asset->GetEmitterHandles().ContainsByPredicate(
			[](const FNiagaraEmitterHandle& Handle) { return Handle.GetIsEnabled(); })) { return; }

		if (const auto* Data = Cast<UNiagaraSystemEditorData>(Asset->GetEditorData()))
		{
			const TRange<float> Range = Data->GetPlaybackRange();
			if (Range.HasUpperBound() && FMath::IsFinite(Range.GetUpperBoundValue()) && Range.GetUpperBoundValue() > 0.f)
			{
				Preview->EndTime = Range.GetUpperBoundValue();
			}
		}

		// Keep live instances off the generated asset. A watcher rebuild can replace its renderers.
		UNiagaraSystem* Copy = DuplicateObject<UNiagaraSystem>(Asset, GetTransientPackage());
		Copy->ClearFlags(RF_Public | RF_Standalone);
		Copy->SetFlags(RF_Transient);
		// Duplication omits script runtime tables. Waiting alone returns immediately on
		// a newly duplicated system, before solo execution can bind data interfaces.
		Copy->RequestCompile(true);
		Copy->WaitForCompilationComplete();
		if (!Copy->IsValid()) { return; }
		Component()->SetAsset(Copy);
		Replay();
	}

	void SDreamFXPreview::Update(const FTuningParameter& Row)
	{
		if (!Component()->GetAsset() || Row.Value.IsEmpty()) { return; }
		Row.SetPreview(*Component());
		Preview->bResimulate = true;
	}

	void SDreamFXPreview::Play(bool bPlay) { Preview->bPlaying = bPlay && Component()->GetAsset(); }
	bool SDreamFXPreview::Playing() const { return Preview->bPlaying; }
	float SDreamFXPreview::Position() const { return Preview->Seconds; }
	float SDreamFXPreview::PlaybackDuration() const { return Preview->EndTime; }
	float SDreamFXPreview::PlaybackRate() const { return Preview->Rate; }
	UNiagaraComponent* SDreamFXPreview::Component() const { return Preview->Effect; }

	void SDreamFXPreview::SetPlaybackRate(float Rate)
	{
		if (FMath::IsFinite(Rate)) { Preview->Rate = FMath::Clamp(Rate, .05f, 4.f); }
	}

	void SDreamFXPreview::Seek(float Seconds)
	{
		if (!Component()->GetAsset() || !FMath::IsFinite(Seconds)) { return; }
		Play(false);
		const float Target = FMath::Clamp(Seconds, 0.f, PlaybackDuration());
		// Start backward scrubs from a clean spawn state, including the zero-age frame.
		Preview->bResimulate |= Target < Preview->Seconds || Component()->IsComplete();
		Preview->Seconds = Target;
		Component()->SetDesiredAge(Preview->Seconds);
	}

	void SDreamFXPreview::Replay()
	{
		if (!Component()->GetAsset()) { return; }
		Seek(0.f);
		Play(true);
		Preview->bResimulate = false;
		Component()->ReinitializeSystem();
	}

	void SDreamFXPreview::ToggleGrid()
	{
		Preview->EngineShowFlags.SetGrid(!Preview->EngineShowFlags.Grid);
	}

	void SDreamFXPreview::ToggleBounds()
	{
		Preview->bCaptureStats = !Preview->bCaptureStats;
		Preview->ClearStats();
	}

	bool SDreamFXPreview::BoundsVisible() const { return Preview->bCaptureStats; }
	FText SDreamFXPreview::Metrics() const { return Preview->Stats; }
	int32 SDreamFXPreview::ParticleCount() const { return Preview->Particles; }
	bool SDreamFXPreview::HasGpuParticles() const { return Preview->bGpuEstimate; }

	void SDreamFXPreview::Frame()
	{
		if (Component()->Bounds.SphereRadius > 1.f)
		{
			Preview->FocusViewportOnBox(Component()->Bounds.GetBox(), true);
		}
	}
}
