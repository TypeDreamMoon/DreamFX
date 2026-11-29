#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "DreamFXParser.h"
#include "Generation/DreamFXGenerator.h"
#include "Generation/DreamFXProvenance.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Internationalization/Regex.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "NiagaraSystem.h"
#include "SourceFiles/DreamFXPaths.h"
#include "UObject/GCObjectScopeGuard.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::ProvenancePortabilityTests
{
	FString WithoutTrailingSlash(FString Path)
	{
		FPaths::NormalizeDirectoryName(Path);
		return Path;
	}

	/** The directories that must never appear in a generated asset, absolute, in both slash spellings. */
	TArray<FString> MachineDirectories()
	{
		TArray<FString> Directories;
		for (const FString& Directory : {
			FPaths::ProjectDir(), FPaths::EngineDir(), FPaths::RootDir(),
			FString(FPlatformProcess::UserHomeDir()), FString(FPlatformProcess::UserDir()), FString(FPlatformProcess::UserTempDir()) })
		{
			FString Full = WithoutTrailingSlash(FPaths::ConvertRelativePathToFull(Directory));
			// A bare drive ("C:") would match every drive-letter path, which the pattern check covers.
			if (Full.Len() <= 3) { continue; }
			Directories.AddUnique(Full);
			Directories.AddUnique(Full.Replace(TEXT("/"), TEXT("\\")));
		}
		return Directories;
	}

	/** Why a metadata value names this machine, or empty. */
	FString FindMachinePath(const FString& Value, const TArray<FString>& Directories)
	{
		// "C:/", "d:\" -- a drive anywhere in the value, not only at its start: the plan digest is JSON.
		const FRegexPattern DrivePattern(TEXT("(^|[^A-Za-z0-9])[A-Za-z]:[\\\\/]"));
		FRegexMatcher Matcher(DrivePattern, Value);
		if (Matcher.FindNext())
		{
			return TEXT("a drive-letter path");
		}
		for (const FString& Directory : Directories)
		{
			if (Value.Contains(Directory, ESearchCase::IgnoreCase))
			{
				return FString::Printf(TEXT("'%s'"), *Directory);
			}
		}
		return FString();
	}

	/** A saved package stores a string as ANSI when it can and as UTF-16 when it cannot; look for both. */
	bool FileContains(const TArray<uint8>& LoweredBytes, const FString& Needle)
	{
		const FString Lowered = Needle.ToLower();
		TArray<uint8> Ansi;
		TArray<uint8> Wide;
		for (const TCHAR Character : Lowered)
		{
			Ansi.Add(uint8(Character & 0xFF));
			Wide.Add(uint8(Character & 0xFF));
			Wide.Add(uint8((Character >> 8) & 0xFF));
		}
		auto Contains = [&LoweredBytes](const TArray<uint8>& Pattern)
		{
			if (Pattern.IsEmpty() || Pattern.Num() > LoweredBytes.Num()) { return false; }
			for (int32 Start = 0; Start + Pattern.Num() <= LoweredBytes.Num(); ++Start)
			{
				if (FMemory::Memcmp(LoweredBytes.GetData() + Start, Pattern.GetData(), Pattern.Num()) == 0) { return true; }
			}
			return false;
		};
		return Contains(Ansi) || Contains(Wide);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXProvenanceNoMachinePaths,
	"DreamFX.Regression.Provenance.NoMachinePaths",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXProvenanceNoMachinePaths::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::ProvenancePortabilityTests;

	const TArray<FSourceRoot>& Roots = FDreamFXPaths::GetSourceRoots();
	if (!TestTrue(TEXT("test host has source roots"), !Roots.IsEmpty())) { return false; }
	const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString ProjectDir = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());

	struct FCase
	{
		const TCHAR* What;
		FString File;
		FString ExpectedRoot;
		FString ExpectedRelativePath;
		bool bResolves;
	};
	TArray<FCase> Cases;
	Cases.Add({ TEXT("a source in a DFX root"), Roots[0].Directory / TEXT("DreamFXAutomation") / Id / TEXT("NS_Portable.dfs"),
		Roots[0].RootToken.IsEmpty() ? FString(TEXT("Game")) : Roots[0].RootToken,
		FString(TEXT("DreamFXAutomation/")) + Id + TEXT("/NS_Portable.dfs"), true });
	Cases.Add({ TEXT("a source in the project, outside every DFX root"),
		FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("DreamFXAutomation") / Id / TEXT("NS_Portable.dfs")),
		FProvenance::ProjectRootName, FString(TEXT("Saved/DreamFXAutomation/")) + Id + TEXT("/NS_Portable.dfs"), true });
	const FString OutsideFile = FPaths::ConvertRelativePathToFull(
		FString(FPlatformProcess::UserTempDir()) / (TEXT("DreamFXAutomation_") + Id) / TEXT("NS_Portable.dfs"));
	if (FPaths::IsUnderDirectory(OutsideFile, ProjectDir))
	{
		AddInfo(TEXT("The user temp directory is inside the project; the outside-the-project case is skipped."));
	}
	else
	{
		// Under the user profile on purpose: the path most likely to carry a user name.
		Cases.Add({ TEXT("a source outside the project"), OutsideFile, FString(), TEXT("NS_Portable.dfs"), false });
	}

	const TArray<FString> Directories = MachineDirectories();
	for (const FCase& Case : Cases)
	{
		const FString AssetName = FString::Printf(TEXT("DreamFXAutomation/Portable_%s_%d"), *Id, int32(&Case - Cases.GetData()));
		const FString AssetFile = FPackageName::LongPackageNameToFilename(TEXT("/Game/") + AssetName, FPackageName::GetAssetPackageExtension());
		if (!TestFalse(TEXT("unique fixture must not overwrite an asset"), IFileManager::Get().FileExists(*AssetFile))) { return false; }
		ON_SCOPE_EXIT { IFileManager::Get().Delete(*AssetFile, false, true); };

		const FString Text = FString::Printf(TEXT("System(Name=\"%s\",Root=\"Game\") { Emitter E {} }"), *AssetName);
		if (!TestTrue(FString::Printf(TEXT("%s: source written"), Case.What), FFileHelper::SaveStringToFile(Text, *Case.File,
			FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))) { return false; }
		ON_SCOPE_EXIT
		{
			// Only what this case created: the file, its GUID directory, and a DreamFXAutomation folder
			// left empty. Never the directory above that -- for the last case it is the user temp folder.
			IFileManager::Get().Delete(*Case.File, false, true);
			const FString Directory = FPaths::GetPath(Case.File);
			IFileManager::Get().DeleteDirectory(*Directory, false, false);
			const FString Parent = FPaths::GetPath(Directory);
			if (FPaths::GetCleanFilename(Parent) == TEXT("DreamFXAutomation"))
			{
				IFileManager::Get().DeleteDirectory(*Parent, false, false);
			}
		};

		FDocument Document;
		FDiagnosticSink Diagnostics;
		if (!TestTrue(FString::Printf(TEXT("%s: source parses"), Case.What), FParser::ParseText(Text, Case.File, Document, Diagnostics)))
		{
			AddError(Diagnostics.FormatAll()); return false;
		}
		FGenerateOptions Options;
		Options.bSave = true;
		const FGenerateResult Result = FGenerator::Generate(Document, Options, Diagnostics);
		if (!TestTrue(FString::Printf(TEXT("%s: builds"), Case.What), Result.bSucceeded && Result.System != nullptr))
		{
			AddError(Diagnostics.FormatAll()); return false;
		}
		FGCObjectScopeGuard SystemGuard(Result.System);

		FProvenanceStamp Stamp;
		if (!TestTrue(FString::Printf(TEXT("%s: provenance recorded"), Case.What), FProvenance::Read(Result.System, Stamp))) { return false; }
		TestEqual(FString::Printf(TEXT("%s: root"), Case.What), Stamp.SourceRoot, Case.ExpectedRoot);
		TestEqual(FString::Printf(TEXT("%s: root-relative path"), Case.What), Stamp.SourceRelativePath, Case.ExpectedRelativePath);
		TestTrue(FString::Printf(TEXT("%s: no absolute path in the stamp"), Case.What), Stamp.LegacySourceFullPath.IsEmpty());
		TestTrue(FString::Printf(TEXT("%s: the stamp names a source"), Case.What), Stamp.HasSourceLocation());
		TestTrue(FString::Printf(TEXT("%s: the location is current"), Case.What), FProvenance::IsSourceLocationCurrent(Result.System, Case.File));

		// Every value in the package's metadata, not only the keys DreamFX knows it writes.
		const FMetaData& MetaData = Result.System->GetOutermost()->GetMetaData();
		int32 Values = 0;
		auto CheckValues = [&](const TMap<FName, FString>& Map)
		{
			for (const TPair<FName, FString>& Entry : Map)
			{
				++Values;
				const FString Why = FindMachinePath(Entry.Value, Directories);
				TestTrue(FString::Printf(TEXT("%s: metadata %s holds no path of this machine (%s: %s)"), Case.What,
					*Entry.Key.ToString(), *Why, *Entry.Value.Left(200)), Why.IsEmpty());
			}
		};
		for (const TPair<FSoftObjectPath, TMap<FName, FString>>& Object : MetaData.ObjectMetaDataMap) { CheckValues(Object.Value); }
		CheckValues(MetaData.RootMetaDataMap);
		TestTrue(FString::Printf(TEXT("%s: the stamp was found in the metadata"), Case.What), Values >= 4);

		// And the saved file, whatever wrote into it.
		TArray<uint8> Bytes;
		if (TestTrue(FString::Printf(TEXT("%s: saved asset read"), Case.What), FFileHelper::LoadFileToArray(Bytes, *AssetFile)))
		{
			for (uint8& Byte : Bytes) { if (Byte >= 'A' && Byte <= 'Z') { Byte += 'a' - 'A'; } }
			TArray<FString> Needles = Directories;
			Needles.Add(FPaths::GetPath(Case.File));
			for (const FString& Needle : Needles)
			{
				TestFalse(FString::Printf(TEXT("%s: saved asset does not contain '%s'"), Case.What, *Needle), FileContains(Bytes, Needle));
			}
		}

		// Resolving the stored location finds the source again, on this machine, at use time.
		FString Resolved;
		const bool bResolved = FProvenance::ResolveSourceFile(Stamp, Resolved);
		TestEqual(FString::Printf(TEXT("%s: the stored location resolves"), Case.What), bResolved, Case.bResolves);
		if (bResolved)
		{
			TestTrue(FString::Printf(TEXT("%s: it resolves to the source (%s)"), Case.What, *Resolved), FPaths::IsSamePath(Resolved, Case.File));
		}
	}
	return true;
}

#endif
