#pragma once

#include "Misc/EngineVersionComparison.h"
#include "UObject/UObjectHash.h"

namespace UE::DreamFX::Editor::ObjectTraversal
{
	// The outer and package visitors both accepted a bool before the 5.8 flags API.
#if UE_VERSION_OLDER_THAN(5, 8, 0)
	inline constexpr bool Direct = false;
	inline constexpr bool Nested = true;
#else
	inline constexpr auto Direct = EGetObjectsFlags::None;
	inline constexpr auto Nested = EGetObjectsFlags::IncludeNestedObjects;
#endif
}
