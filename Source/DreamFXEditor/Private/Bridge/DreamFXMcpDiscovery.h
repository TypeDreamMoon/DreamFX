#pragma once

#include "CoreMinimal.h"

class FJsonObject;

namespace UE::DreamFX::Editor::Mcp
{
	/** The ticker is a weak handle. Discovery ownership must outlive the last tick. */
	class FDiscovery
	{
	public:
		explicit FDiscovery(const FString& File);
		bool Publish(const TSharedRef<FJsonObject>& Entry, TFunctionRef<bool()> Prepare);
		bool Withdraw();

	private:
		bool CanPublish() const;

		const FString Path;
		const FString MutexName;
		const FString Instance;
		bool bPublished = false;
	};
}
