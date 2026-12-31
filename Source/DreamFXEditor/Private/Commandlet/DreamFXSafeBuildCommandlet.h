#pragma once

#include "Commandlet/DreamFXCommandlet.h"

#include "DreamFXSafeBuildCommandlet.generated.h"

/**
 * Capability boundary for the build driver. An editor binary predating reviewed
 * saves cannot resolve this entry point. In particular it never gets to interpret
 * the caller's ordinary -Force as permission to drop asset data.
 * Keep the implementation shared with direct -run=DreamFX invocations.
 */
UCLASS()
class UDreamFXSafeBuildCommandlet : public UDreamFXCommandlet
{
	GENERATED_BODY()
};
