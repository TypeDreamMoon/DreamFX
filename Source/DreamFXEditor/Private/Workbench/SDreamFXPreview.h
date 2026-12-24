#pragma once

#include "CoreMinimal.h"
#include "SEditorViewport.h"

class UNiagaraSystem;
class UNiagaraComponent;

namespace UE::DreamFX::Editor
{
	struct FTuningParameter;
	class FWorkbenchViewportClient;

	/** One transient scene per workbench. Camera input and rendering belong to the editor viewport. */
	class SDreamFXPreview final : public SEditorViewport
	{
	public:
		SLATE_BEGIN_ARGS(SDreamFXPreview) {}
		SLATE_END_ARGS()

		void Construct(const FArguments& Args);
		void Load(UNiagaraSystem* Asset);
		void Update(const FTuningParameter& Row);
		void Play(bool bPlay);
		bool Playing() const;
		void Replay();
		void Seek(float Seconds);
		float Position() const;
		void ToggleGrid();
		void ToggleBounds();
		void Frame();
		FText Metrics() const;
		UNiagaraComponent* Component() const;
		static constexpr float Duration = 8.f;

	private:
		virtual TSharedRef<FEditorViewportClient> MakeEditorViewportClient() override;
		TSharedPtr<FWorkbenchViewportClient> Preview;
	};
}
