#pragma once

#include "EdGraph/EdGraphPin.h"
#include "Misc/EngineVersionComparison.h"

namespace UE::DreamFX::Editor
{
	inline bool HasDeprecatedGraphPinFlag(const UEdGraphPin& Pin)
	{
#if UE_VERSION_OLDER_THAN(5, 7, 0)
		// The pin did not carry a deprecation bit in 5.6. Orphaned pins
		// are still reported independently by the graph reader.
		return false;
#else
		return Pin.bDeprecated;
#endif
	}
}
