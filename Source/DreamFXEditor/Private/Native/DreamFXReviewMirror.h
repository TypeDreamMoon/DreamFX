#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

class UNiagaraSystem;

namespace UE::DreamFX::Editor
{
	/** Explicitly export one saved native asset. No file paths or import options are accepted. */
	bool RunMirrorAction(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error);
	void RegisterReviewMirror();
	void UnregisterReviewMirror();

	namespace ReviewMirror
	{
		bool BuildSnapshot(UNiagaraSystem& System, const TSharedRef<FJsonObject>& Result, FString& Text, FString& Error);
		bool Export(UNiagaraSystem& System, const TSharedRef<FJsonObject>& Result, FString& Error);
		FString PreviousPackage(const FString& Package);
		void AcknowledgeMove(const FString& Package);
	}
}
