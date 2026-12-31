#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "Generation/DreamFXGenerator.h"
#include "Generation/DreamFXPlanDigest.h"
#include "HAL/FileManager.h"
#include "Misc/EngineVersionComparison.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/GCObjectScopeGuard.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"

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

#if !UE_VERSION_OLDER_THAN(5, 8, 0) && UE_VERSION_OLDER_THAN(5, 9, 0)
namespace UE::DreamFX::Editor::NativeInheritanceRegression
{
	UNiagaraEmitter* MakeParent(FAutomationTestBase& Test, const FString& Suffix);
	FString SourceText(const FString& Name, const FString& ParentPath, const FString& Body, const FString& Version);
}

namespace UE::DreamFX::Editor::WriteBackIntegration
{
	bool Build(FAutomationTestBase& Test, const FString& Text, const FGenerateOptions& Options,
		FGenerateResult& OutResult, FDiagnosticSink& Diagnostics, bool bExpectSuccess);
}

namespace UE::DreamFX::Editor::InheritedSettings
{
	// Inspect the actual refusal, never consume its id as permission to replace an asset.
	bool ReadLosses(FAutomationTestBase& Test, const FDiagnosticSink& Diagnostics, const FString& Package,
		TArray<FString>& Losses)
	{
		const FString Text = Diagnostics.FormatAll();
		const int32 At = Text.Find(TEXT("LossId="));
		if (!Test.TestTrue(TEXT("refused by the loss gate"), Text.Contains(TEXT("DFX8018")) && At != INDEX_NONE)) { return false; }
		const FString Id = Text.Mid(At + 7, 40);
		const FString Directory = FPaths::ProjectSavedDir() / TEXT("DreamFX/BuildSafety") / Id.Left(16);
		TArray<FString> Reports;
		IFileManager::Get().FindFilesRecursive(Reports, *Directory, TEXT("report.json"), true, false);
		if (!Test.TestEqual(TEXT("one report for the fresh target"), Reports.Num(), 1)) { return false; }
		FString Json;
		TSharedPtr<FJsonObject> Report;
		if (!Test.TestTrue(TEXT("saved refusal is readable"), FFileHelper::LoadFileToString(Json, *Reports[0])
			&& FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Report) && Report.IsValid())) { return false; }
		Test.TestEqual(TEXT("review belongs to target"), Report->GetStringField(TEXT("assetPath")), Package);
		Test.TestEqual(TEXT("review id"), Report->GetStringField(TEXT("lossId")), Id);
		Test.TestEqual(TEXT("no authorisation supplied"), Report->GetStringField(TEXT("decision")), FString(TEXT("refused")));
		for (const auto& Entry : Report->GetArrayField(TEXT("losses")))
		{
			const auto Loss = Entry->AsObject();
			Losses.Add(Loss->GetStringField(TEXT("display")) + TEXT(" ") + Loss->GetStringField(TEXT("kind"))
				+ TEXT(" ") + Loss->GetStringField(TEXT("oldValue")) + TEXT(" -> ") + Loss->GetStringField(TEXT("newValue")));
		}
		Losses.Sort();
		return true;
	}

	bool SaveAndRestore(FAutomationTestBase& Test, UNiagaraEmitter* Parent, bool bKeepLocalSpace,
		bool bIncremental, TArray<FString>& Losses)
	{
		const FString Name = TEXT("DreamFXAutomation/NS_ChildReset_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString Package = TEXT("/Game/") + Name;
		const FString File = FPackageName::LongPackageNameToFilename(Package, FPackageName::GetAssetPackageExtension());
		if (!Test.TestFalse(TEXT("new child target"), IFileManager::Get().FileExists(*File))) { return false; }
		ON_SCOPE_EXIT { IFileManager::Get().Delete(*File, false, true, true); };
		const FString ParentPath = Parent->GetPathName();
		const FString Version = Parent->GetExposedVersion().VersionGuid.ToString();
		const FString Original = NativeInheritanceRegression::SourceText(Name, ParentPath,
			TEXT("Settings={LocalSpace=false;RandomSeed=137;Importance=Critical;PlatformSet=platform(QualityLevelMask=15);}"), Version);
		const FString Remaining = bKeepLocalSpace ? TEXT("Settings={LocalSpace=false;}") : TEXT("");
		const FString Removed = NativeInheritanceRegression::SourceText(Name, ParentPath, Remaining, Version);
		FGenerateOptions Options;
		Options.bSave = true;
		Options.bForce = true;
		FGenerateResult Result;
		FDiagnosticSink Diagnostics;
		if (!WriteBackIntegration::Build(Test, Original, Options, Result, Diagnostics, true)
			|| !Test.TestNotNull(TEXT("saved child system"), Result.System)
			|| !Test.TestTrue(TEXT("saved child package exists"), IFileManager::Get().FileExists(*File))
			|| !Test.TestEqual(TEXT("one saved child"), Result.System->GetEmitterHandles().Num(), 1)) { return false; }
		const FGuid HandleId = Result.System->GetEmitterHandles()[0].GetId();
		const FMD5Hash Saved = FMD5Hash::HashFile(*File);

		Options.bIncremental = bIncremental;
		Diagnostics.Reset();
		if (!WriteBackIntegration::Build(Test, Removed, Options, Result, Diagnostics, false)) { return false; }
		Test.TestEqual(TEXT("requested build mode"), Result.Incremental.bRequested, bIncremental);
		if (bIncremental)
		{
#if DREAMFX_HAS_NIAGARA_FAST_EDIT
			Test.TestTrue(TEXT("incremental path executed"), Result.Incremental.bApplied);
			Test.TestEqual(TEXT("only the child rebuilt"), Result.Incremental.EmittersRebuilt, 1);
#else
			Test.TestFalse(TEXT("stock engine takes full path"), Result.Incremental.bApplied);
			Test.TestTrue(TEXT("structural fallback identifies the affected child"),
				Result.Incremental.FallbackReason.Contains(TEXT("Child")));
#endif
		}
		Test.TestTrue(TEXT("refusal preserved exact child bytes"), FMD5Hash::HashFile(*File) == Saved);
		if (!ReadLosses(Test, Diagnostics, Package, Losses)) { return false; }
		Test.TestEqual(TEXT("only omitted child settings require review"), Losses.Num(), bKeepLocalSpace ? 3 : 4);
		for (const TCHAR* Field : { TEXT("RandomSeed"), TEXT("Importance"), TEXT("Platforms"), TEXT("bLocalSpace") })
		{
			const bool bReported = Losses.ContainsByPredicate([Field](const FString& Loss)
				{ return Loss.StartsWith(FString::Printf(TEXT("emitter Child %s "), Field)); });
			Test.TestEqual(Field, bReported, !bKeepLocalSpace || FString(Field) != TEXT("bLocalSpace"));
		}

		// Rebuild the original declarations after refusal. No loss id, no disposable-gate override.
		Options.bIncremental = false;
		Diagnostics.Reset();
		if (!WriteBackIntegration::Build(Test, Original, Options, Result, Diagnostics, true)
			|| !Test.TestNotNull(TEXT("restored child system"), Result.System)
			|| !Test.TestEqual(TEXT("one restored child"), Result.System->GetEmitterHandles().Num(), 1)) { return false; }
		const FNiagaraEmitterHandle& Handle = Result.System->GetEmitterHandles()[0];
		Test.TestEqual(TEXT("handle survives recovery"), Handle.GetId(), HandleId);
		const auto* Data = Handle.GetEmitterData();
		if (!Test.TestNotNull(TEXT("restored child data"), Data)) { return false; }
		Test.TestTrue(TEXT("native parent retained"), Data->GetParent().Emitter == Parent);
		Test.TestEqual(TEXT("restored seed"), Data->RandomSeed, 137);
		Test.TestTrue(TEXT("restored importance"), Data->Importance == ENiagaraEmitterImportance::Critical);
		Test.TestEqual(TEXT("restored platform mask"), Data->Platforms.QualityLevelMask, 15);
		Test.TestFalse(TEXT("restored local space override"), Data->bLocalSpace);
		return true;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXInheritedSettingsSave,
	"DreamFX.Native.Settings.ParentResetSave",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXInheritedSettingsSave::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UNiagaraEmitter* Parent = NativeInheritanceRegression::MakeParent(*this, Suffix);
	if (!TestNotNull(TEXT("native fixture parent"), Parent)) { return false; }
	FGCObjectScopeGuard ParentGuard(Parent);
	auto* ParentData = Parent->GetLatestEmitterData();
	ParentData->RandomSeed = 83;
	ParentData->Importance = ENiagaraEmitterImportance::Low;
	ParentData->Platforms.QualityLevelMask = 31;
	UPackage* Package = Parent->GetOutermost();
	const FString File = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
	if (!TestFalse(TEXT("new parent target"), IFileManager::Get().FileExists(*File))) { return false; }
	ON_SCOPE_EXIT { IFileManager::Get().Delete(*File, false, true, true); };
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	Args.Error = GWarn;
	if (!TestTrue(TEXT("save native dependency"), UPackage::SavePackage(Package, Parent, *File, Args))) { return false; }
	const FMD5Hash Saved = FMD5Hash::HashFile(*File);

	AddExpectedError(TEXT("build safety: '.*NS_ChildReset_"), EAutomationExpectedErrorFlags::Contains, 0);
	AddExpectedError(TEXT("lost \\| emitter Child RandomSeed"), EAutomationExpectedErrorFlags::Contains, 4);
	AddExpectedError(TEXT("lost \\| emitter Child Importance"), EAutomationExpectedErrorFlags::Contains, 4);
	AddExpectedError(TEXT("lost \\| emitter Child Platforms"), EAutomationExpectedErrorFlags::Contains, 4);
	AddExpectedError(TEXT("lost \\| emitter Child bLocalSpace"), EAutomationExpectedErrorFlags::Contains, 2);
	for (const bool bKeepLocalSpace : { true, false })
	{
		TArray<FString> Full, Incremental;
		if (!InheritedSettings::SaveAndRestore(*this, Parent, bKeepLocalSpace, false, Full)
			|| !InheritedSettings::SaveAndRestore(*this, Parent, bKeepLocalSpace, true, Incremental)) { return false; }
		TestTrue(TEXT("full and incremental decisions match field, kind and both values"), Full == Incremental);
		TestTrue(TEXT("saved native parent unchanged"), FMD5Hash::HashFile(*File) == Saved);
	}
	return true;
}
#endif
#endif
