#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Generation/DreamFXProvenance.h"
#include "Misc/ScopeExit.h"
#include "Native/DreamFXNativeScopes.h"
#include "Native/DreamFXNativeSnapshot.h"
#include "NiagaraSystem.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXNativeScopeDraftTest,
	"DreamFX.Native.Scopes.Draft",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXNativeScopeDraftTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::NativeScopes;
	UNiagaraSystem* Sample = LoadObject<UNiagaraSystem>(nullptr,
		TEXT("/DreamFX/CheatSheet/NS_CheatSheetSparks.NS_CheatSheetSparks"));
	if (!TestNotNull(TEXT("build the sample first"), Sample)) { return false; }
	UPackage* Package = CreatePackage(*(TEXT("/Temp/DreamFXScope_") + FGuid::NewGuid().ToString()));
	TStrongObjectPtr<UNiagaraSystem> Original(DuplicateObject<UNiagaraSystem>(Sample, Package, TEXT("NS_Review")));
	if (!TestNotNull(TEXT("isolated fixture"), Original.Get())) { return false; }
	Original->ClearFlags(RF_Public | RF_Standalone);
	FProvenance::Clear(Original.Get());
	ON_SCOPE_EXIT { Package->SetDirtyFlag(false); };
	Package->SetDirtyFlag(true);
	const FObject Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("action"), TEXT("readScope"));
	Request->SetStringField(TEXT("asset"), Original->GetPathName());
	Request->SetStringField(TEXT("scope"), TEXT("Gravity"));
	FString Error;
	const FObject Read = MakeShared<FJsonObject>();
	if (!RunNativeScope(Request, Read, Error)) { AddError(Error); return false; }
	const FString Scope = Read->GetStringField(TEXT("scope"));
	const FString Revision = Read->GetStringField(TEXT("revision"));
	Request->SetStringField(TEXT("scope"), Scope);
	Request->SetStringField(TEXT("action"), TEXT("previewEdit"));
	Request->SetStringField(TEXT("value"), TEXT("(0, 0, -450)"));
	Request->SetStringField(TEXT("revision"), Revision + TEXT("stale"));
	TestFalse(TEXT("stale revision"), RunNativeScope(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("reports conflict"), Error.Contains(TEXT("conflict")));
	Request->SetStringField(TEXT("revision"), Revision);
	for (const TCHAR* Bad : { TEXT("(0,0,1e)"), TEXT("User.Speed"), TEXT("(NaN,0,0)"), TEXT("(0,0,1,2)"), TEXT("(0,0,-680)") })
	{
		Request->SetStringField(TEXT("value"), Bad);
		TestFalse(TEXT("invalid or unchanged value"), RunNativeScope(Request, MakeShared<FJsonObject>(), Error));
	}
	Request->SetStringField(TEXT("value"), TEXT("(0, 0, -450)"));
	const FObject Preview = MakeShared<FJsonObject>();
	if (!RunNativeScope(Request, Preview, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("default target"), Preview->GetStringField(TEXT("target")), FString(TEXT("transient")));
	Request->SetStringField(TEXT("action"), TEXT("applyEdit"));
	Request->SetStringField(TEXT("reviewId"), Preview->GetStringField(TEXT("reviewId")));
	TestFalse(TEXT("no implicit selection"), RunNativeScope(Request, MakeShared<FJsonObject>(), Error));
	TArray<TSharedPtr<FJsonValue>> Selection{ MakeShared<FJsonValueString>(Scope) };
	Request->SetArrayField(TEXT("selected"), Selection);
	Request->SetStringField(TEXT("value"), TEXT("(0, 0, -451)"));
	TestFalse(TEXT("different value"), RunNativeScope(Request, MakeShared<FJsonObject>(), Error));
	Request->SetStringField(TEXT("value"), TEXT("(0, 0, -450)"));
	const FObject Applied = MakeShared<FJsonObject>();
	if (!RunNativeScope(Request, Applied, Error)) { AddError(Error); return false; }
	TestFalse(TEXT("one use"), RunNativeScope(Request, MakeShared<FJsonObject>(), Error));
	TestFalse(TEXT("no pending original save"), Applied->GetBoolField(TEXT("pendingSave")));
	Request->SetStringField(TEXT("action"), TEXT("readScope"));
	const FObject Current = MakeShared<FJsonObject>();
	if (!RunNativeScope(Request, Current, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("original unchanged"), Current->GetStringField(TEXT("revision")), Revision);
	TestTrue(TEXT("unsaved edits preserved"), Package->IsDirty());
	Request->SetStringField(TEXT("asset"), Applied->GetStringField(TEXT("draftAsset")));
	const FObject Draft = MakeShared<FJsonObject>();
	if (!RunNativeScope(Request, Draft, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("draft has edited value"), Draft->GetObjectField(TEXT("detail"))->GetStringField(TEXT("value")),
		FString(TEXT("(0, 0, -450)")));
	return true;
}

#endif
