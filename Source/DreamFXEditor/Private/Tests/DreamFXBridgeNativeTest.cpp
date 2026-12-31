#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Async/Async.h"
#include "Bridge/DreamFXBridgeService.h"
#include "Dom/JsonObject.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UI/DreamFXEditorLibrary.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXBridgeNativeRequest,
	"DreamFX.Bridge.Native.Dispatch",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXBridgeNativeRequest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	auto Decode = [&](const FString& Text, bool bExpected) -> TSharedPtr<FJsonObject>
	{
		TSharedPtr<FJsonObject> Response;
		if (!TestTrue(TEXT("valid Bridge response"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Response)
			&& Response.IsValid())) { return nullptr; }
		bool bOk = !bExpected;
		TestTrue(FString::Printf(TEXT("expected ok=%d: %s"), bExpected, *Text.Left(256)),
			Response->TryGetBoolField(TEXT("ok"), bOk) && bOk == bExpected);
		TestTrue(TEXT("versioned response with diagnostics"), Response->GetNumberField(TEXT("protocol")) == 1
			&& Response->HasTypedField<EJson::Array>(TEXT("diagnostics"))
			&& Response->HasTypedField<EJson::Number>(TEXT("durationMs")));
		if (!bExpected)
		{
			TestFalse(TEXT("refusal has an explanation"), Response->GetStringField(TEXT("message")).IsEmpty());
			TestFalse(TEXT("refusal claims no output"), Response->HasField(TEXT("outputPath")));
		}
		return Response;
	};
	auto Reject = [&](const FString& Json, const FString& Reason)
	{
		const auto Response = Decode(UDreamFXEditorLibrary::ExecuteRequest(Json), false);
		if (Response) { TestTrue(TEXT("refusal identifies the failure"), Response->GetStringField(TEXT("message")).Contains(Reason)); }
	};
	Reject(TEXT("{"), TEXT("JSON"));
	Reject(TEXT("{\"action\":\"ping\",\"action\":\"capabilities\"}"), TEXT("JSON"));
	Reject(TEXT("{\"action\":\"ping\",\"args\":[{\"x\":1,\"x\":2}]}"), TEXT("JSON"));
	Reject(TEXT("{\"action\":\"applyEdit\",\"source\":\"Fixture.dfs\",\"target\":\"transient\",\"nativeApply\":true}"), TEXT("target"));
	Reject(TEXT("{\"action\":\"saveSelected\",\"asset\":\"/Game/Test.Test\",\"target\":\"transient\",\"nativeApply\":true}"), TEXT("target"));
	Reject(TEXT("{\"action\":\"applyEdit\",\"source\":\"Fixture.dfs\",\"text\":\"draft\",\"nativeApply\":true}"), TEXT("buffer"));
	Reject(TEXT("{\"action\":\"previewEdit\",\"asset\":\"/Game/Test.Test\",\"target\":false}"), TEXT("target"));
	Reject(TEXT("{\"action\":1}"), TEXT("action"));
	Reject(TEXT("{\"protocol\":2,\"action\":\"ping\"}"), TEXT("protocol"));
	Reject(TEXT("{\"action\":\"notAnAction\",\"scope\":\"all\"}"), TEXT("Unknown"));
	Reject(TEXT("{\"action\":\"pull\",\"apply\":1}"), TEXT("boolean"));
	Reject(TEXT("{\"action\":\"pull\",\"apply\":true,\"text\":null}"), TEXT("buffer"));
	Reject(TEXT("{\"action\":\"applyEdit\"}"), TEXT("nativeApply"));
	Reject(TEXT("{\"action\":\"saveSelected\",\"selected\":[],\"nativeApply\":\"true\"}"), TEXT("boolean"));
	Reject(TEXT("{\"action\":\"reviewMirror\",\"nativeApply\":false}"), TEXT("nativeApply"));
	Reject(TEXT("{\"action\":\"build\",\"nativeApply\":true,\"scope\":\"all\"}"), TEXT("nativeApply"));

	const FString WrongThread = Async(EAsyncExecution::Thread, []()
	{
		const auto Request = MakeShared<FJsonObject>();
		Request->SetStringField(TEXT("action"), TEXT("outline"));
		return FBridgeService::ExecuteRequest(Request);
	}).Get();
	const auto Refused = Decode(WrongThread, false);
	if (Refused) { TestTrue(TEXT("off-thread rejected"), Refused->GetStringField(TEXT("message")).Contains(TEXT("game thread"))); }

	const auto Plugin = IPluginManager::Get().FindPlugin(TEXT("DreamFX"));
	if (!TestTrue(TEXT("DreamFX is mounted"), Plugin.IsValid())) { return false; }
	const FString File = FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir() / TEXT("DreamSource/FX/CheatSheet/NS_CheatSheetSparks.dfs"));
	FString Before, After;
	if (!TestTrue(TEXT("source fixture exists"), FFileHelper::LoadFileToString(Before, *File))) { return false; }
	const auto Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("requestId"), TEXT("scoped-read"));
	Request->SetStringField(TEXT("action"), TEXT("outline"));
	Request->SetStringField(TEXT("source"), File);
	const auto Outline = Decode(FBridgeService::ExecuteRequest(Request), true);
	const TSharedPtr<FJsonObject>* Native = nullptr;
	if (!TestTrue(TEXT("native outline"), Outline && Outline->TryGetObjectField(TEXT("native"), Native))) { return false; }
	const FString Scope = (*Native)->GetStringField(TEXT("scope"));
	const FString Revision = (*Native)->GetStringField(TEXT("revision"));
	TestTrue(TEXT("complete scope has identity"), !Scope.IsEmpty() && !Revision.IsEmpty());
	Request->SetNumberField(TEXT("budgetBytes"), 2048);
	int32 Offset = 0;
	const int32 Total = (*Native)->GetIntegerField(TEXT("total"));
	while (Offset < Total)
	{
		Request->SetNumberField(TEXT("offset"), Offset);
		const FString PageText = FBridgeService::ExecuteRequest(Request);
		TestTrue(TEXT("budget includes the completed bridge response"), FTCHARToUTF8(*PageText).Length() <= 2048);
		const auto PageReply = Decode(PageText, true);
		if (!PageReply || !PageReply->TryGetObjectField(TEXT("native"), Native)) { return false; }
		TestEqual(TEXT("page identity unchanged"), (*Native)->GetStringField(TEXT("revision")), Revision);
		TestEqual(TEXT("next page starts after the returned rows"), (*Native)->GetIntegerField(TEXT("offset")), Offset);
		const int32 Count = (*Native)->GetArrayField(TEXT("scopes")).Num();
		if (!TestTrue(TEXT("returned complete rows"), Count > 0 && Count <= Total - Offset)) { return false; }
		Offset += Count;
		if (Offset < Total) { TestEqual(TEXT("valid continuation"), (*Native)->GetIntegerField(TEXT("nextOffset")), Offset); }
		else { TestFalse(TEXT("last page"), (*Native)->HasField(TEXT("nextOffset"))); }
	}
	Request->RemoveField(TEXT("budgetBytes"));
	Request->RemoveField(TEXT("offset"));
	Request->SetStringField(TEXT("scope"), Scope);
	Request->SetStringField(TEXT("action"), TEXT("readScope"));
	FString Json;
	FJsonSerializer::Serialize(Request, TJsonWriterFactory<>::Create(&Json));
	const auto Read = Decode(UDreamFXEditorLibrary::ExecuteRequest(Json), true);
	if (!TestTrue(TEXT("editor library returns the native result"), Read && Read->TryGetObjectField(TEXT("native"), Native))) { return false; }
	TestEqual(TEXT("request id round trips"), Read->GetStringField(TEXT("requestId")), FString(TEXT("scoped-read")));
	TestEqual(TEXT("outline and complete read agree"), (*Native)->GetStringField(TEXT("revision")), Revision);
	TestTrue(TEXT("full source contains the gravity input"), (*Native)->GetStringField(TEXT("text")).Contains(TEXT("-680")));
	Request->SetStringField(TEXT("scope"), TEXT("/not-a-scope"));
	Decode(FBridgeService::ExecuteRequest(Request), false);
	Request->SetStringField(TEXT("scope"), Scope);
	Decode(FBridgeService::ExecuteRequest(Request), true);
	TestTrue(TEXT("read and rejection leave source intact"), FFileHelper::LoadFileToString(After, *File) && Before == After);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXBridgeGpuRequests,
	"DreamFX.Bridge.StrictGpu.Requests",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXBridgeGpuRequests::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const auto Request = MakeShared<FJsonObject>();
	auto Check = [&](bool bExpected, const FString& Message)
	{
		TSharedPtr<FJsonObject> Response;
		const FString Json = FBridgeService::ExecuteRequest(Request);
		if (!TestTrue(TEXT("valid JSON response"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Response)
			&& Response.IsValid())) { return; }
		TestEqual(TEXT("request verdict"), Response->GetBoolField(TEXT("ok")), bExpected);
		TestTrue(TEXT("explains the verdict"), Response->GetStringField(TEXT("message")).Contains(Message));
		TestFalse(TEXT("did not claim compiler evidence"), Response->HasField(TEXT("compile")));
	};
	Request->SetStringField(TEXT("action"), TEXT("build"));
	Request->SetStringField(TEXT("strictGpu"), TEXT("true"));
	Check(false, TEXT("boolean"));
	Request->SetBoolField(TEXT("strictGpu"), true);
	Request->SetStringField(TEXT("scope"), TEXT("all"));
	Check(false, TEXT("single .dfs"));
	Request->RemoveField(TEXT("scope"));
	for (const TCHAR* File : {TEXT("module.dfm"), TEXT("emitter.dfe")})
	{
		Request->SetStringField(TEXT("sourceFile"), File);
		Check(false, TEXT("single .dfs"));
	}
	Request->SetStringField(TEXT("sourceFile"), TEXT("system.dfs"));
	Request->SetStringField(TEXT("action"), TEXT("verify"));
	Check(false, TEXT("single .dfs"));
	Request->SetStringField(TEXT("action"), TEXT("ping"));
	Request->RemoveField(TEXT("strictGpu"));
	Check(true, TEXT("alive"));
	return true;
}

#endif
