#pragma once

#include "CoreMinimal.h"
#include "Diff/DreamFXBuildSafetyGate.h"

namespace UE::DreamFX::Editor
{
	/** A review is local to one attempted save. No file on disk grants permission. */
	struct FLossReview
	{
		struct FFile
		{
			FString Extension;
			int64 Size = 0;
			FString Sha1;

			bool operator==(const FFile& Other) const = default;
		};

		FString AssetPath;
		FString PackageFile;
		FString SourceHash;
		FString LossId;
		FString Directory;
		TArray<FFile> Files;

		/** Snapshot all UE package segments. Missing or unreadable headers are never confirmable. */
		static bool ReadPackage(const FString& Header, TArray<FFile>& OutFiles);

		/** Bind the reviewed facts to the actual mount, source, dependencies and original package bytes. */
		bool Identify(const FString& LongName, const FString& SourceFile, const FString& EffectiveSourceHash,
			TArray<FString> Before, TArray<FString> After, const TArray<FBuildSafetyGate::FVerdict>& Losses);

		bool WriteReport(const TCHAR* Decision, const TArray<FBuildSafetyGate::FVerdict>& Losses) const;
		bool Backup() const;
		bool RecordSave() const;
	};
}
