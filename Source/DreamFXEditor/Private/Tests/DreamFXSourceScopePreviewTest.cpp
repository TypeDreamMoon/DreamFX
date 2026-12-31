#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "Native/DreamFXScopes.h"
#include "WriteBack/DreamFXReviewedSource.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXSourceScopePreviewTest, "DreamFX.Native.SourceScopes.Preview",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXSourceScopePreviewTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const auto Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("source"), TEXT("NS_CheatSheetSparks.dfs"));
	Request->SetStringField(TEXT("scope"), TEXT("/emitter/Sparks/stack/ParticleUpdate/module/GravityForce/input/Gravity"));
	auto Result = MakeShared<FJsonObject>();
	auto Run = [&](const TCHAR* Action, bool bExpected = true)
	{
		Request->SetStringField(TEXT("action"), Action);
		Result = MakeShared<FJsonObject>();
		FString Reason;
		const bool Ok = RunSourceScope(Request, Result, Reason);
		if (Ok != bExpected || (!Ok && Reason.IsEmpty()))
		{
			AddError(FString(Action) + TEXT(" unexpected result: ") + Reason);
			return false;
		}
		return true;
	};

	if (!Run(TEXT("readScope"))) { return false; }
	FReviewedSource File;
	FString Error;
	if (!File.Load(Result->GetStringField(TEXT("source")), Error)) { AddError(Error); return false; }
	const FString Buffer = File.Text.Replace(TEXT("(0, 0, -680)"), TEXT("(0, /* Y */ 0, -680)"));
	Request->SetStringField(TEXT("revision"), Result->GetStringField(TEXT("revision")));
	Request->SetStringField(TEXT("buffer"), Buffer);
	Request->SetStringField(TEXT("bufferRevision"), TEXT("draft-1"));
	Request->SetStringField(TEXT("value"), TEXT("(0, 0, -345)"));
	if (!Run(TEXT("previewEdit"), false) || !Run(TEXT("readScope"))) { return false; }
	Request->SetStringField(TEXT("revision"), Result->GetStringField(TEXT("revision")));
	if (!Run(TEXT("previewEdit"))) { return false; }
	TestTrue(TEXT("only suggest"), Result->GetBoolField(TEXT("clientApply")) && !Result->GetBoolField(TEXT("sourceWritten")));
	TestEqual(TEXT("comment untouched"), Result->GetStringField(TEXT("newValue")), FString(TEXT("(0, /* Y */ 0, -345)")));
	const auto& Changes = Result->GetArrayField(TEXT("replacements"));
	if (!TestEqual(TEXT("one component"), Changes.Num(), 1)) { return false; }
	const auto Change = Changes[0]->AsObject();
	const int32 Start = Change->GetIntegerField(TEXT("start"));
	const int32 End = Change->GetIntegerField(TEXT("end"));
	TestEqual(TEXT("exact old span"), Buffer.Mid(Start, End - Start), FString(TEXT("-680")));
	TestEqual(TEXT("exact replacement"), Change->GetStringField(TEXT("text")), FString(TEXT("-345")));

	for (const TCHAR* Invalid : { TEXT("(0,0,1); float Leak=0"), TEXT("(0,0,1e320)"), TEXT("1.0"),
		TEXT("(0,0,User.Speed)"), TEXT("(0,0,-680)"), TEXT("(0,0,1+1)") })
	{
		Request->SetStringField(TEXT("value"), Invalid);
		if (!Run(TEXT("previewEdit"), false)) { return false; }
	}
	Request->SetStringField(TEXT("value"), TEXT("(0, 0, -345)"));
	Request->SetStringField(TEXT("bufferRevision"), TEXT("draft-2"));
	if (!Run(TEXT("previewEdit"), false)) { return false; }
	TestTrue(TEXT("reports stale path"), Result->HasField(TEXT("conflict")));
	if (!Run(TEXT("readScope"))) { return false; }
	Request->SetStringField(TEXT("revision"), Result->GetStringField(TEXT("revision")));
	Request->SetStringField(TEXT("buffer"), Buffer + TEXT("// local edit"));
	if (!Run(TEXT("previewEdit"), false)) { return false; }
	Request->SetStringField(TEXT("buffer"), Buffer.Replace(TEXT("ParticleState();"), TEXT("MissingScopeProbeModule();")));
	Request->SetStringField(TEXT("bufferRevision"), TEXT("draft-3"));
	if (!Run(TEXT("readScope"))) { return false; }
	Request->SetStringField(TEXT("revision"), Result->GetStringField(TEXT("revision")));
	if (!Run(TEXT("previewEdit"), false)) { return false; }
	TestFalse(TEXT("failed preflight grants no approval"), Result->HasField(TEXT("reviewId")));
	Request->SetStringField(TEXT("buffer"), Buffer);
	Request->SetStringField(TEXT("bufferRevision"), TEXT("draft-4"));
	if (!Run(TEXT("readScope"))) { return false; }
	Request->SetStringField(TEXT("revision"), Result->GetStringField(TEXT("revision")));
	if (!Run(TEXT("previewEdit"))) { return false; }
	TestTrue(TEXT("no disk mutation"), File.IsCurrent());
	return true;
}
#endif
