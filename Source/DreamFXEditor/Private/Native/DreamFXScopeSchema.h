#pragma once

#include "CoreMinimal.h"

class FJsonObject;

namespace UE::DreamFX::Editor
{
	/** Inspect the inputs selected by the current static switches on an isolated stack. */
	bool RunScopeSchemaAction(const TSharedRef<FJsonObject>& Request,
		const TSharedRef<FJsonObject>& Result, FString& Error);
}
