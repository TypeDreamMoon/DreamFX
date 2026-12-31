#include "Native/DreamFXPackageRevision.h"

#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/PackagePath.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"
#include "UObject/PackageFileSummary.h"

namespace UE::DreamFX::Editor
{
	// Match UE's editor save range: the hash slot was zero and a payload trailer
	// (if present) was outside the range. Never buffer an entire dependency.
	static bool VerifyPackageBytes(FArchive& Reader, const FPackageFileSummary& Header)
	{
		const int64 End = Header.PayloadTocOffset > 0 ? Header.PayloadTocOffset : Reader.TotalSize();
		const int64 Slot = Header.GetSavedHashRelativeOffset();
		constexpr int64 BlockSize = 64 * 1024;
		if (End < Header.TotalHeaderSize || End > Reader.TotalSize() || Slot < 0
			|| Slot + int64(sizeof(FIoHash)) > FMath::Min(BlockSize, End)) { return false; }

		Reader.Seek(0);
		FIoHashBuilder Builder;
		TArray<uint8> Buffer;
		Buffer.SetNumUninitialized(int32(BlockSize));
		for (int64 Start = 0; Start < End; Start += BlockSize)
		{
			const int64 Size = FMath::Min(BlockSize, End - Start);
			Reader.Serialize(Buffer.GetData(), Size);
			if (Reader.IsError()) { return false; }
			if (!Start) { FMemory::Memzero(Buffer.GetData() + Slot, sizeof(FIoHash)); }
			Builder.Update(Buffer.GetData(), Size);
		}
		return Builder.Finalize() == Header.GetSavedHash();
	}

	static bool CheckPackageRevision(const FString& File, const FString& Name, const UPackage* Loaded,
		FIoHash& Hash, FString& Error)
	{
		auto Fail = [&](const FString& Reason)
		{
			Error = Name + TEXT(": ") + Reason;
			return false;
		};
		// A current header cannot establish which standalone segments the editor
		// loaded before our first observation. Keep them available for inspection.
		IFileManager& Files = IFileManager::Get();
		const FString Base = FPaths::GetBaseFilename(File, false);
		for (const TCHAR* Suffix : { TEXT(".uexp"), TEXT(".ubulk"), TEXT(".uptnl"), TEXT(".m.ubulk"), TEXT(".upayload") })
		{
			const FString Segment = Base + Suffix;
			if (Files.FileExists(*Segment) || Files.DirectoryExists(*Segment))
			{
				return Fail(FString(TEXT("Cannot establish the loaded revision of package sidecar ")) + Suffix);
			}
		}
		TUniquePtr<FArchive> Reader(Files.CreateFileReader(*File, FILEREAD_Silent));
		if (!Reader || Reader->TotalSize() < 32) { return Fail(TEXT("Missing, unreadable or truncated saved package.")); }
		FPackageFileSummary Header;
		*Reader << Header;
		if (Reader->IsError() || uint32(Header.Tag) != PACKAGE_FILE_TAG || !Header.IsFileVersionValid()
			|| Header.IsFileVersionTooOld() || Header.IsFileVersionTooNew() || Header.TotalHeaderSize < Reader->Tell()
			|| Header.TotalHeaderSize > Reader->TotalSize() || Header.GetSavedHash().IsZero())
		{
			return Fail(TEXT("Invalid package summary or missing saved revision."));
		}
		if (Loaded && Header.GetSavedHash() != Loaded->GetSavedHash())
		{
			return Fail(TEXT("Disk revision differs from the loaded package. Preserve any edits, reload and review again."));
		}
		if (Header.GetFileVersionUE() >= EUnrealEngineObjectUE5Version::PACKAGE_SAVED_HASH)
		{
			if (!VerifyPackageBytes(*Reader, Header)) { return Fail(TEXT("Package bytes do not match the saved hash.")); }
		}
		// Legacy stock Niagara modules store a per-save GUID in the hash field.
		// They have no content hash to recompute. Require the loaded size as well.
		else if (!Loaded || Loaded->GetFileSize() != Reader->TotalSize())
		{
			return Fail(TEXT("Cannot verify the legacy package revision and size."));
		}
		if (!Loaded && Header.PackageName != Name) { return Fail(TEXT("Staged package name mismatch.")); }
		Hash = Header.GetSavedHash();
		return true;
	}

	bool HasCurrentSavedPackage(const UPackage* Package, FString& Error)
	{
		Error.Reset();
		if (!IsValid(Package)) { Error = TEXT("No live package to compare with disk."); return false; }
		const FString Name = Package->GetName();
		const FPackagePath& Loaded = Package->GetLoadedPath();
		FString Expected, File;
		if (!Loaded.IsMountedPath() || !FPackageName::TryConvertLongPackageNameToFilename(Name, Expected,
				FPackageName::GetAssetPackageExtension()) || !FPackageName::DoesPackageExist(Name, &File)
			|| !FPaths::IsSamePath(Expected, File) || !FPaths::IsSamePath(Expected, Loaded.GetLocalFullPath()))
		{
			Error = Name + TEXT(": Missing mounted asset or loaded path differs from its current mount.");
			return false;
		}
		FIoHash Hash;
		return CheckPackageRevision(File, Name, Package, Hash, Error);
	}

	bool ReadStagedPackageHash(const FString& Staged, const FString& PackageName, FIoHash& Hash, FString& Error)
	{
		return CheckPackageRevision(Staged, PackageName, nullptr, Hash, Error);
	}
}
