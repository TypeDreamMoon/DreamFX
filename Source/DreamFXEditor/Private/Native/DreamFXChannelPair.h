#pragma once

#include "Native/DreamFXChannelInternal.h"

#if DREAMFX_CHANNEL_API_AVAILABLE

class UNiagaraScript;

namespace UE::DreamFX::Editor::Channel
{
	/** Shared inputs for the standalone particle-spawn modules and their isolated execution. */
	struct FPair
	{
		FDeclaration Decl;
		UNiagaraDataChannelAsset* Channel = nullptr;
		TArray<FNiagaraVariable> Values;
		FString WriterTarget;
		FString ReaderTarget;
		FString ChannelFile;
		FString Digest;

		bool SetPayload(const FJsonObject& Payload, FString& Error);
		bool BuildModule(UNiagaraScript& Script, bool bWriter, FString& Error) const;
		bool CheckModule(UNiagaraScript& Script, bool bWriter, FString& Error) const;
		bool Execute(UNiagaraScript& Writer, UNiagaraScript& Reader, FJsonObject& Result, FString& Error) const;
	};

	bool RunPair(FPair& Pair, const FJsonObject& Request, FJsonObject& Result, FString& Error);
}
#endif
