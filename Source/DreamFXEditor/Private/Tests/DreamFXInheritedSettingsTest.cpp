#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Generation/DreamFXPlanDigest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXInheritedSettingsScope,
	"DreamFX.Native.Settings.ParentResetScope",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXInheritedSettingsScope::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	FPlanDigest Old;
	Old.EmitterOrder = { TEXT("Child"), TEXT("Sibling") };
	Old.Emitters.Add(TEXT("Child")).Parent = TEXT("Parent@Version");
	Old.Emitters.FindChecked(TEXT("Child")).Properties = TEXT("seed+importance+local");
	Old.Emitters.Add(TEXT("Sibling")).Properties = TEXT("before");
	FIncrementalScope Scope;
	FString Why;
	for (const TCHAR* NewProperties : { TEXT("local"), TEXT("empty") })
	{
		FPlanDigest New = Old;
		New.Emitters.FindChecked(TEXT("Child")).Properties = NewProperties;
		if (!TestTrue(TEXT("fast backend can rebuild the child"), DecideIncrementalScope(Old, New, Scope, Why, true))) { return false; }
		const FEmitterChange* Child = Scope.FindEmitter(TEXT("Child"));
		if (!TestNotNull(TEXT("child in plan"), Child)) { return false; }
		TestTrue(TEXT("restore the whole parent baseline"), Child->Action == EEmitterAction::Rebuild);
		TestNull(TEXT("unrelated sibling untouched"), Scope.FindEmitter(TEXT("Sibling")));
		TestFalse(TEXT("stock backend falls back to a full rebuild"), DecideIncrementalScope(Old, New, Scope, Why, false));
		TestTrue(TEXT("fallback identifies the child"), Why.Contains(TEXT("Child")));
	}
	FPlanDigest New = Old;
	New.Emitters.FindChecked(TEXT("Sibling")).Properties = TEXT("after");
	for (const bool bFast : { true, false })
	{
		if (!TestTrue(TEXT("ordinary patch still possible"), DecideIncrementalScope(Old, New, Scope, Why, bFast))) { return false; }
		TestNull(TEXT("unchanged native child untouched"), Scope.FindEmitter(TEXT("Child")));
		const FEmitterChange* Sibling = Scope.FindEmitter(TEXT("Sibling"));
		if (!TestNotNull(TEXT("ordinary emitter in plan"), Sibling)) { return false; }
		TestTrue(TEXT("ordinary emitter remains a settings patch"),
			Sibling->Action == EEmitterAction::Partial && Sibling->bProperties);
	}
	return true;
}
#endif
