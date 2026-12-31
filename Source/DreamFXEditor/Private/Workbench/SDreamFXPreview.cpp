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
#include "PrimitiveDrawInterface.h"
#include "SceneView.h"
#include "UnrealClient.h"
#include "UObject/Package.h"
#include "Workbench/DreamFXTuning.h"

namespace UE::DreamFX::Editor
{
	// Fit the projected corners. A circumscribed sphere wastes most of the view on flat rings.
	static double FramingDistance(const FVector& Extent, const FRotator& Rotation, double HorizontalFov,
		double Aspect, double NearPlane)
	{
		const double HalfWidth = .90 * FMath::Tan(FMath::DegreesToRadians(HorizontalFov * .5));
		double Distance = 0.;
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			const FVector Offset(Corner & 1 ? Extent.X : -Extent.X, Corner & 2 ? Extent.Y : -Extent.Y,
				Corner & 4 ? Extent.Z : -Extent.Z);
			const FVector Local = Rotation.UnrotateVector(Offset);
			const double RequiredDepth = FMath::Max(FMath::Abs(Local.Y), FMath::Abs(Local.Z) * Aspect) / HalfWidth;
			Distance = FMath::Max(Distance, FMath::Max(RequiredDepth, NearPlane + 1.) - Local.X);
		}
		return Distance;
	}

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
			DrawHelper.bDrawGrid = false;
			DrawHelper.bDrawPivot = false;
			DrawHelper.bDrawWorldBox = false;
			bDrawAxes = false;
			EngineShowFlags.SetMotionBlur(false);
			// Keep the exposure stable across flashes, pauses and backdrop changes.
			ExposureSettings.bFixed = true;
			ExposureSettings.FixedEV100 = .25f;
			OverrideNearClipPlane(1.f);
			ResetCamera();
			Effect = NewObject<UNiagaraComponent>(GetTransientPackage(), NAME_None, RF_Transient);
			Effect->SetAutoActivate(false);
			Effect->SetForceSolo(true);
			Effect->SetAllowScalability(false);
			Effect->SetAgeUpdateMode(ENiagaraAgeUpdateMode::DesiredAge);
			Effect->SetCanRenderWhileSeeking(true);
			Effect->SetSeekDelta(1.f / 60.f);
			Stage.AddComponent(Effect, FTransform::Identity);
		}

		void ResetCamera()
		{
			ToggleOrbitCamera(false);
			ViewFOV = FOVAngle = 38.f;
			const double Pitch = Preset == EPreviewCamera::Top ? -90. : Preset == EPreviewCamera::Front ? 0. : -34.;
			SetViewRotation(FRotator(Pitch, -90., 0.));
			SetViewLocationForOrbiting(FVector(0, 0, 24), 425.f);
			OpeningBounds.Init();
			LastFramedAge = -1.f;
			bAutoFrame = true;
		}

		virtual void PerspectiveCameraMoved() override { bAutoFrame = false; }

		bool Fit(const FBox& Box)
		{
			if (!Viewport || !Box.IsValid || Box.Min.ContainsNaN() || Box.Max.ContainsNaN() ||
				Box.GetExtent().GetMax() <= 1.) { return false; }
			const FIntPoint Size = Viewport->GetSizeXY();
			if (Size.X <= 0 || Size.Y <= 0) { return false; }

			ToggleOrbitCamera(false);
			// Matching the lens aspect to the viewport keeps the fit valid under both FOV axis policies.
			AspectRatio = float(Size.X) / Size.Y;
			const double Distance = FramingDistance(Box.GetExtent(), GetViewRotation(), ViewFOV, AspectRatio, GetNearClipPlane());
			SetLookAtLocation(Box.GetCenter());
			SetViewLocation(Box.GetCenter() - GetViewRotation().Vector() * Distance);
			return true;
		}

		void RefreshView()
		{
			// A background editor can override realtime. Redraw this viewport for the interaction
			// and its render-thread handoff without changing the user's performance settings.
			RequestRealTimeFrames(4);
			Invalidate(false, false);
		}

		void FrameCurrent()
		{
			if (Effect->GetAsset() && Fit(Effect->Bounds.GetBox())) { bAutoFrame = false; }
			RefreshView();
		}

		bool ReachedPlayhead() const
		{
			const auto Controller = Effect->GetSystemInstanceController();
			const UNiagaraSystem* System = Effect->GetAsset();
			if (!System || !Controller || !Controller->IsValid() || !Controller->IsSolo()) { return false; }
			const float Step = System->HasFixedTickDelta() ? System->GetFixedTickDeltaTime() : Effect->GetSeekDelta();
			return FMath::Abs(Controller->GetAge() - Seconds) <= Step + UE_KINDA_SMALL_NUMBER;
		}

		void FrameOpening()
		{
			// Don't chase individual particles or the shrinking tail of each loop. A paused first
			// seek instead gets a tight shot of its chosen instant, once Niagara catches up.
			if (!bAutoFrame || !Viewport || Seconds <= 0.f ||
				(Seconds == LastFramedAge && Viewport->GetSizeXY() == LastFramedSize) ||
				(bPlaying && Seconds < FMath::Min(.35f, EndTime * .5f))) { return; }
			if (!bPlaying && !ReachedPlayhead()) { return; }
			const FBox Box = Effect->Bounds.GetBox();
			if (Box.GetExtent().GetMax() <= 1. || Box.Min.ContainsNaN() || Box.Max.ContainsNaN()) { return; }
			OpeningBounds += Box;
			if (Fit(OpeningBounds))
			{
				LastFramedAge = Seconds;
				LastFramedSize = Viewport->GetSizeXY();
				if (Seconds >= 2.f) { bAutoFrame = false; }
			}
		}

		virtual FLinearColor GetBackgroundColor() const override
		{
			if (Theme == EPreviewBackdrop::Black) { return FLinearColor::Black; }
			if (Theme == EPreviewBackdrop::Slate) { return FLinearColor(.088f, .102f, .125f); }
			return FLinearColor(.010f, .013f, .020f);
		}

		virtual void OverridePostProcessSettings(FSceneView& View) override
		{
			// Shape the studio falloff in the scene, leaving translucent sprites free of overlays.
			View.FinalPostProcessSettings.VignetteIntensity = Theme == EPreviewBackdrop::Studio ? .52f : 0.f;
			View.FinalPostProcessSettings.BloomIntensity = .5f;
		}

		void DrawReferenceGrid(FPrimitiveDrawInterface* PDI) const
		{
			// Power-of-two spacing keeps every other line anchored while zooming. Switch to a
			// vertical reference plane when the floor would collapse to a single bright line.
			const double Distance = FVector::Distance(GetViewLocation(), GetLookAtLocation());
			const double Span = 2. * Distance * FMath::Tan(FMath::DegreesToRadians(ViewFOV * .5));
			const double Step = 25. * FMath::Exp2(FMath::RoundToDouble(FMath::Log2(FMath::Max(Span, 1.) / 400.)));
			const FVector Direction = GetViewRotation().Vector();
			const bool bVertical = FMath::Abs(Direction.Z) < .15;
			const FVector Along = bVertical && FMath::Abs(Direction.X) > FMath::Abs(Direction.Y)
				? FVector::RightVector : FVector::ForwardVector;
			const FVector Across = bVertical ? FVector::UpVector : FVector::RightVector;
			const FVector Center = Along * FMath::GridSnap(FVector::DotProduct(GetLookAtLocation(), Along), Step * 4.)
				+ Across * FMath::GridSnap(FVector::DotProduct(GetLookAtLocation(), Across), Step * 4.);
			for (int32 Line = -15; Line <= 15; ++Line)
			{
				const float Opacity = Line % 4 == 0 ? .19f : .085f;
				for (int32 Segment = -16; Segment < 16; Segment += 4)
				{
					const float Fade = 1.f - float(Line * Line + FMath::Square(Segment + 2)) / 256.f;
					if (Fade <= 0.f) { continue; }
					const FLinearColor Color(.11f, .17f, .23f, Opacity * Fade);
					const FVector A = Center + Along * (Step * Line) + Across * (Step * Segment);
					const FVector B = Center + Across * (Step * Line) + Along * (Step * Segment);
					PDI->DrawTranslucentLine(A, A + Across * (4. * Step), Color, SDPG_World);
					PDI->DrawTranslucentLine(B, B + Along * (4. * Step), Color, SDPG_World);
				}
			}
		}

		virtual void Draw(const FSceneView* View, FPrimitiveDrawInterface* PDI) override
		{
			FEditorViewportClient::Draw(View, PDI);
			if (PDI->IsHitTesting()) { return; }
			if (bGridVisible) { DrawReferenceGrid(PDI); }
			if (bCaptureStats && Effect->GetAsset() && Effect->Bounds.SphereRadius > 1.)
			{
				DrawOrientedWireBox(PDI, Effect->Bounds.Origin, FVector::ForwardVector, FVector::RightVector,
					FVector::UpVector, Effect->Bounds.BoxExtent, FLinearColor(.18f, .38f, .49f, .35f), SDPG_World);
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
					if (OpeningBounds.IsValid) { bAutoFrame = false; }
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
			FrameOpening();
			// Niagara may split a long seek over several ticks. Request one final draw only
			// when the simulation has caught up, including for parameter edits while paused.
			if (bPendingSeekDraw && (ReachedPlayhead() || Effect->IsComplete()))
			{
				bPendingSeekDraw = false;
				RefreshView();
			}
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
		EPreviewBackdrop Theme = EPreviewBackdrop::Studio;
		bool bGridVisible = false;
		EPreviewCamera Preset = EPreviewCamera::Perspective;
		FBox OpeningBounds{ForceInit};
		float LastFramedAge = -1.f;
		FIntPoint LastFramedSize = FIntPoint::ZeroValue;
		bool bPendingSeekDraw = false;
		bool bAutoFrame = true;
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

	void SDreamFXPreview::Load(UNiagaraSystem* Asset, EPreviewSource Source, float PreviewSeconds)
	{
		Component()->DeactivateImmediate();
		Component()->SetAsset(nullptr);
		Component()->SetDesiredAge(0.f);
		Preview->ResetCamera();
		Preview->ClearStats();
		Preview->Seconds = 0;
		Preview->EndTime = Duration;
		Preview->bPendingSeekDraw = false;
		Preview->RefreshView();
		Preview->bPlaying = false;
		Preview->bResimulate = false;
		if (!Asset || !Asset->GetEmitterHandles().ContainsByPredicate(
			[](const FNiagaraEmitterHandle& Handle) { return Handle.GetIsEnabled(); })) { return; }

		if (FMath::IsFinite(PreviewSeconds) && PreviewSeconds > 0.f)
		{
			Preview->EndTime = PreviewSeconds;
		}
		else if (const auto* Data = Cast<UNiagaraSystemEditorData>(Asset->GetEditorData()))
		{
			const TRange<float> Range = Data->GetPlaybackRange();
			if (Range.HasUpperBound() && FMath::IsFinite(Range.GetUpperBoundValue()) && Range.GetUpperBoundValue() > 0.f)
			{
				Preview->EndTime = Range.GetUpperBoundValue();
			}
		}

		// Only the template factory hands over a private, already compiled system. Transient
		// assets from other callers still need a snapshot, as do freshly saved project assets.
		const bool bReuse = Source == EPreviewSource::PrivateTemplate && Asset->GetOuter() == GetTransientPackage()
			&& Asset->HasAnyFlags(RF_Transient) && !Asset->HasAnyFlags(RF_Public | RF_Standalone)
			&& Asset->IsReadyToRun();
		UNiagaraSystem* Snapshot = Asset;
		if (!bReuse)
		{
			// A watcher rebuild can replace renderers. Duplication omits script runtime tables,
			// so a new copy needs an explicit compile before solo execution binds interfaces.
			Snapshot = DuplicateObject<UNiagaraSystem>(Asset, GetTransientPackage());
			Snapshot->ClearFlags(RF_Public | RF_Standalone);
			Snapshot->SetFlags(RF_Transient);
			Snapshot->RequestCompile(true);
			Snapshot->WaitForCompilationComplete();
		}
		if (!Snapshot->IsValid()) { return; }
		Component()->SetAsset(Snapshot);
		Replay();
	}

	void SDreamFXPreview::Update(const FTuningParameter& Row)
	{
		if (!Component()->GetAsset() || Row.Value.IsEmpty()) { return; }
		Row.SetPreview(*Component());
		Preview->bResimulate = true;
		Preview->bPendingSeekDraw = !Playing();
		Preview->RefreshView();
	}

	void SDreamFXPreview::Play(bool bPlay)
	{
		Preview->bPlaying = bPlay && Component()->GetAsset();
		Preview->bPendingSeekDraw = !Playing() && Component()->GetAsset();
		Preview->RefreshView();
	}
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
		if (Preview->bAutoFrame)
		{
			Preview->OpeningBounds.Init();
			Preview->LastFramedAge = -1.f;
		}
		Seek(0.f);
		Play(true);
		Preview->bResimulate = false;
		Component()->ReinitializeSystem();
	}

	void SDreamFXPreview::SetBackdrop(EPreviewBackdrop Theme) { Preview->Theme = Theme; Preview->RefreshView(); }
	EPreviewBackdrop SDreamFXPreview::Backdrop() const { return Preview->Theme; }
	void SDreamFXPreview::ToggleGrid() { Preview->bGridVisible = !Preview->bGridVisible; Preview->RefreshView(); }
	bool SDreamFXPreview::GridVisible() const { return Preview->bGridVisible; }

	void SDreamFXPreview::ToggleBounds()
	{
		Preview->bCaptureStats = !Preview->bCaptureStats;
		Preview->bDrawAxes = Preview->bDrawAxesGame = Preview->bCaptureStats;
		Preview->ClearStats();
		Preview->RefreshView();
	}

	bool SDreamFXPreview::BoundsVisible() const { return Preview->bCaptureStats; }
	FText SDreamFXPreview::Metrics() const { return Preview->Stats; }
	int32 SDreamFXPreview::ParticleCount() const { return Preview->Particles; }
	bool SDreamFXPreview::HasGpuParticles() const { return Preview->bGpuEstimate; }

	void SDreamFXPreview::SetCamera(EPreviewCamera Preset)
	{
		Preview->Preset = Preset;
		Preview->ResetCamera();
		Preview->FrameCurrent();
	}

	EPreviewCamera SDreamFXPreview::Camera() const { return Preview->Preset; }
	void SDreamFXPreview::Frame() { Preview->FrameCurrent(); }
}
