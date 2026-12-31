#pragma once

#include "CoreMinimal.h"

class FJsonObject;

namespace UE::DreamFX::Editor
{
	/** Reject duplicate keys before deserialization can silently discard a reviewed value. */
	bool ParseRequestObject(const FString& Text, TSharedPtr<FJsonObject>& Out);
	/** Respect the bytes of the complete transport envelope, without splitting a scope. */
	bool FitOutlinePage(const TSharedRef<FJsonObject>& Page, TFunctionRef<bool()> Fits);
	/** Exact action names are shared by the file bridge, offline driver and editor. */
	bool IsNativeAction(const FString& Action);
	bool IsNativeWrite(const TSharedRef<FJsonObject>& Request);
	/** The caller must gate writes at its transport boundary. Asset handlers also check ownership. */
	bool RunNativeAction(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error);
}
