#pragma once

#include "CoreMinimal.h"

namespace UE::DreamFX::Editor
{
	/** Read-only history. A confirmed decision alone does not establish that the package was saved. */
	struct FBuildLossReview
	{
		struct FLoss
		{
			FString Fact;
			FString Display;
			FString OldValue;
			FString NewValue;
			FString Kind;
		};

		FString ReportPath;
		FDateTime Recorded;
		FString Decision;
		FString LossId;
		TArray<FLoss> Losses;
		bool bSaveRecorded = false;

		bool ReadLatest(const FString& Directory, const FString& AssetPath, FString& Error);
	};
}
