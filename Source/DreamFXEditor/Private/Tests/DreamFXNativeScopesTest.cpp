#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Native/DreamFXNativeScopes.h"
#include "Native/DreamFXNativeSnapshot.h"
#include "NiagaraSystem.h"
#include "UObject/Package.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXNativeScopeReadTest,
	"DreamFX.Native.Scopes.Read",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXNativeScopeReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::NativeScopes;
	const FString Asset = TEXT("/DreamFX/CheatSheet/NS_CheatSheetSparks.NS_CheatSheetSparks");
	UNiagaraSystem* System = LoadObject<UNiagaraSystem>(nullptr, *Asset);
	if (!TestNotNull(TEXT("Build the CheatSheet sample before this test"), System)) { return false; }
	const bool bDirty = System->GetOutermost()->IsDirty();
	FString Error;
	const FObject Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("asset"), Asset);
	Request->SetStringField(TEXT("action"), TEXT("outline"));
	Request->SetNumberField(TEXT("budgetBytes"), 1024);
	const FObject Page = MakeShared<FJsonObject>();
	if (!RunNativeScope(Request, Page, Error)) { AddError(Error); return false; }
	TestTrue(TEXT("bound compact response"), FTCHARToUTF8(*Compact(Page)).Length() <= 1024);
	TestTrue(TEXT("scopes continue"), Page->GetBoolField(TEXT("truncated")));
	TestTrue(TEXT("provenance detected"), Page->GetBoolField(TEXT("managed")));
	Request->SetNumberField(TEXT("offset"), Page->GetIntegerField(TEXT("nextOffset")));
	const FObject Next = MakeShared<FJsonObject>();
	if (!RunNativeScope(Request, Next, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("paging preserves revision"), Next->GetStringField(TEXT("revision")), Page->GetStringField(TEXT("revision")));
	Request->SetNumberField(TEXT("offset"), -1);
	TestFalse(TEXT("bad page rejected"), RunNativeScope(Request, MakeShared<FJsonObject>(), Error));
	Request->SetNumberField(TEXT("offset"), 0);
	Request->SetNumberField(TEXT("budgetBytes"), 1048576);
	const FObject Full = MakeShared<FJsonObject>();
	if (!RunNativeScope(Request, Full, Error)) { AddError(Error); return false; }
	FString Scope, Revision;
	bool bRenderer = false, bUser = false;
	for (const TSharedPtr<FJsonValue>& Value : Full->GetArrayField(TEXT("scopes")))
	{
		const TSharedPtr<FJsonObject>& Row = Value->AsObject();
		const FString Kind = Row->GetStringField(TEXT("kind"));
		bRenderer |= Kind == TEXT("renderer");
		bUser |= Kind == TEXT("user");
		if (Kind == TEXT("input") && Row->GetStringField(TEXT("name")) == TEXT("Gravity"))
		{
			Scope = Row->GetStringField(TEXT("scope"));
			Revision = Row->GetStringField(TEXT("revision"));
		}
	}
	TestTrue(TEXT("renderer and user scopes present"), bRenderer && bUser);
	if (!TestTrue(TEXT("real Gravity input found"), !Scope.IsEmpty())) { return false; }
	Request->SetStringField(TEXT("action"), TEXT("readScope"));
	Request->SetStringField(TEXT("scope"), Scope + TEXT("-stale"));
	TestFalse(TEXT("stale path rejected"), RunNativeScope(Request, MakeShared<FJsonObject>(), Error));
	Request->SetStringField(TEXT("scope"), Scope);
	const FObject Input = MakeShared<FJsonObject>();
	if (!RunNativeScope(Request, Input, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("heading and detail use the same version"), Input->GetStringField(TEXT("revision")), Revision);
	TestEqual(TEXT("literal obtained from the particle update script"),
		Input->GetObjectField(TEXT("detail"))->GetStringField(TEXT("value")), FString(TEXT("(0, 0, -680)")));
	TestFalse(TEXT("generated asset read-only"), Input->GetBoolField(TEXT("editable")));
	TestEqual(TEXT("original dirtiness preserved"), System->GetOutermost()->IsDirty(), bDirty);
	return true;
}

#endif
