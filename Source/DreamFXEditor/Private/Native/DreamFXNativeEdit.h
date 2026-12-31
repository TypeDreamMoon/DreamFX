#pragma once

#include "Native/DreamFXNativeSnapshot.h"

namespace UE::DreamFX::Editor::NativeScopes
{
	bool Edit(const FObject& Request, const FObject& Result, const FSnapshot& Snapshot, const FEntry& Entry, FString& Error);
}
