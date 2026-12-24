#pragma once

#include "CoreMinimal.h"

namespace UE::DreamFX::Editor
{
	/** The exact source reviewed in an editor. Save never changes the snapshot or the watcher. */
	struct FReviewedSource
	{
		FString Path;
		FString Text;
		TArray<uint8> Bytes;

		bool Load(const FString& File, FString& Error);
		bool IsCurrent() const;

		/** The caller supplies an unused backup path. Load again after success. */
		bool Save(const FString& NewText, const FString& BackupFile, FString& Error) const;
	};
}
