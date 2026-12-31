#include "WriteBack/DreamFXReviewedSource.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXReviewedSourceTest,
	"DreamFX.Followups.PullUi.ReviewedSource",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXReviewedSourceTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const FString Dir = FPaths::ProjectSavedDir() / TEXT("DreamFXAutomation") / FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Path = Dir / TEXT("Source.dfs");
	const FString Backup = Dir / TEXT("Backup.dfs");
	const FString Before = TEXT("// 粒子\r\nA = 0;\r\n");
	const FString After = Before.Replace(TEXT("0"), TEXT("9"));
	IFileManager::Get().MakeDirectory(*Dir, true);
	ON_SCOPE_EXIT { IFileManager::Get().DeleteDirectory(*Dir, false, true); };

	FReviewedSource Snapshot;
	FString Error;
	for (auto Encoding : { FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, FFileHelper::EEncodingOptions::ForceUTF8,
		FFileHelper::EEncodingOptions::ForceUnicode })
	{
		if (!TestTrue(TEXT("write source"), FFileHelper::SaveStringToFile(Before, *Path, Encoding))
			|| !TestTrue(TEXT("load snapshot"), Snapshot.Load(Path, Error))) { AddError(Error); return false; }
		TestEqual(TEXT("decoded text"), Snapshot.Text, Before);
		TestTrue(TEXT("unchanged save"), Snapshot.Save(Before, Backup, Error));
		TestFalse(TEXT("no backup needed"), FPaths::FileExists(Backup));
		if (!TestTrue(TEXT("publish replacement"), Snapshot.Save(After, Backup, Error))) { AddError(Error); return false; }
		TestFalse(TEXT("stale snapshot"), Snapshot.IsCurrent());
		TestFalse(TEXT("stale save refused"), Snapshot.Save(Before, Backup, Error));
		TArray<uint8> Actual;
		TestTrue(TEXT("exact backup"), FFileHelper::LoadFileToArray(Actual, *Backup) && Actual == Snapshot.Bytes);
		TestTrue(TEXT("compare encoding"), FFileHelper::LoadFileToArray(Actual, *Path));
		TArray<uint8> Expected;
		const FString Reference = Dir / TEXT("expected");
		TestTrue(TEXT("BOM and line endings preserved"), FFileHelper::SaveStringToFile(After, *Reference, Encoding)
			&& FFileHelper::LoadFileToArray(Expected, *Reference) && Actual == Expected);
		TestTrue(TEXT("reload"), Snapshot.Load(Path, Error));
		TestFalse(TEXT("existing backup refused"), Snapshot.Save(Before, Backup, Error));
		TestTrue(TEXT("backup failure keeps source"), Snapshot.IsCurrent());
		IFileManager::Get().Delete(*Backup);
	}

	TArray<uint8> Invalid = { 0x41, 0xc1, 0x80, 0x42 };
	TestTrue(TEXT("write invalid UTF-8"), FFileHelper::SaveArrayToFile(Invalid, *Path));
	TestFalse(TEXT("lossy text refused"), Snapshot.Load(Path, Error));
	TestFalse(TEXT("no stale snapshot after load failure"), Snapshot.IsCurrent());
	return true;
}
#endif
