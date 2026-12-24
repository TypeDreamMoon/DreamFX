#include "Workbench/SDreamFXPreview.h"

#include "Engine/World.h"
#include "NiagaraComponent.h"
#include "NiagaraEmitterInstance.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSystem.h"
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
				Seconds += FMath::Min(.1f, DeltaSeconds);
				if (Seconds > SDreamFXPreview::Duration || Effect->IsComplete())
				{
					Seconds = 0;
					Effect->ReinitializeSystem();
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

		void CaptureStats()
		{
			const auto Controller = Effect->GetSystemInstanceController();
			if (!Controller || !Controller->IsValid() || !Controller->IsSolo())
			{
				Stats = FText::FromString(TEXT("Waiting for Niagara"));
				return;
			}
			Controller->WaitForConcurrentTickAndFinalize();
			const FNiagaraSystemInstance* Instance = Controller->GetSoloSystemInstance();
			if (!Instance) { return; }
			const FVector Size = Effect->Bounds.BoxExtent * 2;
			FString Label = FString::Printf(TEXT("%.2f s   |   %.0f x %.0f x %.0f cm"),
				Instance->GetAge(), Size.X, Size.Y, Size.Z);
			for (const FNiagaraEmitterInstanceRef& Emitter : Instance->GetEmitters())
			{
				const bool bGpu = Emitter->GetSimTarget() == ENiagaraSimTarget::GPUComputeSim;
				Label += FString::Printf(TEXT("\n%s   |   %s   |   %d particles"), *Emitter->GetEmitterHandle().GetName().ToString(),
					bGpu ? TEXT("GPU estimate") : TEXT("CPU"), Emitter->GetNumParticles());
			}
			Stats = FText::FromString(Label);
		}

		UNiagaraComponent* Effect = nullptr; // held by Stage
		float Seconds = 0;
		bool bPlaying = true;
		bool bResimulate = false;
		bool bCaptureStats = false;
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
		Preview->Stats = FText::GetEmpty();
		Preview->Seconds = 0;
		Preview->bResimulate = false;
		if (!Asset) { return; }

		// Keep live instances off the generated asset. A watcher rebuild can replace its renderers.
		UNiagaraSystem* Copy = DuplicateObject<UNiagaraSystem>(Asset, GetTransientPackage());
		Copy->ClearFlags(RF_Public | RF_Standalone);
		Copy->SetFlags(RF_Transient);
		// Duplication omits script runtime tables. Waiting alone returns immediately on
		// a newly duplicated system, before solo execution can bind data interfaces.
		Copy->RequestCompile(true);
		Copy->WaitForCompilationComplete();
		Component()->SetAsset(Copy);
		Replay();
	}

	void SDreamFXPreview::Update(const FTuningParameter& Row)
	{
		Row.SetPreview(*Component());
		Preview->bResimulate = true;
	}

	void SDreamFXPreview::Play(bool bPlay) { Preview->bPlaying = bPlay; }
	bool SDreamFXPreview::Playing() const { return Preview->bPlaying; }
	float SDreamFXPreview::Position() const { return Preview->Seconds; }
	UNiagaraComponent* SDreamFXPreview::Component() const { return Preview->Effect; }

	void SDreamFXPreview::Seek(float Seconds)
	{
		Play(false);
		Preview->Seconds = FMath::Clamp(Seconds, 0.f, Duration);
		if (Component()->IsComplete()) { Preview->bResimulate = true; }
		Component()->SetDesiredAge(Preview->Seconds);
	}

	void SDreamFXPreview::Replay()
	{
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
		Preview->Stats = FText::GetEmpty();
	}

	FText SDreamFXPreview::Metrics() const { return Preview->Stats; }

	void SDreamFXPreview::Frame()
	{
		if (Component()->Bounds.SphereRadius > 1.f)
		{
			Preview->FocusViewportOnBox(Component()->Bounds.GetBox(), true);
		}
	}
}
