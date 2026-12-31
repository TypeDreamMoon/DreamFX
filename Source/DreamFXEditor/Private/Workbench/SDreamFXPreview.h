#pragma once

#include "CoreMinimal.h"
#include "SEditorViewport.h"

class UNiagaraSystem;
class UNiagaraComponent;

namespace UE::DreamFX::Editor
{
	struct FTuningParameter;
	class FWorkbenchViewportClient;
	enum class EPreviewCamera : uint8 { Perspective, Front, Top };
	enum class EPreviewBackdrop : uint8 { Studio, Black, Slate };
	enum class EPreviewSource : uint8 { ProjectAsset, PrivateTemplate };

	/** One transient scene per workbench. Camera input and rendering belong to the editor viewport. */
	class SDreamFXPreview final : public SEditorViewport
	{
	public:
		SLATE_BEGIN_ARGS(SDreamFXPreview) {}
		SLATE_END_ARGS()

		void Construct(const FArguments& Args);
		/** PrivateTemplate is reserved for a freshly compiled FWorkbenchTemplates::Preview result.
		 * A positive PreviewSeconds overrides only this viewport's loop end until the next load. */
		void Load(UNiagaraSystem* Asset, EPreviewSource Source = EPreviewSource::ProjectAsset, float PreviewSeconds = 0.f);
		void Update(const FTuningParameter& Row);
		void Play(bool bPlay);
		bool Playing() const;
		void Replay();
		void Seek(float Seconds);
		float Position() const;
		void SetPlaybackRate(float Rate);
		float PlaybackRate() const;
		/** Preview loop end measured from simulation time zero. Defaults to Niagara's playback end. */
		float PlaybackDuration() const;
		void SetBackdrop(EPreviewBackdrop Theme);
		EPreviewBackdrop Backdrop() const;
		void ToggleGrid();
		bool GridVisible() const;
		void ToggleBounds();
		bool BoundsVisible() const;
		void SetCamera(EPreviewCamera Preset);
		EPreviewCamera Camera() const;
		void Frame();
		FText Metrics() const;
		/** Only sampled during inspection. INDEX_NONE until the first sample. */
		int32 ParticleCount() const;
		bool HasGpuParticles() const;
		UNiagaraComponent* Component() const;
		static constexpr float Duration = 8.f;

	private:
		virtual TSharedRef<FEditorViewportClient> MakeEditorViewportClient() override;
		TSharedPtr<FWorkbenchViewportClient> Preview;
	};
}
