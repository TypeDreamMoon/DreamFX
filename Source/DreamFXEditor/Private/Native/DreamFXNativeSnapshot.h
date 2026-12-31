#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

class UNiagaraScript;
class UNiagaraSystem;

namespace UE::DreamFX::Editor::NativeScopes
{
	using FObject = TSharedRef<FJsonObject>;

	struct FEntry
	{
		FString Path;
		FString Name;
		FString Kind;
		FString Alias;
		FObject Detail = MakeShared<FJsonObject>();
		// Resolved anew on each call, never kept in a review or returned to clients.
		UNiagaraScript* Script = nullptr;
		UNiagaraScript* StackScript = nullptr;
		FName Parameter;
		FName Module;
	};

	struct FSnapshot
	{
		UNiagaraSystem* System = nullptr;
		TArray<FEntry> Entries;
		FString Stamp;
		FString Context;
		FString Source;
		FString Filename;
		FString FileDigest;
		FString Blocker;
		// An untrusted disk baseline still permits inspection and a transient draft.
		FString DiskBlocker;
		TArray<TSharedPtr<FJsonValue>> Dependencies;
		bool bDirty = false;
		bool bManaged = false;

		void Capture(UNiagaraSystem& InSystem);
		FString Revision(const FString& Path) const;
	};

	FString Compact(const FObject& Value);
	FString Digest(const FString& Value);
}
