#pragma once

#include "CoreMinimal.h"

class FJsonObject;

namespace UE::DreamFX::Editor
{
	/** Inspect an existing asset or explicitly create one previously unused package. */
	bool RunStandaloneAction(const TSharedRef<FJsonObject>& Request,
		const TSharedRef<FJsonObject>& Result, FString& Error);
}
