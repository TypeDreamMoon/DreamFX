#pragma once

#include "CoreMinimal.h"

class FJsonObject;

namespace UE::DreamFX::Editor
{
	/** Game-thread single-asset read, preview and create. Never edits an existing package. */
	bool RunSupportAction(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error);
}
