#include "Misc/AutomationTest.h"
#include "Misc/EngineVersionComparison.h"

#if WITH_AUTOMATION_TESTS && !UE_VERSION_OLDER_THAN(5, 8, 0)

#include "Decompiler/DreamFXDecompiler.h"
#include "DreamFXParser.h"
#include "Generation/DreamFXGenerator.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSystem.h"
#include "Schema/DreamFXSettings.h"
#include "UObject/GCObjectScopeGuard.h"

namespace UE::DreamFX::Editor::RoundTripRegression
{
	UNiagaraSystem* Build(FAutomationTestBase& Test, const FString& Source);
	FDecompileResult Export(FAutomationTestBase& Test, UNiagaraSystem* System);
}

namespace UE::DreamFX::Editor::NativeInheritanceRegression
{
	UNiagaraEmitter* MakeParent(FAutomationTestBase& Test, const FString& Suffix);
	FString SourceText(const FString& Name, const FString& ParentPath, const FString& Body, const FString& Version);
	FGenerateResult Build(FAutomationTestBase& Test, const FString& Source);
}

namespace UE::DreamFX::Editor::PlatformSettings
{
	bool Reject(FAutomationTestBase& Test, const TCHAR* Settings)
	{
		const FString Name = TEXT("DreamFXAutomation/NS_InvalidPlatform_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString Source = FString::Printf(TEXT("System(Name=\"%s\",Root=\"Game\"){ Settings={%s} Emitter E {} }"), *Name, Settings);
		FDocument Document;
		FDiagnosticSink Diagnostics;
		if (!Test.TestTrue(Settings, FParser::ParseText(Source, TEXT("Platform.dfs"), Document, Diagnostics)))
		{
			Test.AddError(Diagnostics.FormatAll());
			return false;
		}
		FGenerateOptions Options;
		Options.bForce = true;
		Options.bSave = false;
		const auto Result = FGenerator::Generate(Document, Options, Diagnostics);
		Test.TestFalse(Settings, Result.bSucceeded);
		Test.TestTrue(TEXT("rejected during planning"), Diagnostics.FormatAll().Contains(TEXT("DFX3020")));
		Test.TestNull(TEXT("no target created"), Result.System);
		return true;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXPlatformSettings,
	"DreamFX.Native.Settings.PlatformSet",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXPlatformSettings::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::RoundTripRegression;
	for (const TCHAR* Invalid : {
		TEXT("PlatformSet=\"{}\";"), TEXT("PlatformSet=platform(1);"),
		TEXT("PlatformSet=platform(QualityLevelMask=1,QualityLevelMask=2);"),
		TEXT("PlatformSet=platform(Unknown=true);"), TEXT("QualityLevelMask=2147483648;"),
		TEXT("PlatformSet=platform(DeviceProfileStates=[profile(ProfileName=\"DFX_A\",SetQualityLevelMask=-1)]);"),
		TEXT("PlatformSet=platform(DeviceProfileStates=[profile(ProfileName=\"DFX_A\"),profile(ProfileName=\"dfx_a\")]);"),
		TEXT("PlatformSet=platform(CVarConditions=[condition(CVarName=\"r.ViewDistanceScale\",FailResponse=Unknown)]);"),
		TEXT("QualityLevelMask=2;PlatformSet=platform();"), TEXT("PlatformSet=platform();QualityLevelMask=2;") })
	{
		if (!PlatformSettings::Reject(*this, Invalid)) { return false; }
	}
#if UE_VERSION_OLDER_THAN(5, 9, 0)
	UNiagaraSystem* Original = Build(*this, TEXT(R"(
System(Name="Unused", Root="Game") {
    Settings = {
        PlatformSet=platform(QualityLevelMask=31, DeviceProfileStates=[
            profile(ProfileName="DFX_Low", QualityLevelMask=1, SetQualityLevelMask=4294967295),
            profile(ProfileName="DFX_High", QualityLevelMask=16, SetQualityLevelMask=16)
        ]);
    }
    Emitter E {
        Settings = {
            PlatformSet=platform(QualityLevelMask=29, CVarConditions=[
                condition(CVarName="r.ViewDistanceScale", FailResponse=None, UseMaxFloat=false, MaxFloat=3.5)
            ]);
        }
    }
})"));
	if (!TestNotNull(TEXT("valid records recover"), Original)) { return false; }
	FGCObjectScopeGuard OriginalGuard(Original);
	const auto First = Export(*this, Original);
	UNiagaraSystem* Mirror = Build(*this, First.Source);
	if (!TestNotNull(TEXT("fresh platform target"), Mirror)) { return false; }
	FGCObjectScopeGuard MirrorGuard(Mirror);
	const auto& Platforms = Mirror->GetScalabilityPlatformSet();
	TestEqual(TEXT("system mask"), Platforms.QualityLevelMask, 31);
	if (!TestEqual(TEXT("two ordered profiles"), Platforms.DeviceProfileStates.Num(), 2)) { return false; }
	TestEqual(TEXT("first profile"), Platforms.DeviceProfileStates[0].ProfileName, FName(TEXT("DFX_Low")));
	TestEqual(TEXT("second profile"), Platforms.DeviceProfileStates[1].ProfileName, FName(TEXT("DFX_High")));
	TestEqual(TEXT("full unsigned mask"), Platforms.DeviceProfileStates[0].SetQualityLevelMask, static_cast<uint32>(MAX_uint32));
	TestEqual(TEXT("selected profile levels"), Platforms.DeviceProfileStates[1].QualityLevelMask, 16u);
	if (!TestEqual(TEXT("single emitter"), Mirror->GetEmitterHandles().Num(), 1)) { return false; }
	const auto* Data = Mirror->GetEmitterHandles()[0].GetEmitterData();
	if (!TestNotNull(TEXT("native emitter"), Data)) { return false; }
	TestEqual(TEXT("independent emitter mask"), Data->Platforms.QualityLevelMask, 29);
	if (!TestEqual(TEXT("one condition"), Data->Platforms.CVarConditions.Num(), 1)) { return false; }
	const auto& Condition = Data->Platforms.CVarConditions[0];
	TestFalse(TEXT("maximum disabled"), Condition.bUseMaxFloat != 0);
	TestEqual(TEXT("inactive threshold retained"), Condition.MaxFloat, 3.5f);
	TestTrue(TEXT("condition response"), Condition.FailResponse == ENiagaraCVarConditionResponse::None);
	const auto Second = Export(*this, Mirror);
	TArray<FString> Lines;
	First.Source.ParseIntoArrayLines(Lines);
	int32 Count = 0;
	for (const auto& Line : Lines)
	{
		if (Line.Contains(TEXT("PlatformSet = ")))
		{
			++Count;
			TestTrue(TEXT("canonical platform record re-export"), Second.Source.Contains(Line));
		}
	}
	TestEqual(TEXT("one full record per owner"), Count, 2);
#else
	if (!PlatformSettings::Reject(*this, TEXT("PlatformSet=platform(QualityLevelMask=7);"))) { return false; }
	UNiagaraSystem* System = Build(*this, TEXT("System(Name=\"Unused\", Root=\"Game\"){ Emitter E {} }"));
	if (!TestNotNull(TEXT("legacy source still builds"), System)) { return false; }
	FGCObjectScopeGuard Guard(System);
	System->GetScalabilityPlatformSet().QualityLevelMask = 7;
	FDiagnosticSink Diagnostics;
	const auto Result = FDecompiler::Decompile(System, TEXT("Game"), Diagnostics);
	TestTrue(TEXT("non-default read-only mask produces gap"), Result.UnsupportedFeatures.ContainsByPredicate(
		[](const FString& Gap) { return Gap.Contains(TEXT("Platforms.QualityLevelMask")); }));
#endif
	return true;
}

#if UE_VERSION_OLDER_THAN(5, 9, 0)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXInheritedPlatformSettings,
	"DreamFX.Native.Settings.InheritedPlatform",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXInheritedPlatformSettings::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::NativeInheritanceRegression;
	const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UNiagaraEmitter* Parent = MakeParent(*this, Suffix);
	if (!TestNotNull(TEXT("parent"), Parent)) { return false; }
	FGCObjectScopeGuard ParentGuard(Parent);
	auto& Profiles = Parent->GetLatestEmitterData()->Platforms.DeviceProfileStates;
	auto& Entry = Profiles.AddDefaulted_GetRef();
	Entry.ProfileName = TEXT("DFX_Parent");
	Entry.SetQualityLevelMask = 3;
	Entry.QualityLevelMask = 1;
	const FString Name = TEXT("DreamFXAutomation/NS_Platform_") + Suffix;
	const FString Version = Parent->GetExposedVersion().VersionGuid.ToString();
	const auto Mask = Build(*this, SourceText(Name, Parent->GetPathName(), TEXT("Settings={QualityLevelMask=13;}"), Version));
	if (!TestNotNull(TEXT("mask child"), Mask.System)) { return false; }
	FGCObjectScopeGuard MaskGuard(Mask.System);
	if (!TestEqual(TEXT("one mask child"), Mask.System->GetEmitterHandles().Num(), 1)) { return false; }
	const auto* MaskData = Mask.System->GetEmitterHandles()[0].GetEmitterData();
	if (!TestNotNull(TEXT("mask data"), MaskData)) { return false; }
	TestEqual(TEXT("leaf update retains profiles"), MaskData->Platforms.DeviceProfileStates.Num(), 1);
	TestEqual(TEXT("leaf update changes mask"), MaskData->Platforms.QualityLevelMask, 13);
	const auto Cleared = Build(*this, SourceText(Name, Parent->GetPathName(), TEXT("Settings={PlatformSet=platform();}"), Version));
	if (!TestNotNull(TEXT("cleared child"), Cleared.System)) { return false; }
	const auto Exported = RoundTripRegression::Export(*this, Cleared.System);
	TestTrue(TEXT("empty replacement clears parent filters"), Exported.Source.Contains(TEXT("PlatformSet = platform();")));
	UNiagaraSystem* Mirror = RoundTripRegression::Build(*this, Exported.Source);
	if (!TestNotNull(TEXT("native mirror"), Mirror) || !TestEqual(TEXT("one mirror child"), Mirror->GetEmitterHandles().Num(), 1)) { return false; }
	const auto* MirrorData = Mirror->GetEmitterHandles()[0].GetEmitterData();
	if (!TestNotNull(TEXT("native mirror data"), MirrorData)) { return false; }
	TestTrue(TEXT("no inherited profiles after explicit clear"), MirrorData->Platforms.DeviceProfileStates.IsEmpty());
	TestEqual(TEXT("original parent profiles unchanged"), Parent->GetLatestEmitterData()->Platforms.DeviceProfileStates.Num(), 1);
	return true;
}
#endif
#endif
