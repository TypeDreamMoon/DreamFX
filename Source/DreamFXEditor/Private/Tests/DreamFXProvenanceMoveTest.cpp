#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Misc/FileHelper.h"
#include "DreamFXParser.h"
#include "DreamFXSupportTestPackages.h"
#include "Generation/DreamFXGenerator.h"
#include "Generation/DreamFXModuleGenerator.h"
#include "Generation/DreamFXProvenance.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "SourceFiles/DreamFXPaths.h"
#include "UObject/GCObjectScopeGuard.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXSourceMoveRegression,
	"DreamFX.Regression.Provenance.SourceMove",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXSourceMoveRegression::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	const TArray<FSourceRoot>& Roots = FDreamFXPaths::GetSourceRoots();
	if (!TestTrue(TEXT("test host has source roots"), !Roots.IsEmpty())) { return false; }
	const FString ExpectedRoot = Roots[0].RootToken.IsEmpty() ? FString(TEXT("Game")) : Roots[0].RootToken;
	const TCHAR* const LegacyKey = TEXT("DreamFX.SourceFullPath");
	for (bool bModule : { false, true })
	{
		const FString Extension = bModule ? TEXT("dfm") : TEXT("dfs");
		const FString FixtureName = TEXT("DreamFXSourceMove_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString Folder = Roots[0].Directory / FixtureName;
		if (!TestFalse(TEXT("private source directory"), IFileManager::Get().DirectoryExists(*Folder))) { return false; }
		const FString OriginalPath = Folder / (TEXT("Original.") + Extension);
		const FString MovedPath = Folder / TEXT("Moved") / (TEXT("Renamed.") + Extension);
		const FString AssetName = TEXT("DreamFXAutomation/Move_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString PackageName = TEXT("/Game/") + AssetName;
		const FString AssetFile = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
		if (!TestTrue(TEXT("unique fixture must not overwrite an asset"),
			!IFileManager::Get().FileExists(*AssetFile) && !FindPackage(nullptr, *PackageName))) { return false; }
		SupportTests::FCreatedPackages Owned(*this, TEXT("/Game/DreamFXAutomation/"));
		const FString Text = bModule
			? FString::Printf(TEXT("Module(Name=\"%s\",Root=\"Game\") { Settings={Usage=ParticleUpdate;} Body={Particles.SpriteRotation=1.0;} }"), *AssetName)
			: FString::Printf(TEXT("System(Name=\"%s\",Root=\"Game\") { Emitter E {} }"), *AssetName);
		FDocument Document;
		FDiagnosticSink Diagnostics;
		if (!TestTrue(TEXT("source parses"), FParser::ParseText(Text, OriginalPath, Document, Diagnostics)))
		{
			AddError(Diagnostics.FormatAll()); return false;
		}
		FGenerateOptions Options;
		// Standalone-module lookup loads saved packages. Exercise the same path as an ordinary CLI
		// build rather than relying on an unsaved object that cannot subsequently be verified.
		Options.bSave = true;
		auto Generate = [&](bool& bSkipped) -> UObject*
		{
			const bool bExisting = Owned.Saved.Contains(PackageName);
			if (bExisting && !Owned.Unchanged(PackageName)) { return nullptr; }
			Diagnostics.Reset();
			if (bModule)
			{
				const FModuleGenerateResult Result = FModuleGenerator::Generate(Document, Options, Diagnostics);
				bSkipped = Result.bSkipped;
				if (!Result.bSucceeded) { AddError(Diagnostics.FormatAll()); return nullptr; }
				if (!bSkipped && !Options.bVerifyOnly && !Owned.Record(PackageName, bExisting)) { return nullptr; }
				return Result.Script;
			}
			const FGenerateResult Result = FGenerator::Generate(Document, Options, Diagnostics);
			bSkipped = Result.bSkipped;
			if (!Result.bSucceeded) { AddError(Diagnostics.FormatAll()); return nullptr; }
			if (!bSkipped && !Options.bVerifyOnly && !Owned.Record(PackageName, bExisting)) { return nullptr; }
			return Result.System;
		};
		bool bSkipped = false;
		UObject* Asset = Generate(bSkipped);
		if (!TestNotNull(TEXT("original asset generated"), Asset)) { return false; }
		FGCObjectScopeGuard AssetGuard(Asset);
		FProvenanceStamp OriginalStamp;
		TestTrue(TEXT("original provenance recorded"), FProvenance::Read(Asset, OriginalStamp));
		TestEqual(TEXT("original root recorded"), OriginalStamp.SourceRoot, ExpectedRoot);
		TestEqual(TEXT("original root-relative path recorded"), OriginalStamp.SourceRelativePath,
			FixtureName / TEXT("Original.") + Extension);
		TestTrue(TEXT("no absolute path recorded"), OriginalStamp.LegacySourceFullPath.IsEmpty()
			&& !Asset->GetOutermost()->GetMetaData().HasValue(Asset, LegacyKey));
		TestTrue(TEXT("same location is current"), FProvenance::IsSourceLocationCurrent(Asset, OriginalPath));
		Document.SourceFilePath = MovedPath;
		TestFalse(TEXT("moved source is not current"), FProvenance::IsSourceLocationCurrent(Asset, MovedPath));

		Options.bVerifyOnly = true;
		const FMD5Hash BeforeVerify = FMD5Hash::HashFile(*AssetFile);
		if (!Generate(bSkipped)) { return false; }
		FProvenanceStamp VerifyStamp;
		FProvenance::Read(Asset, VerifyStamp);
		TestEqual(TEXT("verify does not rewrite provenance"), VerifyStamp.SourceRelativePath, OriginalStamp.SourceRelativePath);
		TestTrue(TEXT("verify leaves saved asset bytes unchanged"), FMD5Hash::HashFile(*AssetFile) == BeforeVerify);

		Options.bVerifyOnly = false;
		TestTrue(TEXT("move rebuild retains asset identity"), Generate(bSkipped) == Asset);
		TestFalse(TEXT("unchanged text at a new location must not skip"), bSkipped);
		FProvenanceStamp MovedStamp;
		TestTrue(TEXT("moved provenance recorded"), FProvenance::Read(Asset, MovedStamp));
		TestTrue(TEXT("ordinary build persists the new source path"), FMD5Hash::HashFile(*AssetFile) != BeforeVerify);
		TestEqual(TEXT("relative path refreshed"), MovedStamp.SourceRelativePath, FixtureName / TEXT("Moved/Renamed.") + Extension);
		TestEqual(TEXT("root unchanged by the move"), MovedStamp.SourceRoot, ExpectedRoot);
		TestEqual(TEXT("source contents remain identical"), MovedStamp.SourceHash, OriginalStamp.SourceHash);
		TestTrue(TEXT("following unchanged build keeps asset"), Generate(bSkipped) == Asset);
		TestTrue(TEXT("following unchanged build skips"), bSkipped);

		if (!TestTrue(TEXT("moved source written for resolution"), FFileHelper::SaveStringToFile(Text, *MovedPath,
			FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), FILEWRITE_NoReplaceExisting))) { return false; }
		const FMD5Hash SourceHash = FMD5Hash::HashFile(*MovedPath);
		ON_SCOPE_EXIT
		{
			if (TestTrue(TEXT("remove only the original fixture text"),
				SourceHash.IsValid() && SourceHash == FMD5Hash::HashFile(*MovedPath)))
			{
				TestTrue(TEXT("moved source removed"), IFileManager::Get().Delete(*MovedPath));
				IFileManager::Get().DeleteDirectory(*FPaths::GetPath(MovedPath), false, false);
				IFileManager::Get().DeleteDirectory(*Folder, false, false);
			}
		};
		FString Resolved;
		TestTrue(TEXT("the stored root and relative path resolve to the source on this machine"),
			FProvenance::ResolveSourceFile(MovedStamp, Resolved) && FPaths::IsSamePath(Resolved, MovedPath));

		// An asset an older DreamFX built in another checkout: the same root and root-relative path,
		// and that machine's absolute path beside them. It still finds its source here, but its stamp
		// is not current, and the next build rewrites it without the absolute path.
		FMetaData& MetaData = Asset->GetOutermost()->GetMetaData();
		const FString ForeignPath = TEXT("Z:/AnotherCheckout/DFX/DreamFXAutomation/Moved/Renamed.") + Extension;
		MetaData.SetValue(Asset, LegacyKey, *ForeignPath);
		FProvenanceStamp Legacy;
		TestTrue(TEXT("an older stamp is still read"), FProvenance::Read(Asset, Legacy));
		TestEqual(TEXT("an older stamp's absolute path is read"), Legacy.LegacySourceFullPath, ForeignPath);
		Resolved.Reset();
		TestTrue(TEXT("a foreign absolute path resolves through root and relative path"),
			FProvenance::ResolveSourceFile(Legacy, Resolved) && FPaths::IsSamePath(Resolved, MovedPath));
		TestFalse(TEXT("a stamp that carries an absolute path is not current"), FProvenance::IsSourceLocationCurrent(Asset, MovedPath));
		TestTrue(TEXT("an older stamp's build keeps asset"), Generate(bSkipped) == Asset);
		TestFalse(TEXT("an older stamp's unchanged build does not skip"), bSkipped);
		FProvenanceStamp Migrated;
		TestTrue(TEXT("rebuilt provenance recorded"), FProvenance::Read(Asset, Migrated));
		TestTrue(TEXT("the rebuild drops the absolute path"),
			Migrated.LegacySourceFullPath.IsEmpty() && !MetaData.HasValue(Asset, LegacyKey));
		TestEqual(TEXT("the rebuild keeps the root-relative path"), Migrated.SourceRelativePath, MovedStamp.SourceRelativePath);
		TestTrue(TEXT("the rebuilt stamp is current"), FProvenance::IsSourceLocationCurrent(Asset, MovedPath));
		TestTrue(TEXT("the build after it keeps asset"), Generate(bSkipped) == Asset);
		TestTrue(TEXT("the build after it skips"), bSkipped);

		// The oldest stamps had no root: the absolute path was all there was. It is the fallback.
		FProvenanceStamp Rootless;
		Rootless.SourceRelativePath = FPaths::GetCleanFilename(MovedPath);
		Rootless.LegacySourceFullPath = MovedPath;
		Resolved.Reset();
		TestTrue(TEXT("a stamp with only an absolute path resolves to it"),
			FProvenance::ResolveSourceFile(Rootless, Resolved) && FPaths::IsSamePath(Resolved, MovedPath));

		FProvenanceStamp OtherRoot = Migrated;
		OtherRoot.SourceRoot = TEXT("Plugin.DreamFXNoSuchRoot");
		FProvenance::Write(Asset, OtherRoot);
		TestFalse(TEXT("the same relative path under another root is a different source"), FProvenance::IsSourceLocationCurrent(Asset, MovedPath));
	}
	return true;
}

#endif
