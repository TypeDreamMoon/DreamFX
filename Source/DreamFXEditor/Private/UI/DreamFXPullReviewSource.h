#pragma once

#include "UI/DreamFXBuildLossReview.h"
#include "WriteBack/DreamFXPullSelection.h"

class SWidget;
class UNiagaraSystem;

namespace UE::DreamFX::Editor::PullReview
{
	/** Read-only inputs to the panel. Writes always go through FPullSelection::Apply on the live system. */
	struct FSource
	{
		FString Package;
		TWeakObjectPtr<UNiagaraSystem> System;
		TFunction<bool(FPullSelection&, FString&)> ReadChanges;
		TFunction<bool(FBuildLossReview&, FString&)> ReadHistory;
	};

	FText WindowTitle(bool bHistory);
	TSharedRef<SWidget> CreatePanel(FSource Source);
}
