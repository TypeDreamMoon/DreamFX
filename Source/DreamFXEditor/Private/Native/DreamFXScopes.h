#pragma once

#include "CoreMinimal.h"

class FJsonObject;

namespace UE::DreamFX::Editor
{
	/** Source-backed requests. The caller owns transport and the outer response envelope. */
	bool RunSourceScope(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result,
		FString& Error);
}
