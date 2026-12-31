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

#endif
