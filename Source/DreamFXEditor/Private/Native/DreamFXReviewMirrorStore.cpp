#include "Native/DreamFXReviewMirrorStore.h"

#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Hash/Blake3.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "SourceFiles/DreamFXPaths.h"

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#elif PLATFORM_UNIX || PLATFORM_MAC
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace UE::DreamFX::Editor::ReviewMirror
{
	namespace
	{
		bool IsSafeSegment(const FString& Segment)
		{
			if (Segment.IsEmpty() || Segment.Contains(TEXT(".")) || Segment.Contains(TEXT(":"))
				|| Segment.Contains(TEXT("\\")) || Segment.TrimStartAndEnd() != Segment
				|| Segment.Len() != FCString::Strlen(*Segment))
			{
				return false;
			}
			// Device names apply even when followed by a review extension.
			const FString Name = Segment.ToUpper();
			return Name != TEXT("CON") && Name != TEXT("PRN") && Name != TEXT("AUX")
				&& Name != TEXT("NUL") && Name != TEXT("CONIN$") && Name != TEXT("CONOUT$")
				&& !(Name.Len() == 4 && (Name.StartsWith(TEXT("COM")) || Name.StartsWith(TEXT("LPT")))
					&& (FChar::IsDigit(Name[3]) || FString(TEXT("¹²³")).Contains(Name.Right(1))));
		}

		bool IsPlainPath(const FString& Path)
		{
#if PLATFORM_WINDOWS
			const DWORD Attributes = ::GetFileAttributesW(*Path);
			if (Attributes != INVALID_FILE_ATTRIBUTES)
			{
				return (Attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
			}
			const DWORD Status = ::GetLastError();
			return Status == ERROR_FILE_NOT_FOUND || Status == ERROR_PATH_NOT_FOUND;
#elif PLATFORM_UNIX || PLATFORM_MAC
			struct stat Info;
			return ::lstat(TCHAR_TO_UTF8(*Path), &Info) == 0 ? !S_ISLNK(Info.st_mode) : errno == ENOENT;
#else
			return false;
#endif
		}

		// FILEWRITE_NoReplaceExisting is only a hint on some platform file backends.
		bool CreateExclusive(const FString& Path, const TArray<uint8>& Bytes)
		{
#if PLATFORM_WINDOWS
			HANDLE File = ::CreateFileW(*Path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (File == INVALID_HANDLE_VALUE) { return false; }
			DWORD Written = 0;
			const bool bOk = ::WriteFile(File, Bytes.GetData(), Bytes.Num(), &Written, nullptr)
				&& Written == static_cast<DWORD>(Bytes.Num());
			return ::CloseHandle(File) && bOk;
#elif PLATFORM_UNIX || PLATFORM_MAC
			const int File = ::open(TCHAR_TO_UTF8(*Path), O_WRONLY | O_CREAT | O_EXCL, 0666);
			if (File < 0) { return false; }
			const bool bOk = ::write(File, Bytes.GetData(), Bytes.Num()) == Bytes.Num();
			return ::close(File) == 0 && bOk;
#else
			return false;
#endif
		}

		bool SafePath(const FString& Root, FString Path)
		{
			// Reject both directory junctions and file symlinks, including dangling links.
			while (FPaths::IsUnderDirectory(Path, Root) && Path != Root)
			{
				if (!IsPlainPath(Path)) { return false; }
				Path = FPaths::GetPath(Path);
			}
			return Path == Root && IsPlainPath(Root);
		}

		TArray<uint8> Encode(const FString& Text)
		{
			const FTCHARToUTF8 Data(*Text, Text.Len());
			TArray<uint8> Bytes;
			Bytes.Append(reinterpret_cast<const uint8*>(Data.Get()), Data.Length());
			return Bytes;
		}

		FString Fingerprint(const TArray<uint8>& Bytes)
		{
			return LexToString(FBlake3::HashBuffer(Bytes.GetData(), Bytes.Num()));
		}

		bool Matches(const FString& File, const TArray<uint8>* Expected)
		{
			if (!Expected) { return !IFileManager::Get().FileExists(*File); }
			TArray<uint8> Bytes;
			return FFileHelper::LoadFileToArray(Bytes, *File) && Bytes == *Expected;
		}

		// The temporary is a new sibling. Never let IFileManager::Move remove a destination first.
		bool Write(const FString& Root, const FString& File, const TArray<uint8>& Bytes,
			const TArray<uint8>* Expected)
		{
			IFileManager& Files = IFileManager::Get();
			const FString Folder = FPaths::GetPath(File);
			if (!SafePath(Root, File) || !Files.MakeDirectory(*Folder, true)
				|| (Expected && Files.IsReadOnly(*File)))
			{
				return false;
			}
			const FString Temp = Folder / (FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp"));
			if (!SafePath(Root, Temp) || !CreateExclusive(Temp, Bytes))
			{
				return false;
			}
			ON_SCOPE_EXIT
			{
				if (Files.FileExists(*Temp) && SafePath(Root, Temp) && Matches(Temp, &Bytes))
				{
					Files.Delete(*Temp, false, false, true);
				}
			};
			if (!Matches(Temp, &Bytes) || !SafePath(Root, File) || !Matches(File, Expected)) { return false; }
#if PLATFORM_WINDOWS
			const DWORD Flags = MOVEFILE_WRITE_THROUGH | (Expected ? MOVEFILE_REPLACE_EXISTING : 0);
			if (!::MoveFileExW(*Temp, *File, Flags)) { return false; }
#elif PLATFORM_UNIX || PLATFORM_MAC
			if (Expected ? ::rename(TCHAR_TO_UTF8(*Temp), TCHAR_TO_UTF8(*File)) != 0
				: ::link(TCHAR_TO_UTF8(*Temp), TCHAR_TO_UTF8(*File)) != 0) { return false; }
#else
			return false;
#endif
			return SafePath(Root, File) && Matches(File, &Bytes);
		}
	}

	bool IsPackage(const FString& Package)
	{
		if (!FPackageName::IsValidLongPackageName(Package) || Package.Contains(TEXT("//"))
			|| Package.EndsWith(TEXT("/"))) { return false; }
		TArray<FString> Parts;
		Package.ParseIntoArray(Parts, TEXT("/"));
		return Parts.Num() >= 2 && !Parts.ContainsByPredicate([](const FString& Part) { return !IsSafeSegment(Part); });
	}

	bool IsSelected(const FString& Package, const TArray<FString>& Directories)
	{
		for (const FString& Directory : Directories)
		{
			if (IsPackage(Directory + TEXT("/_")) && Package.StartsWith(Directory + TEXT("/")))
			{
				return true;
			}
		}
		return false;
	}

	bool FStore::Publish(const FString& Package, const FString& Text, const TSharedRef<FJsonObject>& Result,
		FString& Error, bool bMoved) const
	{
		Error.Reset();
		Result->SetStringField(TEXT("status"), TEXT("refused"));
		if (!IsPackage(Package) || Text.IsEmpty() || Root.IsEmpty() || FPaths::IsRelative(Root))
		{
			Error = TEXT("Review requires a mounted, portable long package name and non-empty snapshot.");
			return false;
		}
		for (const FSourceRoot& Source : FDreamFXPaths::GetSourceRoots())
		{
			if (FPaths::IsSamePath(Source.Directory, Root) || FPaths::IsUnderDirectory(Root, Source.Directory)
				|| FPaths::IsUnderDirectory(Source.Directory, Root))
			{
				Error = TEXT("DreamFXReview must be separate from every source root.");
				return false;
			}
		}

		const FString Relative = Package.Mid(1) + TEXT(".review.json");
		const FString File = Root / Relative;
		const FString Local = Root / TEXT(".local") / Relative;
		const FString State = Local + TEXT(".last");
		const FString Lock = Local + TEXT(".lock");
		Result->SetStringField(TEXT("path"), File);
		if (!SafePath(Root, File) || !SafePath(Root, State) || !SafePath(Root, Lock))
		{
			Error = TEXT("Review path is linked, inaccessible or outside the review root.");
			return false;
		}
		IFileManager& Files = IFileManager::Get();
		const TArray<uint8> Incoming = Encode(Text);
		const FString Hash = Fingerprint(Incoming);
		Result->SetStringField(TEXT("digest"), Hash);
		const TArray<uint8> Owner = Encode(FGuid::NewGuid().ToString());
		if (!Files.MakeDirectory(*FPaths::GetPath(Lock), true)
			|| !CreateExclusive(Lock, Owner))
		{
			Error = TEXT("Review path locked or unwritable: ") + Lock;
			return false;
		}
		ON_SCOPE_EXIT
		{
			if (SafePath(Root, Lock) && Matches(Lock, &Owner)) { Files.Delete(*Lock, false, false, true); }
		};

		const bool bHadFile = Files.FileExists(*File);
		const bool bHadState = Files.FileExists(*State);
		TArray<uint8> Current, Last;
		if ((bHadFile && !FFileHelper::LoadFileToArray(Current, *File))
			|| (bHadState && !FFileHelper::LoadFileToArray(Last, *State)))
		{
			Error = TEXT("Cannot read existing review or local baseline.");
			return false;
		}
		// Bind the state to the exact package spelling, including case. A fresh checkout can only
		// establish ownership when the checked-out file already matches the live asset byte for byte.
		const auto Record = [&Package](const FString& Digest) { return Encode(Package + TEXT("\n") + Digest + TEXT("\n")); };
		if ((bMoved && bHadFile && Current != Incoming)
			|| (bHadState ? (!bHadFile || Last != Record(Fingerprint(Current))) : (bHadFile && Current != Incoming)))
		{
			const FString Candidate = Local + TEXT(".") + Hash + TEXT(".incoming");
			Result->SetStringField(TEXT("status"), TEXT("conflict"));
			Error = TEXT("Conflicting move, external change, deletion or unknown ownership. Review location: ") + File;
			if (SafePath(Root, Candidate) && (Files.FileExists(*Candidate)
				? Matches(Candidate, &Incoming) : Write(Root, Candidate, Incoming, nullptr)))
			{
				Result->SetStringField(TEXT("incoming"), Candidate);
				Error += TEXT(". Compare with ") + Candidate;
			}
			else { Error += TEXT(". Could not preserve an incoming copy."); }
			return false;
		}

		const bool bChanged = !bHadFile || Current != Incoming;
		if (bChanged && !Write(Root, File, Incoming, bHadFile ? &Current : nullptr))
		{
			Error = TEXT("Cannot publish review. Recheck permissions and concurrent changes.");
			return false;
		}
		if ((!bHadState || bChanged) && (!Matches(File, &Incoming)
			|| !Write(Root, State, Record(Hash), bHadState ? &Last : nullptr)))
		{
			Error = TEXT("Review published but local baseline could not be verified or recorded. Inspect ") + State;
			return false;
		}
		Result->SetStringField(TEXT("status"), bChanged ? TEXT("written") : TEXT("unchanged"));
		return true;
	}
}
