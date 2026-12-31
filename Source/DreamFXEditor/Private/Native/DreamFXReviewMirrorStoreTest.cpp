#include "Native/DreamFXReviewMirrorStore.h"

#if WITH_AUTOMATION_TESTS

#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "SourceFiles/DreamFXPaths.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXReviewMirrorStoreTest,
	"DreamFX.Native.ReviewMirror.Storage", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXReviewMirrorStoreTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::ReviewMirror;
	const FString Sandbox = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Automation")
		/ (TEXT("ReviewMirror_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	const FStore Store{Sandbox};
	IFileManager& Files = IFileManager::Get();
	if (!TestFalse(TEXT("isolated test folder"), Files.DirectoryExists(*Sandbox))) { return false; }
	ON_SCOPE_EXIT { Files.DeleteDirectory(*Sandbox, false, true); };
	const FString Package = TEXT("/Game/Fx/NS_Review");
	const TArray<FString> Directories{TEXT("/Game/Fx")};
	TestFalse(TEXT("disabled by default"), IsSelected(Package, {}));
	TestTrue(TEXT("directory opt-in"), IsSelected(Package, Directories));
	TestTrue(TEXT("descendants"), IsSelected(TEXT("/Game/Fx/Child/NS_Review"), Directories));
	TestFalse(TEXT("folder boundary"), IsSelected(TEXT("/Game/FxOther/NS_Review"), Directories));
	TestFalse(TEXT("reject empty directory"), IsSelected(Package, {TEXT("")}));
	const FString First = TEXT("{\"value\":1}\n");
	const FString Next = TEXT("{\"value\":2}\n");
	FString Error;
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	auto Save = [&](const FString& Asset, const FString& Text)
	{
		Result = MakeShared<FJsonObject>();
		return Store.Publish(Asset, Text, Result, Error);
	};
	auto Contents = [](const FString& File)
	{
		FString Text;
		return FFileHelper::LoadFileToString(Text, *File) ? Text : FString();
	};
	for (const TCHAR* Bad : {TEXT("/Game/../Content/NS_Bad"), TEXT("/Game/Fx\\Bad"), TEXT("/Game/Fx/NUL"),
		TEXT("/Game//Fx/Bad"), TEXT("/Game/Fx/Thin:Stream"), TEXT("NS_Bad"), TEXT("/Game/Fx/NS_Test.dfs")})
	{
		TestFalse(TEXT("unsafe path rejected"), Save(Bad, First));
	}
	TestFalse(TEXT("no side effects on rejected paths"), Files.DirectoryExists(*Sandbox));
	if (!TestTrue(TEXT("first write"), Save(Package, First))) { AddError(Error); return false; }
	const FString File = Result->GetStringField(TEXT("path"));
	TestEqual(TEXT("mount and package preserved"), File, Sandbox / TEXT("Game/Fx/NS_Review.review.json"));
	TestFalse(TEXT("never recognized as a source"), FDreamFXPaths::IsSourceFile(File));
	const FDateTime FirstTime = Files.GetTimeStamp(*File);
	for (int32 Index = 0; Index != 2; ++Index)
	{
		TestTrue(TEXT("repeated export"), Save(Package, First));
		TestEqual(TEXT("no write"), Result->GetStringField(TEXT("status")), FString(TEXT("unchanged")));
		TestTrue(TEXT("timestamp preserved"), FirstTime == Files.GetTimeStamp(*File));
	}
	TestTrue(TEXT("semantic update"), Save(Package, Next));
	TestEqual(TEXT("new text"), Contents(File), Next);
	TestTrue(TEXT("same leaf in another folder"), Save(TEXT("/Game/Else/NS_Review"), First));
	TestEqual(TEXT("other file unaffected"), Contents(File), Next);
	TestFalse(TEXT("move cannot replace another owned review"),
		Store.Publish(Package, First, Result, Error, true));
	TestEqual(TEXT("occupied destination retained"), Contents(File), Next);
	TestTrue(TEXT("move to a fresh path"),
		Store.Publish(TEXT("/Game/Fx/NS_Moved"), First, Result, Error, true));
	TestEqual(TEXT("moved snapshot readable"), Contents(Result->GetStringField(TEXT("path"))), First);
	TestEqual(TEXT("previous path never removed"), Contents(File), Next);
	if (!TestTrue(TEXT("simulate external checkout"), FFileHelper::SaveStringToFile(First, *File))) { return false; }
	TestFalse(TEXT("checkout protected"), Save(Package, Next));
	TestEqual(TEXT("preserve checkout"), Contents(File), First);
	TestEqual(TEXT("preserve incoming"), Contents(Result->GetStringField(TEXT("incoming"))), Next);
	TestFalse(TEXT("repeated conflict remains a conflict"), Save(Package, Next));
	TestTrue(TEXT("restore last recorded file"), FFileHelper::SaveStringToFile(Next, *File));
	TestTrue(TEXT("recovery"), Save(Package, First));
	const FString State = Sandbox / TEXT(".local/Game/Fx/NS_Review.review.json.last");
	TestTrue(TEXT("simulate new workspace"), Files.Delete(*State));
	TestFalse(TEXT("unknown owner protected"), Save(Package, Next));
	TestTrue(TEXT("bootstrap identical file"), Save(Package, First));
	TestTrue(TEXT("simulate conflicting deletion"), Files.Delete(*File));
	TestFalse(TEXT("do not resurrect externally deleted file"), Save(Package, Next));
	TestFalse(TEXT("original remains absent"), Files.FileExists(*File));
	return true;
}

#endif
