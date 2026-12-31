#pragma once

#include "CoreMinimal.h"

class FJsonObject;

namespace UE::DreamFX::Editor
{
	/** Game-thread Data Channel service shared by the native commandlet and editor bridge. */
	bool RunChannelAction(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error);
}
