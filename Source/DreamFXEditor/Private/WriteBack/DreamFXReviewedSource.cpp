#include "WriteBack/DreamFXReviewedSource.h"

#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#endif

namespace UE::DreamFX::Editor
{
	namespace ReviewedSource
	{
		TArray<uint8> Encode(const FString& Text, const TArray<uint8>& Original)
		{
			TArray<uint8> Out;
			if (Original.Num() >= 2 && ((Original[0] == 0xff && Original[1] == 0xfe)
				|| (Original[0] == 0xfe && Original[1] == 0xff)))
			{
				Out.Append(Original.GetData(), 2);
				const bool bBigEndian = Original[0] == 0xfe;
				const auto Units = StringCast<UTF16CHAR>(*Text, Text.Len());
				for (int32 Index = 0; Index < Units.Length(); ++Index)
				{
					const uint16 Unit = Units.Get()[Index];
					Out.Add(static_cast<uint8>(bBigEndian ? Unit >> 8 : Unit));
					Out.Add(static_cast<uint8>(bBigEndian ? Unit : Unit >> 8));
				}
			}
			else
			{
				if (Original.Num() >= 3 && Original[0] == 0xef && Original[1] == 0xbb && Original[2] == 0xbf)
				{
					Out.Append(Original.GetData(), 3);
				}
				const FTCHARToUTF8 Utf8(*Text, Text.Len());
				Out.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
			}
			return Out;
		}

		bool Publish(const FString& File, const FString& Temp)
		{
			// IFileManager::Move can delete the destination before attempting a move. Use a
			// same-directory rename which either replaces the old file or leaves it in place.
#if PLATFORM_WINDOWS
			return ::MoveFileExW(*Temp, *File, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
			return FPlatformFileManager::Get().GetPlatformFile().MoveFile(*File, *Temp);
#endif
		}
	}

	bool FReviewedSource::Load(const FString& File, FString& Error)
	{
		*this = {};
		Error.Reset();
		TArray<uint8> Loaded;
		if (!FFileHelper::LoadFileToArray(Loaded, *File))
		{
			Error = FString::Printf(TEXT("Cannot read '%s'."), *File);
			return false;
		}
		FString Decoded;
		if (!Loaded.IsEmpty())
		{
			FFileHelper::BufferToString(Decoded, Loaded.GetData(), Loaded.Num());
		}
		if (Decoded.Len() != FCString::Strlen(*Decoded) || ReviewedSource::Encode(Decoded, Loaded) != Loaded)
		{
			Error = FString::Printf(TEXT("Cannot preserve the encoding of '%s'. Use UTF-8 or UTF-16 with a BOM."), *File);
			return false;
		}
		Path = FPaths::ConvertRelativePathToFull(File);
		Text = MoveTemp(Decoded);
		Bytes = MoveTemp(Loaded);
		return true;
	}

	bool FReviewedSource::IsCurrent() const
	{
		TArray<uint8> Current;
		return !Path.IsEmpty() && FFileHelper::LoadFileToArray(Current, *Path) && Current == Bytes;
	}

	bool FReviewedSource::Save(const FString& NewText, const FString& BackupFile, FString& Error) const
	{
		Error.Reset();
		if (!IsCurrent())
		{
			Error = TEXT("Source changed or disappeared. Reload and review the changes.");
			return false;
		}
		if (NewText.Equals(Text, ESearchCase::CaseSensitive))
		{
			return true;
		}
		IFileManager& Files = IFileManager::Get();
		if (Files.IsReadOnly(*Path))
		{
			Error = FString::Printf(TEXT("'%s' is read-only. Check it out before saving."), *Path);
			return false;
		}
		const FString Temp = Path + TEXT(".") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp");
		const TArray<uint8> Encoded = ReviewedSource::Encode(NewText, Bytes);
		ON_SCOPE_EXIT { Files.Delete(*Temp, false, false, true); };
		if (!FFileHelper::SaveArrayToFile(Encoded, *Temp, &Files, FILEWRITE_NoReplaceExisting))
		{
			Error = FString::Printf(TEXT("Cannot stage changes beside '%s'."), *Path);
			return false;
		}
		TArray<uint8> Backup;
		if (BackupFile.IsEmpty() || Files.FileExists(*BackupFile) || !Files.MakeDirectory(*FPaths::GetPath(BackupFile), true)
			|| !FFileHelper::SaveArrayToFile(Bytes, *BackupFile, &Files, FILEWRITE_NoReplaceExisting)
			|| !FFileHelper::LoadFileToArray(Backup, *BackupFile) || Backup != Bytes)
		{
			Error = FString::Printf(TEXT("Cannot create and verify a new backup at '%s'. Source unchanged."), *BackupFile);
			return false;
		}
		if (!IsCurrent() || !ReviewedSource::Publish(Path, Temp))
		{
			Error = FString::Printf(TEXT("'%s' changed or could not be replaced. Reload and review the changes."), *Path);
			return false;
		}
		return true;
	}
}
