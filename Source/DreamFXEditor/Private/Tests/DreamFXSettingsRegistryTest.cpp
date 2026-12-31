#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Decompiler/DreamFXDecompiler.h"
#include "Dom/JsonObject.h"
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXSettingsFieldRegistry,
	"DreamFX.Native.Settings.FieldRegistry",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXSettingsFieldRegistry::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;

	// Independent source spellings and native paths. Every supported field needs a fixture.
	struct FCase { bool bSystem; const TCHAR* Name; const TCHAR* Path; const TCHAR* Literal; };
	const FCase Cases[] = {
		{ true, TEXT("EffectType"), TEXT("EffectType"), TEXT("\"/Game/Fixture/FX_Type.FX_Type\"") },
		{ true, TEXT("WarmupTime"), TEXT("WarmupTime"), TEXT("2") },
		{ true, TEXT("FixedTickDelta"), TEXT("bFixedTickDelta"), TEXT("true") },
		{ true, TEXT("FixedTickDeltaTime"), TEXT("FixedTickDeltaTime"), TEXT("0.125") },
		{ true, TEXT("Determinism"), TEXT("bDeterminism"), TEXT("true") },
		{ true, TEXT("RandomSeed"), TEXT("RandomSeed"), TEXT("751") },
		{ true, TEXT("InitialOwnerVelocityFromActor"), TEXT("bInitialOwnerVelocityFromActor"), TEXT("false") },
		{ true, TEXT("UseFixedBounds"), TEXT("bFixedBounds"), TEXT("true") },
		{ true, TEXT("FixedBounds"), TEXT("FixedBounds"), TEXT("box(-20.0, -30.0, -40.0, 50.0, 60.0, 70.0)") },
		{ false, TEXT("SimTarget"), TEXT("SimTarget"), TEXT("GPU") },
		{ false, TEXT("LocalSpace"), TEXT("bLocalSpace"), TEXT("true") },
		{ false, TEXT("Determinism"), TEXT("bDeterminism"), TEXT("true") },
		{ false, TEXT("RandomSeed"), TEXT("RandomSeed"), TEXT("513") },
		{ false, TEXT("AllocationMode"), TEXT("AllocationMode"), TEXT("Manual") },
		{ false, TEXT("PreAllocationCount"), TEXT("PreAllocationCount"), TEXT("76") },
		{ false, TEXT("InterpolatedSpawning"), TEXT("InterpolatedSpawnMode"), TEXT("RunUpdateScript") },
		{ false, TEXT("CalculateBoundsMode"), TEXT("CalculateBoundsMode"), TEXT("Fixed") },
		{ false, TEXT("FixedBounds"), TEXT("FixedBounds"), TEXT("box(-11.0, -22.0, -33.0, 11.0, 22.0, 33.0)") },
		{ false, TEXT("RequiresPersistentIDs"), TEXT("bRequiresPersistentIDs"), TEXT("true") },
		{ false, TEXT("Enabled"), TEXT("bIsEnabled"), TEXT("false") },
		{ false, TEXT("QualityLevelMask"), TEXT("Platforms.QualityLevelMask"), TEXT("13") },
	};
	TestEqual(TEXT("fixture count"), GetSettingMappings(true).Num() + GetSettingMappings(false).Num(),
		static_cast<int32>(UE_ARRAY_COUNT(Cases)));
	for (const FCase& Case : Cases)
	{
		const FSettingMapping* Field = FindSettingMapping(Case.Name, Case.bSystem);
		if (!TestNotNull(Case.Name, Field)) { continue; }
		TestTrue(Case.Name, Field->CanGenerate() && Field->CanExport());
		FString Reason;
		if (!Field->ResolveProperty(Reason)) { AddError(FString(Case.Name) + TEXT(" - ") + Reason); }
		TestTrue(Case.Name, (Field->Owner == ESettingOwner::System) == Case.bSystem);
		TestEqual(Case.Name, FString(Field->PropertyName), FString(Case.Path));
		const FString Setting = FString::Printf(TEXT("Settings = { %s = %s; }"), Case.Name, Case.Literal);
		const FString Source = TEXT("System(Name=\"Fixture\",Root=\"Game\") { ")
			+ (Case.bSystem ? Setting + TEXT(" Emitter E {}") : TEXT("Emitter E { ") + Setting + TEXT(" }")) + TEXT(" }");
		FDocument Document;
		FDiagnosticSink Diagnostics;
		if (!TestTrue(Case.Name, FParser::ParseText(Source, TEXT("Settings.dfs"), Document, Diagnostics)))
		{
			AddError(Diagnostics.FormatAll()); continue;
		}
		const FPropertyEntry& Entry = Case.bSystem ? Document.Settings[0] : Document.Emitters[0].Settings[0];
		TSharedPtr<FJsonValue> Value;
		if (!TestTrue(Case.Name, LowerDeclaredPropertyToJson(Entry, Case.bSystem, Document.Root, nullptr, Value))) { continue; }
		FString Spelling, Why;
		if (!TestTrue(Case.Name, Field->RenderValue(Value, Spelling, Why))) { AddError(Why); continue; }
		TestEqual(Case.Name, Spelling, FString(Case.Literal));
	}
	TestNull(TEXT("no raw native key fallback"), FindSettingMapping(TEXT("bLocalSpace"), false));
	TestNull(TEXT("no implicit settings for a struct"), FindSettingMapping(TEXT("Platforms"), false));
	TestNull(TEXT("scope is enforced"), FindSettingMapping(TEXT("LocalSpace"), true));
	FString Text, Why;
	TestFalse(TEXT("truncated path rejected"), RenderSettingSource(TEXT("QualityLevelMask"), false,
		TEXT("{\"Platforms\":9}"), Text, Why));
	TestTrue(TEXT("normalized nested path recovered"), RenderSettingSource(TEXT("QualityLevelMask"), false,
		TEXT("{\"platforms\":{\"qualityLevelMask\":13}}"), Text, Why));
	TestEqual(TEXT("exact mask"), Text, FString(TEXT("13")));
	for (const TCHAR* Pair : { TEXT("CPUSim CPU"), TEXT("GPUComputeSim GPU"), TEXT("AutomaticEstimate Automatic"),
		TEXT("ManualEstimate Manual"), TEXT("FixedCount Fixed") })
	{
		FString Native, Alias;
		FString(Pair).Split(TEXT(" "), &Native, &Alias);
		const FSettingMapping* Field = FindSettingMapping(Native.EndsWith(TEXT("Sim")) ? TEXT("SimTarget") : TEXT("AllocationMode"), false);
		if (!TestNotNull(Pair, Field)) { continue; }
		TestEqual(Pair, Field->ToNativeToken(Alias.ToLower()), Native);
		TestTrue(Pair, Field->RenderValue(MakeShared<FJsonValueString>(Native), Text, Why));
		TestEqual(Pair, Text, Alias);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXSettingsInactiveValues,
	"DreamFX.Native.Settings.InactiveValues",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXSettingsInactiveValues::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::RoundTripRegression;
	UNiagaraSystem* Original = Build(*this, TEXT(R"(
System(Name="Unused",Root="Game") {
    Settings = { FixedTickDelta=false; FixedTickDeltaTime=0.125; Determinism=false; RandomSeed=751;
                 UseFixedBounds=false; FixedBounds=box(-20,-30,-40,50,60,70); }
    Emitter E {
        Settings = { CalculateBoundsMode=Dynamic; FixedBounds=box(-11,-22,-33,11,22,33);
                     RandomSeed=513; Determinism=false; QualityLevelMask=13;
                     AllocationMode=Manual; PreAllocationCount=76; }
    }
})"));
	if (!TestNotNull(TEXT("source builds"), Original)) { return false; }
	FGCObjectScopeGuard OriginalGuard(Original);
	const FDecompileResult First = Export(*this, Original);
	UNiagaraSystem* Mirror = Build(*this, First.Source);
	if (!TestNotNull(TEXT("export builds in a fresh target"), Mirror)) { return false; }
	FGCObjectScopeGuard MirrorGuard(Mirror);
	const FDecompileResult Second = Export(*this, Mirror);
	for (const TCHAR* Expected : { TEXT("FixedTickDeltaTime = 0.125;"), TEXT("UseFixedBounds = false;"),
		TEXT("RandomSeed = 751;"), TEXT("RandomSeed = 513;"), TEXT("AllocationMode = Manual;"),
		TEXT("FixedBounds = box(-11.0, -22.0, -33.0, 11.0, 22.0, 33.0);"), TEXT("QualityLevelMask = 13;") })
	{
		TestTrue(Expected, First.Source.Contains(Expected) && Second.Source.Contains(Expected));
	}
	TestFalse(TEXT("disabled tick remains disabled"), Mirror->HasFixedTickDelta());
	TestFalse(TEXT("disabled bounds remain disabled"), Mirror->bFixedBounds != 0);
	if (!TestEqual(TEXT("single emitter"), Mirror->GetEmitterHandles().Num(), 1)) { return false; }
	const auto* Data = Mirror->GetEmitterHandles()[0].GetEmitterData();
	if (!TestNotNull(TEXT("mirror data"), Data)) { return false; }
	TestTrue(TEXT("bounds remain dynamic"), Data->CalculateBoundsMode == ENiagaraEmitterCalculateBoundMode::Dynamic);
	TestTrue(TEXT("dormant box survives"), Data->FixedBounds.Min == FVector(-11,-22,-33) && Data->FixedBounds.Max == FVector(11,22,33));
	TestFalse(TEXT("seed remains inactive"), Data->bDeterminism);
	TestEqual(TEXT("inactive seed retained"), Data->RandomSeed, 513);
	TestEqual(TEXT("manual allocation count retained"), Data->PreAllocationCount, 76);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXSettingsParentReset,
	"DreamFX.Native.Settings.ParentReset",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXSettingsParentReset::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::NativeInheritanceRegression;
	const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UNiagaraEmitter* Parent = MakeParent(*this, Suffix);
	if (!TestNotNull(TEXT("parent"), Parent)) { return false; }
	FGCObjectScopeGuard ParentGuard(Parent);
	Parent->GetLatestEmitterData()->RandomSeed = 83;
	const FString Name = TEXT("DreamFXAutomation/NS_Seed_") + Suffix;
	const FString Version = Parent->GetExposedVersion().VersionGuid.ToString();
	const FGenerateResult Changed = Build(*this, SourceText(Name, Parent->GetPathName(),
		TEXT("Settings = { RandomSeed=0; }"), Version));
	if (!TestNotNull(TEXT("child"), Changed.System)) { return false; }
	FGCObjectScopeGuard ChildGuard(Changed.System);
	const FDecompileResult First = RoundTripRegression::Export(*this, Changed.System);
	TestTrue(TEXT("child default overrides parent seed"), First.Source.Contains(TEXT("RandomSeed = 0;")));
	const FGenerateResult Reset = Build(*this, SourceText(Name, Parent->GetPathName(), FString(), Version));
	if (!TestNotNull(TEXT("rebuilt child"), Reset.System) ||
		!TestEqual(TEXT("one reset emitter"), Reset.System->GetEmitterHandles().Num(), 1)) { return false; }
	const auto* Data = Reset.System->GetEmitterHandles()[0].GetEmitterData();
	if (!TestNotNull(TEXT("child data"), Data)) { return false; }
	TestEqual(TEXT("omission restores parent, not engine default"), Data->RandomSeed, 83);
	TestEqual(TEXT("parent remains unchanged"), Parent->GetLatestEmitterData()->RandomSeed, 83);
	return true;
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXSettingsSchema,
	"DreamFX.Native.Settings.Schema",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXSettingsSchema::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	FString Error;
	const TSharedRef<FJsonObject> Request = MakeShared<FJsonObject>();
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("action"), TEXT("settingsSchema"));
	Request->SetStringField(TEXT("scope"), TEXT("renderer"));
	TestFalse(TEXT("unsupported scope rejected"), RunSettingsAction(Request, Result, Error));
	TestFalse(TEXT("bad scope has reason"), Error.IsEmpty());
	TestTrue(TEXT("bad scope returns no inventory"), Result->Values.IsEmpty());
	Request->RemoveField(TEXT("scope"));
	if (!TestTrue(TEXT("all scopes recover"), RunSettingsAction(Request, Result, Error))) { AddError(Error); return false; }
	TestTrue(TEXT("old error cleared"), Error.IsEmpty());
	TestEqual(TEXT("no mapped fields drifted"), Result->GetIntegerField(TEXT("incompatibleMappings")), 0);
	const auto Counts = Result->GetObjectField(TEXT("counts"));
	TestEqual(TEXT("both directions"), Counts->GetIntegerField(TEXT("roundTrip")),
		GetSettingMappings(true).Num() + GetSettingMappings(false).Num());
	TestTrue(TEXT("unsafe fields reported"), Counts->GetIntegerField(TEXT("excluded")) > 0);
	TestTrue(TEXT("unclassified fields reported"), Counts->GetIntegerField(TEXT("unclassified")) > 0);
	const auto& Fields = Result->GetArrayField(TEXT("fields"));
	int32 Total = 0;
	for (const auto& Count : Counts->Values) { Total += static_cast<int32>(Count.Value->AsNumber()); }
	TestEqual(TEXT("inventory partition"), Fields.Num(), Total);
	TSet<FString> Paths;
	bool bCompanion = false, bHandle = false, bMask = false, bAlias = false, bUnsupported = false;
	for (const auto& Value : Fields)
	{
		const auto Row = Value->AsObject();
		const FString Path = Row->GetStringField(TEXT("path"));
		const FString Owner = Row->GetStringField(TEXT("owner"));
		const FString Key = Owner + TEXT(".") + Path;
		TestFalse(*Key, Paths.Contains(Key));
		Paths.Add(Key);
		if (!Row->HasField(TEXT("name")))
		{
			TestFalse(*Key, Row->GetBoolField(TEXT("canGenerate")) || Row->GetBoolField(TEXT("canExport")));
			TestTrue(*Key, Row->HasField(TEXT("reason")));
			bUnsupported |= Path == TEXT("SystemScalabilityOverrides");
			continue;
		}
		const FString Name = Row->GetStringField(TEXT("name"));
		if (Name == TEXT("FixedBounds") && Row->GetStringField(TEXT("scope")) == TEXT("system"))
		{
			bCompanion = Row->GetStringField(TEXT("impliesTrueUnlessDeclared")) == TEXT("bFixedBounds");
		}
		if (Name == TEXT("Enabled")) { bHandle = Owner.EndsWith(TEXT(".NiagaraEmitterHandle")); }
		if (Name == TEXT("QualityLevelMask")) { bMask = Path == TEXT("Platforms.QualityLevelMask"); }
		if (Name == TEXT("SimTarget"))
		{
			bAlias = Row->GetObjectField(TEXT("aliases"))->GetStringField(TEXT("GPU")) == TEXT("GPUComputeSim");
		}
	}
	TestTrue(TEXT("system companion"), bCompanion);
	TestTrue(TEXT("handle ownership"), bHandle);
	TestTrue(TEXT("nested mask"), bMask);
	TestTrue(TEXT("enum alias"), bAlias);
	TestTrue(TEXT("complex override stays outside Settings"), bUnsupported);
	const FSettingMapping Drifted{TEXT("Bad"), TEXT("WarmupTime"), ESettingOwner::System, ESettingKind::Bool};
	TestNull(TEXT("wrong reflected type rejected"), Drifted.ResolveProperty(Error));
	TestFalse(TEXT("type drift has a reason"), Error.IsEmpty());
	Request->SetStringField(TEXT("scope"), TEXT("emitter"));
	if (!TestTrue(TEXT("emitter view"), RunSettingsAction(Request, Result, Error))) { return false; }
	for (const auto& Value : Result->GetArrayField(TEXT("fields")))
	{
		TestEqual(TEXT("scope filter"), Value->AsObject()->GetStringField(TEXT("scope")), FString(TEXT("emitter")));
	}
	return true;
}
#endif
