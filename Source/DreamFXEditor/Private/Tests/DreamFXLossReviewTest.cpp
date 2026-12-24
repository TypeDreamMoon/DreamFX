#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Commandlet/DreamFXCommandlet.h"
#include "Diff/DreamFXLossReview.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXLossConfirmationArguments,
	"DreamFX.Regression.BuildSafety.ConfirmationArguments",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXLossConfirmationArguments::RunTest(const FString& Parameters)
{
	FString Id;
	const FString Value = TEXT("00112233445566778899aabbccddeeff00112233");
	const FString Flag = TEXT(" -AllowLossyRebuild=") + Value;
	const FString Build = TEXT("-File=\"Some Folder/One.dfs\" -Force");
	TestTrue(TEXT("ordinary batch build stays strict"), UDreamFXCommandlet::ParseLossConfirmation(TEXT("-All -Force"), Id));
	TestTrue(TEXT("ordinary force has no confirmation"), Id.IsEmpty());
	TestTrue(TEXT("single .dfs and full id"), UDreamFXCommandlet::ParseLossConfirmation(Build + Flag, Id));
	TestEqual(TEXT("id forwarded exactly"), Id, Value);
	for (const TCHAR* Extra : { TEXT("-All"), TEXT("-File=Two.dfs"), TEXT("-file="), TEXT("-NoSave"),
		TEXT("-Incremental"), TEXT("-Verify"), TEXT("-Lint"), TEXT("-Schema=Foo"), TEXT("-Index"),
		TEXT("-ListModules"), TEXT("-ListDynamicInputs"), TEXT("-Decompile=X"), TEXT("-DecompileAll"),
		TEXT("-Coverage"), TEXT("-AssetDiff"), TEXT("-MirrorDiff"), TEXT("-Rename=X"), TEXT("-Graph"),
		TEXT("-Pull=X"), TEXT("-DreamFXSaveFailedBuilds"), TEXT("-AllowLossyRebuild") })
	{
		TestFalse(Extra, UDreamFXCommandlet::ParseLossConfirmation(Build + Flag + TEXT(" ") + Extra, Id));
	}
	for (const FString& Bad : { Build + TEXT(" -AllowLossyRebuild"), Build + TEXT(" -AllowLossyRebuild="),
		Build + Flag + Flag, Build + Flag.LeftChop(1), Build + Flag.LeftChop(1) + TEXT("G"),
		TEXT("-Force") + Flag, TEXT("-File=One.dfs") + Flag,
		TEXT("-File=One.dfe -Force") + Flag, TEXT("-File=One.dfm -Force") + Flag })
	{
		TestFalse(*Bad, UDreamFXCommandlet::ParseLossConfirmation(Bad, Id));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXLossReviewFiles,
	"DreamFX.Regression.BuildSafety.ReviewFiles",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXLossReviewFiles::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	// Use Saved/ scratch data, outside every content mount. These files never enter the asset registry.
	const FString Scratch = FPaths::ProjectSavedDir() / TEXT("DreamFXAutomation") / FGuid::NewGuid().ToString();
	const FString Stem = Scratch / TEXT("test");
	const FString Header = Stem + TEXT(".uasset");
	const FString Backup = Scratch / TEXT("backup");
	IFileManager& Files = IFileManager::Get();
	if (!TestTrue(TEXT("scratch directory"), Files.MakeDirectory(*Backup, true))) { return false; }
	ON_SCOPE_EXIT { Files.DeleteDirectory(*Scratch, false, true); };

	for (const TCHAR* Segment : { TEXT(".uasset"), TEXT(".uexp"), TEXT(".ubulk"), TEXT(".uptnl"),
		TEXT(".m.ubulk"), TEXT(".upayload") })
	{
		if (!TestTrue(Segment, FFileHelper::SaveStringToFile(Segment, *(Stem + Segment)))) { return false; }
	}

	FLossReview Review;
	Review.PackageFile = Header;
	Review.Directory = Backup;
	TestTrue(TEXT("read all segments"), FLossReview::ReadPackage(Header, Review.Files));
	TestEqual(TEXT("all binary segments"), Review.Files.Num(), 6);
	TestTrue(TEXT("verified original backup"), Review.Backup());
	TestTrue(TEXT("manifest exists"), Files.FileExists(*(Backup / TEXT("manifest.json"))));
	TestFalse(TEXT("never replace a prior backup"), Review.Backup());
	TestFalse(TEXT("no post-save record before save"), Files.FileExists(*(Backup / TEXT("result.json"))));
	TestTrue(TEXT("post-save record"), Review.RecordSave());
	TArray<FLossReview::FFile> Copies;
	TestTrue(TEXT("re-read backup"), FLossReview::ReadPackage(Backup / TEXT("original.uasset"), Copies));
	TestTrue(TEXT("all segment bytes identical"), Review.Files == Copies);

	Review.Directory = Scratch / TEXT("changed");
	Files.MakeDirectory(*Review.Directory, true);
	FFileHelper::SaveStringToFile(TEXT("replacement"), *(Stem + TEXT(".upayload")));
	TestFalse(TEXT("sidecar drift aborts backup"), Review.Backup());
	TestFalse(TEXT("no restorable manifest after failure"), Files.FileExists(*(Review.Directory / TEXT("manifest.json"))));
	TestFalse(TEXT("missing header fails closed"), FLossReview::ReadPackage(Scratch / TEXT("missing.uasset"), Copies));
	return true;
}

#endif
