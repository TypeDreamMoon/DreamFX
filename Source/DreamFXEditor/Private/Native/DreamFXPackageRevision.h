#pragma once

#include "CoreMinimal.h"
#include "IO/IoHash.h"

class UPackage;

namespace UE::DreamFX::Editor
{
	// Check the baseline on disk, independently of edits made since the last load/save.
	// The caller decides whether dirty edits are allowed.
	bool HasCurrentSavedPackage(const UPackage* Package, FString& Error);

	// A private save outside a mount does not update UPackage. Capture the revision
	// before a no-replace move, never by adopting the destination's current hash.
	bool ReadStagedPackageHash(const FString& Staged, const FString& PackageName, FIoHash& Hash, FString& Error);
}
