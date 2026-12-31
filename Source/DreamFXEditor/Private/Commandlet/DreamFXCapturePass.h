#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class FJsonValue;
class UNiagaraSystem;

namespace UE::DreamFX::Capture
{
	struct FSettings;

	/** Caller supplies an isolated system. Live calls never advance the editor's global frame. */
	FString RenderPass(UNiagaraSystem* InSystem, const FSettings& Settings, const FString& Directory,
		FJsonObject& Report, TArray<TSharedPtr<FJsonValue>>& Frames, TArray<TArray<FColor>>* Samples);
}
