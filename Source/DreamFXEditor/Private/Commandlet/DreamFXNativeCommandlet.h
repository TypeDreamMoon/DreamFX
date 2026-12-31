#pragma once

#include "Commandlets/Commandlet.h"
#include "DreamFXNativeCommandlet.generated.h"

/** A dedicated entry point so older plugins cannot fall back to a regular build. */
UCLASS()
class UDreamFXNativeCommandlet : public UCommandlet
{
	GENERATED_BODY()
public:
	UDreamFXNativeCommandlet();
	virtual int32 Main(const FString& Params) override;
};
