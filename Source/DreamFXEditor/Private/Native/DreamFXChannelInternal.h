#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Misc/EngineVersionComparison.h"

#if !UE_VERSION_OLDER_THAN(5, 8, 0) && __has_include("NiagaraDataChannel_Global.h") && __has_include("NiagaraDataChannelFunctionLibrary.h") && __has_include("NiagaraDataChannelAccessor.h")
#define DREAMFX_CHANNEL_API_AVAILABLE 1

#include "NiagaraDataChannel_Global.h"

namespace UE::DreamFX::Editor::Channel
{
	struct FFieldSpec
	{
		FString Name;
		FString Type;
		FNiagaraTypeDefinition Native;
	};

	struct FDeclaration
	{
		FString Package;
		TArray<FFieldSpec> Fields;
		FString Fingerprint() const;
		bool Matches(const UNiagaraDataChannelAsset* Asset, FString& Error) const;
	};

	// Both properties are private. Only write them after checking the reflected storage
	// against the same public types used by Niagara's typed accessors.
	struct FStorage
	{
		FObjectProperty* Channel = nullptr;
		FArrayProperty* Variables = nullptr;
		bool Resolve();
	};

	bool TargetName(const FString& Package, FString& Filename, FString& Error);
	bool TargetAvailable(const FString& Package, FString& Filename, FString& Error);
	bool Probe(const FDeclaration& Decl, UNiagaraDataChannelAsset& Asset, const FJsonObject& Payload, FJsonObject& Result, FString& Error);
	bool Create(const FDeclaration& Decl, const FStorage& Storage, FJsonObject& Result, FString& Error);
	void Describe(const UNiagaraDataChannelAsset& Asset, FJsonObject& Result);
}

#else
#define DREAMFX_CHANNEL_API_AVAILABLE 0
#endif
