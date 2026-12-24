#include "Workbench/DreamFXTuning.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXTuningTest, "DreamFX.Workbench.Parameters",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXTuningTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	FWorkbenchTuning Session;
	Session.Source.Path = TEXT("Test.dfs");
	Session.Source.Text = TEXT("System(Name=\"Test\", Root=\"Game\") {\r\n")
		TEXT(" Properties = { Color Tint = (1, /* green */ 0.5, 0, 1); // 粒子\r\n")
		TEXT(" int Count = 8; bool Enabled = false; float Rate = -15.0; }\r\n}");
	Session.Parameters = {
		{TEXT("User.Tint"), TEXT("Color"), {1, .5, 0, 1}, {1, .25, 0, 1}},
		{TEXT("User.Count"), TEXT("int"), {8}, {64}},
		{TEXT("User.Enabled"), TEXT("bool"), {0}, {1}},
		{TEXT("User.Rate"), TEXT("float"), {-15}, {23}}
	};

	FString Rewritten, Error;
	TestEqual(TEXT("four edits"), Session.CountChanges(), 4);
	if (!Session.Rewrite(Rewritten, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("only literal spans change"), Rewritten, Session.Source.Text
		.Replace(TEXT("0.5"), TEXT("0.25")).Replace(TEXT("8"), TEXT("64"))
		.Replace(TEXT("false"), TEXT("true")).Replace(TEXT("-15.0"), TEXT("23.0")));
	Session.Parameters[1].Value[0] = .25;
	TestFalse(TEXT("fractional int"), Session.Rewrite(Rewritten, Error));
	Session.Parameters[1].Value = Session.Parameters[1].Default;
	Session.Parameters[0].Default[2] = 1;
	TestFalse(TEXT("asset default differs"), Session.Rewrite(Rewritten, Error));
	Session.Parameters[0].Default[2] = 0;
	Session.Source.Text.ReplaceInline(TEXT("-15.0"), TEXT("1.0 - 16.0"));
	TestFalse(TEXT("expression refused"), Session.Rewrite(Rewritten, Error));
	Session.Source.Text.ReplaceInline(TEXT("1.0 - 16.0"), TEXT("- /* keep me */ 15.0"));
	TestFalse(TEXT("embedded comment preserved"), Session.Rewrite(Rewritten, Error));
	Session.Parameters.Last().Value = Session.Parameters.Last().Default;
	TestTrue(TEXT("reset allows other edits"), Session.Rewrite(Rewritten, Error));

	UNiagaraSystem* System = NewObject<UNiagaraSystem>();
	FNiagaraVariable Speed(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Speed"));
	System->GetExposedParameters().SetParameterValue(210.f, Speed, true);
	Session.Read(System);
	FTuningParameter* Row = Session.Parameters.FindByPredicate([](const FTuningParameter& P) { return P.Name == TEXT("User.Speed"); });
	if (!TestNotNull(TEXT("exposed parameter"), Row) || !TestEqual(TEXT("scalar"), Row->Value.Num(), 1)) { return false; }
	TestEqual(TEXT("real default"), Row->Value[0], 210.);
	Row->Value[0] = 42.;
	TestFalse(TEXT("unstamped systems are preview-only"), Session.Apply(System, Rewritten, Error));
	Session.Read(System);
	TestEqual(TEXT("no mutation of the asset"), Session.CountChanges(), 0);
	return true;
}
#endif
