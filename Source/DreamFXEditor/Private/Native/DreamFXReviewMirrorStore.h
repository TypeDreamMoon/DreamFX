#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

namespace UE::DreamFX::Editor::ReviewMirror
{
	bool IsPackage(const FString& Package);
	bool IsSelected(const FString& Package, const TArray<FString>& Directories);

	/** Paths below Root are derived exclusively from mounted package names, never request file names. */
	struct FStore
	{
		FString Root;

		/** Only replace a file when the exact previous bytes agree with the local record. */
		bool Publish(const FString& Package, const FString& Text, const TSharedRef<FJsonObject>& Result,
			FString& Error, bool bMoved = false) const;
	};
}
