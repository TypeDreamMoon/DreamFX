#include "Workbench/DreamFXTemplates.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "DreamFXParser.h"
#include "Generation/DreamFXGenerator.h"
#include "Misc/AutomationTest.h"
#include "NiagaraSystem.h"
#include "Workbench/DreamFXTuning.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXWorkbenchTemplatesTest, "DreamFX.Workbench.Templates",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXWorkbenchTemplatesTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	FString Text, Error;
	TestTrue(TEXT("multiple templates"), FWorkbenchTemplates::All().Num() >= 3);
	for (const TCHAR* BadName : {TEXT(""), TEXT("../Escape"), TEXT("x\\file"), TEXT("9"), TEXT("Two words"), TEXT("X.dfs"), TEXT("None"), TEXT("CON")})
	{
		TestFalse(TEXT("invalid asset name refused"), FWorkbenchTemplates::Expand(0, BadName, Text, Error));
	}
	TestFalse(TEXT("unknown template"), FWorkbenchTemplates::Expand(INDEX_NONE, TEXT("NS_X"), Text, Error));
	for (int32 I = 0; I < FWorkbenchTemplates::All().Num(); ++I)
	{
		const FString Name = FWorkbenchTemplates::All()[I].Name + TEXT("_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		if (!FWorkbenchTemplates::Expand(I, Name, Text, Error)) { AddError(Error); return false; }
		FDocument Doc;
		FDiagnosticSink Diagnostics;
		if (!FParser::ParseText(Text, Name + TEXT(".dfs"), Doc, Diagnostics)) { AddError(Diagnostics.FormatAll()); return false; }
		TestEqual(TEXT("targets the project"), Doc.Root, FString(TEXT("Game")));
		TestEqual(TEXT("name matches"), Doc.Name, TEXT("Effects/") + Name);
		FWorkbenchTuning Draft;
		UNiagaraSystem* Preview = FWorkbenchTemplates::Preview(I, Draft, Error);
		if (!TestNotNull(TEXT("live template preview"), Preview)) { AddError(Error); return false; }
		TestTrue(TEXT("preview never claims a project asset"), Preview->GetOutermost() == GetTransientPackage()
			&& Preview->HasAnyFlags(RF_Transient) && !Preview->HasAnyFlags(RF_Public | RF_Standalone));
		auto* Size = Draft.Parameters.FindByPredicate([](const FTuningParameter& P) { return P.Name == TEXT("User.Size"); });
		if (!TestNotNull(TEXT("template size"), Size)) { return false; }
		Size->Value[0] = 12.25;
		FString Edited;
		TestTrue(TEXT("new template defaults are writable in memory"), Draft.Rewrite(Edited, Error));
		TestTrue(TEXT("only the new value is in the edited text"), Edited.Contains(TEXT("Size = 12.25;")));
		Draft.Source.Text += TEXT(" ");
		FString Path;
		TestNull(TEXT("a stale preview cannot create a file"), FWorkbenchTemplates::Create(I, Name, Path, Error, &Draft));
		TestTrue(TEXT("creation failed before touching disk"), Path.IsEmpty());
		FGenerateOptions Options;
		Options.bForce = true;
		Options.bSave = false;
		const FGenerateResult Result = FGenerator::Generate(Doc, Options, Diagnostics);
		if (!Result.bSucceeded || !Result.System || Diagnostics.HasErrors())
		{
			AddError(Name + TEXT(" ") + Diagnostics.FormatAll());
			continue;
		}
		FWorkbenchTuning Tuning;
		Tuning.Read(Result.System);
		TestTrue(TEXT("compiled emitter"), !Result.System->GetEmitterHandles().IsEmpty());
		TestTrue(TEXT("controls are exposed"), Tuning.Parameters.Num() >= 4);
		TestEqual(TEXT("all properties reflected"), Tuning.Parameters.Num(), Doc.Parameters.Num());
	}
	return true;
}
#endif
