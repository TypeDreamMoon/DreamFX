#pragma once

#include "CoreMinimal.h"

namespace UE::DreamFX::Editor
{
	/** .dfe and System parent dependencies, including transitive source-parent chains. */
	class FSourceDependencyIndex
	{
	public:
		void Refresh(const TArray<FString>& SourceFiles);
		void FindDependents(const TArray<FString>& ChangedFiles, TSet<FString>& OutSources) const;
		/** Includes unresolved candidates: deleting and later recreating a dependency remains observable. */
		void GetReferencedFiles(TArray<FString>& OutFiles) const;
		/** Sources for which a new reverse lookup cannot rule out a parent. Safety checks only. */
		const TSet<FString>& GetUncertainParents() const { return UncertainParents; }
		void Reset() { DependenciesBySource.Reset(); TrackedSources.Reset(); UncertainParents.Reset(); }

	private:
		TMap<FString, TArray<FString>> DependenciesBySource;
		TSet<FString> TrackedSources;
		TSet<FString> UncertainParents;
	};
}
