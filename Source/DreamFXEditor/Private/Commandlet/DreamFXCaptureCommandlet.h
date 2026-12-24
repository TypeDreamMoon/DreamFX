#pragma once

#include "CoreMinimal.h"
#include "Commandlets/Commandlet.h"

#include "DreamFXCaptureCommandlet.generated.h"

/** Render a Niagara system into an ordered PNG sequence. See Docs/tools/capture.md. */
UCLASS()
class UDreamFXCaptureCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	UDreamFXCaptureCommandlet();
	virtual int32 Main(const FString& Params) override;
};
