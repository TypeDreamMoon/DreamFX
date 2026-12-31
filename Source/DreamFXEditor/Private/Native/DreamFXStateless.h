#pragma once

#include "CoreMinimal.h"

class FJsonObject;

namespace UE::DreamFX::Editor
{
	/** Native lightweight-emitter action. Call on the editor game thread. */
	bool RunStatelessAction(const TSharedRef<FJsonObject>& Request,
		const TSharedRef<FJsonObject>& Result, FString& Error);
}
