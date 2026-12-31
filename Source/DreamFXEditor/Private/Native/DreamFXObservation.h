#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraSystem;

namespace UE::DreamFX::Editor
{
	/** Compile only the isolated copy supplied by the caller. */
	TSharedRef<FJsonObject> InspectCompile(UNiagaraSystem* Copy, bool bStrictGpu);
	bool RunObservationAction(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error);
}
