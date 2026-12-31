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

	/** Shared by the actual HTTP response and the final UTF-8 outline budget check. */
	FString EncodeHttp(const FObject& Object);
	/** Project-local response filenames only. Never rewrite source text or object addresses. */
	void RelativizeFiles(const FObject& Response);
	void DescribeWrites(const FObject& Result, const FObject& Response);
	bool FitOutline(const FObject& Envelope, int32 Budget);
	FObject Refuse(const FString& Reason, const FString& Summary);
	int32 Authorize(const FString& Peer, const TMap<FString, TArray<FString>>& Headers, const FString& Token);
	bool IsLoopbackConfig(uint32 Port, FString DefaultAddress, const TArray<FString>& Overrides);
}
