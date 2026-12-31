#pragma once

#include "Native/DreamFXNativeSnapshot.h"

namespace UE::DreamFX::Editor::NativeScopes
{
	/** The explicit native target is reserved for an idle editor and a clean, saved project system. */
	bool SaveSelected(const FObject& Request, const FObject& Result, const FSnapshot& Snapshot,
		const FEntry& Entry, FString& Error);
	bool CanTransact(const FSnapshot& Snapshot, FString& EditorIdentity, FString& Error);
	bool Apply(const FSnapshot& Snapshot, const FEntry& Entry, const TArray<UNiagaraScript*>& Scripts,
		const FVector3f& Before, const FVector3f& After, const FString& EditorIdentity, const FObject& Result, FString& Error);
}
