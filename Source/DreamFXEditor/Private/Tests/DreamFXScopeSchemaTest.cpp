#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Native/DreamFXNativeService.h"
#include "NiagaraSystem.h"
#include "UObject/Package.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXScopeSchemaTest, "DreamFX.Native.Schema.ActiveInputs",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXScopeSchemaTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const auto Plugin = IPluginManager::Get().FindPlugin(TEXT("DreamFX"));
	if (!TestTrue(TEXT("mounted plugin"), Plugin.IsValid())) { return false; }
	const FString File = FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir() / TEXT("DreamSource/FX/CheatSheet/NS_CheatSheetSparks.dfs"));
	const FString Asset = TEXT("/DreamFX/CheatSheet/NS_CheatSheetSparks.NS_CheatSheetSparks");
	UNiagaraSystem* Original = LoadObject<UNiagaraSystem>(nullptr, *Asset);
	FString Buffer, Error, Disk;
	if (!TestNotNull(TEXT("saved sample"), Original) || !FFileHelper::LoadFileToString(Buffer, *File)) { return false; }
	const bool bDirty = Original->GetOutermost()->IsDirty();
	auto Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("source"), File);
	Request->SetStringField(TEXT("action"), TEXT("schema"));
	auto Result = MakeShared<FJsonObject>();
	auto Check = [&](const FString& Path)
	{
		Request->SetStringField(TEXT("scope"), Path);
		Result = MakeShared<FJsonObject>();
		if (IsNativeWrite(Request) || !RunNativeAction(Request, Result, Error))
		{
			AddError(Path + TEXT(" ") + Error);
			return false;
		}
		return TestEqual(TEXT("resolved scope"), Result->GetStringField(TEXT("scope")), Path)
			&& TestFalse(TEXT("revision"), Result->GetStringField(TEXT("revision")).IsEmpty());
	};
	auto Value = [&](const FString& Name, const FString& ExpectedState, const FString& ExpectedValue, const FString& ExpectedPath)
	{
		const auto* Found = Result->GetArrayField(TEXT("fields")).FindByPredicate([&](const auto& Item)
		{
			return Item->AsObject()->GetStringField(TEXT("name")) == Name;
		});
		if (!Found) { AddError(TEXT("Missing setting ") + Name); return false; }
		const auto& Row = (*Found)->AsObject();
		if (!TestEqual(Name + TEXT(" value origin"), Row->GetStringField(TEXT("valueState")), ExpectedState)
			|| !TestFalse(TEXT("schema never authorizes settings writes"), Result->GetBoolField(TEXT("canPreviewEdit"))))
		{
			return false;
		}
		if (ExpectedPath.IsEmpty()) { return TestFalse(TEXT("undeclared has no invented default"), Row->HasField(TEXT("value"))); }
		return TestEqual(Name + TEXT(" source or snapshot scope"), Row->GetStringField(TEXT("valueScope")), ExpectedPath)
			&& TestEqual(Name + TEXT(" observed text"), Row->GetStringField(TEXT("value")), ExpectedValue);
	};
	if (!Check(TEXT("/"))
		|| !Value(TEXT("WarmupTime"), TEXT("source"), TEXT("0.0"), TEXT("/setting/WarmupTime"))
		|| !Value(TEXT("RandomSeed"), TEXT("undeclared"), FString(), FString())) { return false; }
	TestTrue(TEXT("field registry"), Result->GetArrayField(TEXT("fields")).Num() >= 6);
	const FString Gravity = TEXT("/emitter/Sparks/stack/ParticleUpdate/module/GravityForce/input/Gravity");
	Request->SetStringField(TEXT("buffer"), Buffer.Replace(TEXT("RandomSeed         = 7;"), TEXT("RandomSeed         = 93;")));
	Request->SetStringField(TEXT("bufferRevision"), TEXT("draft"));
	const FString SeedScope = TEXT("/emitter/Sparks/setting/RandomSeed");
	if (!Check(TEXT("/emitter/Sparks")) || !Value(TEXT("RandomSeed"), TEXT("buffer"), TEXT("93"), SeedScope)
		|| !Check(SeedScope) || !Value(TEXT("RandomSeed"), TEXT("buffer"), TEXT("93"), SeedScope)) { return false; }
	Request->SetStringField(TEXT("buffer"), Buffer);
	Request->SetStringField(TEXT("bufferRevision"), TEXT("v1"));
	if (!Check(Gravity)) { return false; }
	TestTrue(TEXT("caller owns the candidate"), Result->GetBoolField(TEXT("bufferOwned")));
	TestTrue(TEXT("visible Gravity literal can be previewed"), Result->GetBoolField(TEXT("canPreviewEdit")));
	auto Read = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("action"), TEXT("readScope"));
	if (!RunNativeAction(Request, Read, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("same full revision"), Read->GetStringField(TEXT("revision")), Result->GetStringField(TEXT("revision")));
	Request->SetStringField(TEXT("action"), TEXT("schema"));
	if (!Check(TEXT("/emitter/Sparks/stack/EmitterUpdate/module/EmitterState/input/LifeCycleMode"))) { return false; }
	TestFalse(TEXT("no literal write to a switch"), Result->GetBoolField(TEXT("canPreviewEdit")));
	bool bSwitch = false;
	for (const auto& Field : Result->GetArrayField(TEXT("inputs")))
	{
		const auto& Row = Field->AsObject();
		bSwitch |= Row->HasField(TEXT("selected")) && Row->GetBoolField(TEXT("staticSwitch"))
			&& Row->HasField(TEXT("choices")) && Row->GetArrayField(TEXT("choices")).Num() >= 2;
	}
	TestTrue(TEXT("active switch and enum choices"), bSwitch);
	Request->SetStringField(TEXT("buffer"), Buffer.Replace(TEXT("GravityForce(Gravity = (0, 0, -680));"),
		TEXT("GravityForce(Gravity = (0, 0, -680)); GravityForce(Gravity = (0, 0, -45));")));
	Request->SetStringField(TEXT("bufferRevision"), TEXT("v2"));
	Request->SetStringField(TEXT("scope"), Gravity);
	TestFalse(TEXT("ambiguity denied"), RunNativeAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("reason"), Error.Contains(TEXT("Ambiguous")));

	Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("asset"), Asset);
	Request->SetStringField(TEXT("action"), TEXT("outline"));
	Request->SetNumberField(TEXT("budgetBytes"), 1048576);
	auto All = MakeShared<FJsonObject>();
	if (!RunNativeAction(Request, All, Error)) { AddError(Error); return false; }
	FString Live, LiveRevision, LiveEmitter;
	for (const auto& ScopeRow : All->GetArrayField(TEXT("scopes")))
	{
		const auto& Item = ScopeRow->AsObject();
		if (Item->GetStringField(TEXT("kind")) == TEXT("emitter") && Item->GetStringField(TEXT("name")) == TEXT("Sparks"))
		{
			LiveEmitter = Item->GetStringField(TEXT("scope"));
		}
		if (Item->GetStringField(TEXT("name")) == TEXT("Gravity") && Item->GetStringField(TEXT("kind")) == TEXT("input"))
		{
			Live = Item->GetStringField(TEXT("scope"));
			LiveRevision = Item->GetStringField(TEXT("revision"));
			break;
		}
	}
	Request->SetStringField(TEXT("action"), TEXT("schema"));
	if (LiveEmitter.IsEmpty() || !Check(LiveEmitter) || !Value(TEXT("Enabled"), TEXT("asset"), TEXT("True"), LiveEmitter)
		|| !Value(TEXT("RandomSeed"), TEXT("asset"), TEXT("7"), LiveEmitter)) { return false; }
	for (const TCHAR* Address : { TEXT("system"), TEXT("system/settings") })
	{
		if (!Check(Address)
			|| !Value(TEXT("WarmupTime"), TEXT("asset"), TEXT("0.000000"), TEXT("system/settings"))
			|| !Value(TEXT("FixedTickDelta"), TEXT("asset"), TEXT("False"), TEXT("system/settings"))
			|| !Value(TEXT("EffectType"), TEXT("asset"), TEXT("None"), TEXT("system/settings"))) { return false; }
	}
	if (Live.IsEmpty() || !Check(Live)) { AddError(TEXT("No live Gravity input.")); return false; }
	TestEqual(TEXT("asset and outline revision"), Result->GetStringField(TEXT("revision")), LiveRevision);
	TestFalse(TEXT("do not authorize mutations on generated systems"), Result->GetBoolField(TEXT("canPreviewEdit")));
	TestEqual(TEXT("original dirty flag retained"), Original->GetOutermost()->IsDirty(), bDirty);
	TestTrue(TEXT("source untouched"), FFileHelper::LoadFileToString(Disk, *File) && Disk == Buffer);
	return true;
}
#endif
