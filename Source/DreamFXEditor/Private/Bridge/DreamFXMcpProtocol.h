#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

namespace UE::DreamFX::Editor::Mcp
{
	using FObject = TSharedRef<FJsonObject>;

	/** Pure protocol adapter. No listener, discovery file, editor launch or fallback transport. */
	struct FSession
	{
		bool bHost = false;
		bool bAllowWrites = false;

		FObject Hello() const;
		FObject Call(const FObject& Body, int32& Code);
		FObject Poll(const FString& JobId, bool bCancel, int32& Code);
		void RunPending();
		bool IsBusy() const { return !Pending.IsEmpty(); }

	private:
		struct FJob
		{
			FString Id;
			FString State;
			TSharedPtr<FJsonObject> Request;
			TSharedPtr<FJsonObject> Result;
		};
		TArray<FJob> Jobs;
		FString Pending;
	};

	FObject Refuse(const FString& Reason, const FString& Summary);
	int32 Authorize(const FString& Peer, const TMap<FString, TArray<FString>>& Headers, const FString& Token);
	bool IsLoopbackConfig(uint32 Port, FString DefaultAddress, const TArray<FString>& Overrides);
}
