#pragma once

#include "CoreMinimal.h"

class SWidget;
class UNiagaraSystem;

namespace UE::DreamFX::Editor
{
	/** Both system menus open the same review. Build history has no write action. */
	struct FDreamFXPullReview
	{
		static void Open(UNiagaraSystem* System, bool bLossHistory = false);
		static TSharedRef<SWidget> CreateContent(UNiagaraSystem* System, bool bLossHistory);
	};
}
