#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "Native/DreamFXScopes.h"
#include "Serialization/JsonSerializer.h"
#include "SourceFiles/DreamFXPaths.h"
#include "UObject/Package.h"
#include "WriteBack/DreamFXReviewedSource.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXSourceScopeReadTest, "DreamFX.Native.SourceScopes.Read",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXSourceScopeReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const FString Package = TEXT("/DreamFX/CheatSheet/NS_CheatSheetSparks");
	UPackage* Before = FindPackage(nullptr, *Package);
	const bool bDirty = Before && Before->IsDirty();
	const FSourceRoot* Plugin = FDreamFXPaths::GetSourceRoots().FindByPredicate([](const FSourceRoot& R)
	{
		return R.RootToken == TEXT("Plugin.DreamFX");
	});
	if (!TestNotNull(TEXT("plugin source root"), Plugin)) { return false; }
	FReviewedSource Original;
	FString Error;
	if (!Original.Load(Plugin->Directory / TEXT("CheatSheet/NS_CheatSheetSparks.dfs"), Error))
	{
		AddError(Error);
		return false;
	}
	const auto Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("source"), Original.Path);
	auto Reply = MakeShared<FJsonObject>();
	auto Call = [&](const TCHAR* Action, const FString& Path, bool bExpect = true)
	{
		Request->SetStringField(TEXT("action"), Action);
		Request->SetStringField(TEXT("scope"), Path);
		Reply = MakeShared<FJsonObject>();
		const bool Ok = RunSourceScope(Request, Reply, Error);
		if (Ok != bExpect || (!Ok && Error.IsEmpty()))
		{
			AddError(FString(Action) + TEXT(" ") + Path + TEXT(" unexpected result: ") + Error);
			return false;
		}
		return true;
	};
	const FString Stack = TEXT("/emitter/Sparks/stack/ParticleUpdate");
	const FString Gravity = Stack + TEXT("/module/GravityForce/input/Gravity");
	if (!Call(TEXT("readScope"), Gravity)) { return false; }
	TestEqual(TEXT("literal"), Reply->GetStringField(TEXT("value")), FString(TEXT("(0, 0, -680)")));
	TestTrue(TEXT("local"), Reply->GetBoolField(TEXT("local")));
	TestTrue(TEXT("plugin source protected"), Reply->HasField(TEXT("diskBlocked")));
	const FString First = Reply->GetStringField(TEXT("revision"));
	if (!Call(TEXT("outline"), Gravity)) { return false; }
	TestEqual(TEXT("same version"), First, Reply->GetStringField(TEXT("revision")));
	if (!Call(TEXT("readScope"), TEXT("/user/SparkCount"))) { return false; }
	TestEqual(TEXT("declaration without trailing comment"), Reply->GetStringField(TEXT("text")), FString(TEXT("int   SparkCount = 24;")));

	const FString Long = FString::ChrN(30000, TEXT('x'));
	const FString Buffer = FString(TEXT("System(Name=\"NS_Scopes\") {\r\n")
		TEXT("Emitter Shared from \"../Emitters/E_MoonFlashCard\" { }\r\n")
		TEXT("Emitter Sparks { ParticleUpdate = { GravityForce(Gravity=(0,0,1)); GravityForce(Gravity=(0,0,2));\r\n")
		TEXT("GravityForce(Gravity=(0,0,3)) as Third; float Particles.Test = hlsl { /* ")) + Long
		+ TEXT(" */ 1.0 }; }\r\nStage Make = { } OnEvent(Source=Sparks, Event=Hit) = { }\r\n")
		TEXT("SpriteRenderer A { } SpriteRenderer B { } } }");
	Request->SetStringField(TEXT("buffer"), Buffer);
	if (!Call(TEXT("outline"), TEXT("/"), false)) { return false; }
	Request->SetStringField(TEXT("bufferRevision"), TEXT("editor:5"));
	Request->SetNumberField(TEXT("budgetBytes"), 2300);
	int32 Offset = 0, Seen = 0, Total = 0;
	FString Revision;
	do
	{
		Request->SetNumberField(TEXT("offset"), Offset);
		if (!Call(TEXT("outline"), TEXT("/"))) { return false; }
		FString Encoded;
		if (!FJsonSerializer::Serialize(Reply, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Encoded)))
		{
			AddError(TEXT("cannot measure outline"));
			return false;
		}
		TestTrue(TEXT("page fits encoded budget"), FTCHARToUTF8(*Encoded).Length() <= 2300);
		if (!Offset) { Revision = Reply->GetStringField(TEXT("revision")); }
		TestEqual(TEXT("paging does not change revision"), Reply->GetStringField(TEXT("revision")), Revision);
		Seen += Reply->GetArrayField(TEXT("scopes")).Num();
		Total = Reply->GetIntegerField(TEXT("total"));
		if (!Reply->TryGetNumberField(TEXT("nextOffset"), Offset)) { break; }
		if (!TestTrue(TEXT("page progresses"), Offset == Seen && Offset < Total)) { return false; }
	}
	while (Seen < Total);
	TestEqual(TEXT("enumerated every scope"), Seen, Total);
	TestTrue(TEXT("needed multiple pages"), Offset > 0);
	if (!Call(TEXT("readScope"), TEXT("/"))) { return false; }
	TestEqual(TEXT("entire buffer"), Reply->GetStringField(TEXT("text")), Buffer);
	TestEqual(TEXT("unabridged revision"), Reply->GetStringField(TEXT("revision")), Revision);
	if (!Call(TEXT("readScope"), Gravity, false)) { return false; }
	TestTrue(TEXT("both candidates"), Reply->GetArrayField(TEXT("candidates")).Num() >= 2);
	if (!Call(TEXT("readScope"), Stack + TEXT("/module/Third/input/Gravity"))) { return false; }
	TestEqual(TEXT("explicit alias"), Reply->GetStringField(TEXT("value")), FString(TEXT("(0,0,3)")));
	if (!Call(TEXT("readScope"), TEXT("/emitter/Shared/setting/LocalSpace"))) { return false; }
	TestFalse(TEXT("inherited from shared emitter"), Reply->GetBoolField(TEXT("local")));
	for (const TCHAR* Path : { TEXT("/emitter/Sparks/renderer/A"), TEXT("/emitter/Sparks/renderer/B"),
		TEXT("/emitter/Sparks/stage/Make"), TEXT("/emitter/Sparks/source/Sparks/event/Hit") })
	{
		if (!Call(TEXT("readScope"), Path)) { return false; }
	}
	Request->SetStringField(TEXT("bufferRevision"), TEXT("editor:6"));
	if (!Call(TEXT("readScope"), TEXT("/"))) { return false; }
	TestNotEqual(TEXT("buffer generation"), Reply->GetStringField(TEXT("revision")), Revision);
	Request->SetStringField(TEXT("bufferRevision"), TEXT("editor:7"));
	Request->SetStringField(TEXT("buffer"), TEXT("System(Name=\"NS_Child\", Parent=\"../Samples/NS_ToonHitSpark\") { ")
		TEXT("Emitter Sparks { ParticleUpdate = {} } }"));
	if (!Call(TEXT("readScope"), TEXT("/emitter/Sparks"))) { return false; }
	TestEqual(TEXT("child range after merging"), Reply->GetStringField(TEXT("text")), FString(TEXT("Emitter Sparks { ParticleUpdate = {} }")));
	if (!Call(TEXT("readScope"), TEXT("/user/SparkSpeed"))) { return false; }
	TestFalse(TEXT("inherited values are protected"), Reply->GetBoolField(TEXT("literalCandidate")));
	TestTrue(TEXT("parent owner"), Reply->GetStringField(TEXT("declaration")).EndsWith(TEXT("/Samples/NS_ToonHitSpark.dfs")));
	if (!Call(TEXT("readScope"), TEXT("/emitter/Flash/setting/LocalSpace"))) { return false; }
	TestTrue(TEXT("inherited fragment owner"), Reply->GetStringField(TEXT("declaration")).EndsWith(TEXT("/Emitters/E_MoonFlashCard.dfe")));
	TestTrue(TEXT("no writes"), Original.IsCurrent());
	TestTrue(TEXT("no load or creation"), Before == FindPackage(nullptr, *Package));
	TestTrue(TEXT("dirty flag unchanged"), !Before || Before->IsDirty() == bDirty);
	return true;
}
#endif
