#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Bridge/DreamFXMcpProtocol.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXMcpAccess,
	"DreamFX.Bridge.MCP.Access",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXMcpAccess::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor::Mcp;
	const FString Local = TEXT("127.0.0.1");
	const FString Expected = FGuid::NewGuid().ToString();
	TMap<FString, TArray<FString>> Headers;
	TestEqual(TEXT("missing token"), Authorize(Local, Headers, Expected), 401);
	Headers.Add(TEXT("x-dream-token"), {Expected.ToLower() + TEXT("x")});
	TestEqual(TEXT("wrong token"), Authorize(Local, Headers, Expected), 401);
	Headers.Add(TEXT("x-dream-token"), {Expected});
	TestEqual(TEXT("nonlocal peer"), Authorize(TEXT("192.0.2.1"), Headers, Expected), 403);
	Headers.Add(TEXT("ORIGIN"), {FString()});
	TestEqual(TEXT("even an empty origin is refused"), Authorize(Local, Headers, Expected), 403);
	Headers.Remove(TEXT("ORIGIN"));
	TestEqual(TEXT("authenticated loopback"), Authorize(Local, Headers, Expected), 200);
	Headers[TEXT("x-dream-token")].Add(Expected);
	TestEqual(TEXT("duplicate tokens"), Authorize(Local, Headers, Expected), 401);
	TestFalse(TEXT("wildcard rejected"), IsLoopbackConfig(47800, TEXT("any"), {}));
	TestFalse(TEXT("override rejected"), IsLoopbackConfig(47800, Local, {TEXT("(Port=47800,BindAddress=0.0.0.0)")}));
	TestTrue(TEXT("unrelated override ignored"), IsLoopbackConfig(47801, Local, {TEXT("(Port=47800,BindAddress=any)")}));
	TestTrue(TEXT("stock listener default"), IsLoopbackConfig(47800, TEXT("localhost"), {}));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXMcpSession,
	"DreamFX.Bridge.MCP.Session",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXMcpSession::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor::Mcp;
	FSession Session;
	const auto Plugin = IPluginManager::Get().FindPlugin(TEXT("DreamFX"));
	if (!TestTrue(TEXT("DreamFX is mounted"), Plugin.IsValid())) { return false; }
	FString Text;
	TSharedPtr<FJsonObject> Manifest;
	if (!TestTrue(TEXT("manifest is a JSON object"),
		FFileHelper::LoadFileToString(Text, *(Plugin->GetBaseDir() / TEXT("Resources/DreamMCP.json")))
		&& FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Manifest) && Manifest)) { return false; }
	const auto Hello = Session.Hello();
	const auto& Available = Hello->GetArrayField(TEXT("actions"));
	const auto& Declared = Manifest->GetArrayField(TEXT("actions"));
	TestEqual(TEXT("action count"), Available.Num(), Declared.Num());
	for (const auto& Item : Declared)
	{
		const auto Entry = Item->AsObject();
		const FString Name = Entry->GetStringField(TEXT("name"));
		TestTrue(Name + TEXT(" is available"), Available.ContainsByPredicate([&](const auto& Verb) { return Verb->AsString() == Name; }));
		TestTrue(Name + TEXT(" expects a job"), Entry->GetBoolField(TEXT("long")));
		const bool bRender = Name == TEXT("preview") || Name == TEXT("visual-diff");
		TestEqual(Name + TEXT(" host capability"), Entry->GetStringField(TEXT("needs")), FString(bRender ? TEXT("render") : TEXT("engine")));
	}
	TestFalse(TEXT("read-only by default"), Hello->GetBoolField(TEXT("writesEnabled")));
	int32 Code = 0;
	auto Send = [&](const TCHAR* Action, const FObject& Args, int32 Expected)
	{
		const auto Body = MakeShared<FJsonObject>();
		Body->SetStringField(TEXT("action"), Action);
		Body->SetStringField(TEXT("id"), TEXT("test-1"));
		Body->SetObjectField(TEXT("args"), Args);
		const auto Response = Session.Call(Body, Code);
		TestEqual(FString(Action) + TEXT(" HTTP status"), Code, Expected);
		if (Code != 202)
		{
			TestFalse(TEXT("refusal is not success"), Response->GetBoolField(TEXT("ok")));
			TestEqual(TEXT("structured refusal"), Response->GetStringField(TEXT("outcome")), FString(TEXT("refused")));
		}
		return Response;
	};
	const auto Empty = MakeShared<FJsonObject>();
	Send(TEXT("adopt"), Empty, 404);
	Send(TEXT("unknown"), Empty, 404);
	Send(TEXT("read-scope"), Empty, 400);
	const auto Args = MakeShared<FJsonObject>();
	Args->SetStringField(TEXT("source"), TEXT("../Outside.dfs"));
	Send(TEXT("outline"), Args, 400);
	Args->RemoveField(TEXT("source"));
	Args->SetStringField(TEXT("asset"), TEXT("/Game/FX/NS_Test.NS_Test"));
	Send(TEXT("schema"), Args, 400);
	Send(TEXT("visual-diff"), Args, 400);
	Args->SetStringField(TEXT("validation"), TEXT("unknown"));
	Send(TEXT("compile"), Args, 400);
	Args->RemoveField(TEXT("validation"));
	Args->SetBoolField(TEXT("saveFrames"), true);
	Send(TEXT("preview"), Args, 400);
	Args->RemoveField(TEXT("saveFrames"));
	Args->SetStringField(TEXT("action"), TEXT("saveSelected"));
	Send(TEXT("outline"), Args, 400);
	Args->RemoveField(TEXT("action"));
	Args->SetStringField(TEXT("Scope"), TEXT("system"));
	Send(TEXT("outline"), Args, 400);
	Args->RemoveField(TEXT("Scope"));
	Args->SetStringField(TEXT("buffer"), TEXT("unsaved"));
	Args->SetStringField(TEXT("bufferRevision"), TEXT("unsaved-1"));
	Send(TEXT("outline"), Args, 400);
	Args->RemoveField(TEXT("buffer"));
	Args->RemoveField(TEXT("bufferRevision"));
	Args->SetStringField(TEXT("nativeApply"), TEXT("true"));
	Send(TEXT("review-mirror"), Args, 400);
	Args->SetBoolField(TEXT("nativeApply"), true);
	Send(TEXT("review-mirror"), Args, 409);
	Session.bAllowWrites = true;
	Session.bHost = true;
	Send(TEXT("review-mirror"), Args, 409);
	TestFalse(TEXT("no rejected work queued"), Session.IsBusy());

	const auto First = Send(TEXT("capabilities"), Empty, 202);
	if (!TestTrue(TEXT("queued"), Session.IsBusy())) { return false; }
	const FString CancelId = First->GetStringField(TEXT("job"));
	Send(TEXT("capabilities"), Empty, 409);
	TestTrue(TEXT("can cancel queued work"), Session.Poll(CancelId, true, Code)->GetBoolField(TEXT("cancelled")));
	Session.RunPending();
	TestEqual(TEXT("cancel survives tick"), Session.Poll(CancelId, false, Code)->GetStringField(TEXT("state")), FString(TEXT("cancelled")));
	const FString Job = Send(TEXT("capabilities"), Empty, 202)->GetStringField(TEXT("job"));
	Session.RunPending();
	const auto Status = Session.Poll(Job, false, Code);
	if (!TestEqual(TEXT("completed after errors"), Status->GetStringField(TEXT("state")), FString(TEXT("done")))) { return false; }
	const auto Result = Status->GetObjectField(TEXT("result"));
	TestTrue(TEXT("native command succeeded"), Result->GetBoolField(TEXT("ok")));
	TestTrue(TEXT("Bridge payload forwarded"), Result->GetObjectField(TEXT("data"))->HasTypedField<EJson::Object>(TEXT("native")));
	TestTrue(TEXT("capabilities writes no assets"), Result->GetArrayField(TEXT("writes")).IsEmpty());
	TestFalse(TEXT("cannot undo completed job with cancel"), Session.Poll(Job, true, Code)->GetBoolField(TEXT("cancelled")));
	// An online read resolves the project-relative filename only inside the editor.
	// Neither declaration paths nor source paths should leak a machine directory.
	FString Project = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
	FPaths::NormalizeDirectoryName(Project);
	Project += TEXT("/");
	FString RelativeFile = FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir() / TEXT("DreamSource/FX/CheatSheet/NS_CheatSheetSparks.dfs"));
	if (!TestTrue(TEXT("mounted plugin has the Sparks source fixture"), FPaths::FileExists(RelativeFile))
		|| !TestTrue(TEXT("source fixture must be under the project"), FPaths::IsUnderDirectory(RelativeFile, Project))
		|| !TestTrue(TEXT("project-relative fixture address"), FPaths::MakePathRelativeTo(RelativeFile, *Project)))
	{
		return false;
	}
	const auto ReadArgs = MakeShared<FJsonObject>();
	ReadArgs->SetStringField(TEXT("source"), RelativeFile);
	ReadArgs->SetStringField(TEXT("scope"), TEXT("/"));
	const auto ReadReply = Send(TEXT("read-scope"), ReadArgs, 202);
	if (Code != 202)
	{
		AddError(FString::Printf(TEXT("Source %s refused before dispatch: %s"), *RelativeFile, *ReadReply->GetStringField(TEXT("summary"))));
		return false;
	}
	Session.RunPending();
	const auto ReadStatus = Session.Poll(ReadReply->GetStringField(TEXT("job")), false, Code);
	if (!TestEqual(TEXT("source read completed"), ReadStatus->GetStringField(TEXT("state")), FString(TEXT("done"))))
	{
		const TSharedPtr<FJsonObject>* Failure = nullptr;
		FString Reason, Summary;
		if (ReadStatus->TryGetObjectField(TEXT("result"), Failure) && Failure->IsValid())
		{
			(*Failure)->TryGetStringField(TEXT("reason"), Reason);
			(*Failure)->TryGetStringField(TEXT("summary"), Summary);
		}
		AddError(FString::Printf(TEXT("read-scope source=%s scope=/ projectDirRelative=%d reason=%s summary=%s"),
			*RelativeFile, FPaths::IsRelative(FPaths::ProjectDir()), *Reason, *Summary));
		return false;
	}
	const auto Data = ReadStatus->GetObjectField(TEXT("result"))->GetObjectField(TEXT("data"))->GetObjectField(TEXT("native"));
	TestEqual(TEXT("relative source preserved"), Data->GetStringField(TEXT("source")), RelativeFile);
	TestEqual(TEXT("relative declaration preserved"), Data->GetStringField(TEXT("declaration")), RelativeFile);
	TestTrue(TEXT("scope text forwarded"), Data->GetStringField(TEXT("text")).Contains(TEXT("-680")));
	const auto Receipt = MakeShared<FJsonObject>();
	const auto NativeSave = MakeShared<FJsonObject>();
	const FString Dir = TEXT("Saved/DreamFX/BuildSafety/Test");
	NativeSave->SetStringField(TEXT("recoveryDirectory"), Project + Dir);
	NativeSave->SetStringField(TEXT("backupManifest"), Project + Dir + TEXT("/manifest.json"));
	NativeSave->SetStringField(TEXT("text"), Project + TEXT("literal"));
	NativeSave->SetStringField(TEXT("asset"), TEXT("/Game/FX/NS_A.NS_A"));
	Receipt->SetObjectField(TEXT("native"), NativeSave);
	RelativizeFiles(Receipt);
	TestEqual(TEXT("relative recovery directory"), NativeSave->GetStringField(TEXT("recoveryDirectory")), Dir);
	TestEqual(TEXT("relative archive manifest"), NativeSave->GetStringField(TEXT("backupManifest")), Dir + TEXT("/manifest.json"));
	TestEqual(TEXT("literal text untouched"), NativeSave->GetStringField(TEXT("text")), Project + TEXT("literal"));
	TestEqual(TEXT("object path untouched"), NativeSave->GetStringField(TEXT("asset")), FString(TEXT("/Game/FX/NS_A.NS_A")));
	NativeSave->SetBoolField(TEXT("saved"), false);
	NativeSave->SetBoolField(TEXT("pendingSave"), true);
	const auto Stale = Refuse(TEXT("native-refused"), TEXT("Stale selection"));
	DescribeWrites(Stale, Receipt);
	TestTrue(TEXT("refusal left a prior edit pending without performing a write"), Stale->GetArrayField(TEXT("writes")).IsEmpty());
	NativeSave->SetStringField(TEXT("transactionId"), FGuid::NewGuid().ToString());
	const auto Memory = MakeShared<FJsonObject>();
	DescribeWrites(Memory, Receipt);
	TestEqual(TEXT("current transaction reports one memory write"),
		Memory->GetArrayField(TEXT("writes")).Num(), 1);
	NativeSave->RemoveField(TEXT("transactionId"));
	NativeSave->SetBoolField(TEXT("pendingSave"), false);
	NativeSave->SetBoolField(TEXT("saved"), true);
	const auto SavedReceipt = MakeShared<FJsonObject>();
	DescribeWrites(SavedReceipt, Receipt);
	const auto& Writes = SavedReceipt->GetArrayField(TEXT("writes"));
	TestTrue(TEXT("saved disk state is reported even if a later check fails"),
		Writes.Num() == 1 && Writes[0]->AsObject()->GetStringField(TEXT("state")) == TEXT("saved"));
	Session.Poll(TEXT("nonexistent"), false, Code);
	TestEqual(TEXT("unknown job"), Code, 404);
	return true;
}

#endif
