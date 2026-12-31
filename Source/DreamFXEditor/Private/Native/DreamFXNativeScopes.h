#pragma once

#include "CoreMinimal.h"

class FJsonObject;

namespace UE::DreamFX::Editor
{
	/** One existing Niagara system in the calling editor. Game thread only. */
	bool RunNativeScope(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error);
}
