#include "UI/DreamFXBuildLossReview.h"

#if WITH_AUTOMATION_TESTS
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXBuildLossReviewTest,
	"DreamFX.Followups.PullUi.BuildLossReview",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXBuildLossReviewTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	IFileManager& Files = IFileManager::Get();
	const FString Root = FPaths::ProjectSavedDir() / TEXT("DreamFXAutomation") / FGuid::NewGuid().ToString(EGuidFormats::Digits);
	ON_SCOPE_EXIT { Files.DeleteDirectory(*Root, false, true); };
	const FString Asset = TEXT("/Game/NS_A");
	const FString Id = FString::ChrN(40, TEXT('a'));
	auto NewFolder = [&]()
	{
		const FString Dir = Root / Id.Left(16) / FGuid::NewGuid().ToString(EGuidFormats::Digits);
		Files.MakeDirectory(*Dir, true);
		return Dir;
	};
	const FString First = NewFolder();
	const FString Latest = NewFolder();
	const FString Other = NewFolder();
	const FString Fields = FString::Printf(TEXT("\"version\":1,\"assetPath\":\"/Game/NS_A\",\"packageFile\":\"NS_A.uasset\",\"lossId\":\"%s\""), *Id);
	const FString Report = TEXT("{") + Fields + TEXT(",\"decision\":\"refused\",\"losses\":[{\"fact\":\"P\",\"display\":\"Field\",\"oldValue\":\"2\",\"newValue\":\"0\",\"kind\":\"deterministic\"}]}");
	const FString Result = TEXT("{") + Fields + TEXT(",\"postFiles\":[{\"extension\":\".uasset\",\"size\":123,\"sha1\":\"") + Id + TEXT("\"}]}");
	FBuildLossReview Review;
	FString Error;
	TestFalse(TEXT("empty history"), Review.ReadLatest(Root, Asset, Error));
	FFileHelper::SaveStringToFile(Report, *(First / TEXT("report.json")));
	FFileHelper::SaveStringToFile(Report.Replace(TEXT("NS_A"), TEXT("NS_B")), *(Other / TEXT("report.json")));
	if (!TestTrue(TEXT("refused report"), Review.ReadLatest(Root, Asset, Error))) { AddError(Error); return false; }
	TestEqual(TEXT("same asset only"), Review.ReportPath, First / TEXT("report.json"));
	TestFalse(TEXT("refusal did not save"), Review.bSaveRecorded);
	if (!TestEqual(TEXT("one change"), Review.Losses.Num(), 1)) { return false; }
	TestEqual(TEXT("display"), Review.Losses[0].Display, FString(TEXT("Field")));
	TestEqual(TEXT("old"), Review.Losses[0].OldValue, FString(TEXT("2")));
	TestEqual(TEXT("new"), Review.Losses[0].NewValue, FString(TEXT("0")));
	Files.SetTimeStamp(*(First / TEXT("report.json")), FDateTime::UtcNow() - FTimespan::FromDays(1));
	FFileHelper::SaveStringToFile(Report.Replace(TEXT("refused"), TEXT("confirmed")), *(Latest / TEXT("report.json")));
	TestTrue(TEXT("newer report"), Review.ReadLatest(Root, Asset, Error));
	TestEqual(TEXT("newer decision"), Review.Decision, FString(TEXT("confirmed")));
	TestFalse(TEXT("confirmation alone is not a save"), Review.bSaveRecorded);
	FFileHelper::SaveStringToFile(Result.Replace(TEXT("NS_A"), TEXT("NS_B")), *(Latest / TEXT("result.json")));
	TestTrue(TEXT("wrong package is not evidence"), Review.ReadLatest(Root, Asset, Error) && !Review.bSaveRecorded);
	FFileHelper::SaveStringToFile(Result, *(Latest / TEXT("result.json")));
	TestTrue(TEXT("matching post-save record"), Review.ReadLatest(Root, Asset, Error) && Review.bSaveRecorded);
	FFileHelper::SaveStringToFile(Report.Replace(TEXT("refused"), TEXT("backupFailed")), *(Latest / TEXT("report.json")));
	TestTrue(TEXT("failed backup"), Review.ReadLatest(Root, Asset, Error) && !Review.bSaveRecorded);
	FFileHelper::SaveStringToFile(Report.Replace(TEXT("display"), TEXT("unknown")), *(Latest / TEXT("report.json")));
	TestFalse(TEXT("incomplete latest change"), Review.ReadLatest(Root, Asset, Error));
	return true;
}
#endif
