#pragma once

#include "CoreMinimal.h"

class FJsonObject;

namespace UE::DreamFX::Editor
{
	/** Read-only snapshot of this editor process. Success means the report was collected. */
	bool RunCapabilityAction(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result,
		FString& Error);
}
