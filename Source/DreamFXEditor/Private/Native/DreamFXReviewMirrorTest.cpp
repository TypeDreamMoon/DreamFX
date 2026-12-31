#include "Native/DreamFXReviewMirror.h"

#if WITH_AUTOMATION_TESTS

#include "EdGraph/EdGraphPin.h"
#include "Materials/MaterialInterface.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraParameterStore.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/GCObjectScopeGuard.h"
#include "UObject/MetaData.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXReviewMirrorSnapshotTest,
	"DreamFX.Native.ReviewMirror.Semantics", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXReviewMirrorSnapshotTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const FString Name = TEXT("NS_Review_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Path = TEXT("/Game/DreamFXAutomation/") + Name;
	UPackage* Package = CreatePackage(*Path);
	UNiagaraSystem* System = NewObject<UNiagaraSystem>(Package, FName(*Name), RF_Public);
	FGCObjectScopeGuard Guard(System);
	UNiagaraScriptSource* Source = NewObject<UNiagaraScriptSource>(System);
	UNiagaraGraph* Graph = NewObject<UNiagaraGraph>(Source);
	Source->NodeGraph = Graph;
	for (UNiagaraScript* Script : {System->GetSystemSpawnScript(), System->GetSystemUpdateScript()})
	{
		Script->CheckVersionDataAvailable();
		Script->SetLatestSource(Source);
	}
	UNiagaraNodeOutput* Node = NewObject<UNiagaraNodeOutput>(Graph);
	Graph->Nodes.Add(Node);
	UEdGraphPin* Pin = Node->CreatePin(EGPD_Input, FName(TEXT("float")), FName(TEXT("Strength")));
	Pin->DefaultValue = TEXT("42.125");
	Package->SetDirtyFlag(false);

	int32 Saves = 0;
	const FDelegateHandle Listener = UPackage::PackageSavedWithContextEvent.AddLambda(
		[&Saves](const FString&, UPackage*, FObjectPostSaveContext) { ++Saves; });
	ON_SCOPE_EXIT { UPackage::PackageSavedWithContextEvent.Remove(Listener); };
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	FString Error, First, Second, Third;
	if (!ReviewMirror::BuildSnapshot(*System, Result, First, Error)) { AddError(Error); return false; }
	TestTrue(TEXT("read native pin"), First.Contains(TEXT("42.125")) && First.Contains(TEXT("Strength")));
	Node->SetNodePosX(945.0f);
	Node->NodeComment = TEXT("layout only");
	if (!ReviewMirror::BuildSnapshot(*System, Result, Second, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("moving a node does not affect the review"), First, Second);
	Pin->DefaultValue = TEXT("19.875");
	if (!ReviewMirror::BuildSnapshot(*System, Result, Third, Error)) { AddError(Error); return false; }
	TestTrue(TEXT("real pin change"), Third != First && Third.Contains(TEXT("19.875")));
	TestFalse(TEXT("asset still clean"), Package->IsDirty());
	Package->SetDirtyFlag(true);
	TestFalse(TEXT("unsaved edits refused"), ReviewMirror::BuildSnapshot(*System, Result, Third, Error));
	TestTrue(TEXT("dirty flag retained"), Package->IsDirty());
	Package->SetDirtyFlag(false);
	Package->GetMetaData().SetValue(System, TEXT("DreamFX.SourcePath"), TEXT("NS_Missing.dfs"));
	TestFalse(TEXT("partial provenance refused"), ReviewMirror::BuildSnapshot(*System, Result, Third, Error));
	TestTrue(TEXT("managed refusal explained"), Error.Contains(TEXT("Managed")));
	const TSharedRef<FJsonObject> Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("asset"), Path);
	Request->SetStringField(TEXT("output"), TEXT("../Unrelated"));
	TestFalse(TEXT("no caller paths"), RunMirrorAction(Request, Result, Error));
	TestTrue(TEXT("path option rejected before load"), Error.Contains(TEXT("output")));
	Request->RemoveField(TEXT("output"));
	TestFalse(TEXT("never materialize unsaved assets"), RunMirrorAction(Request, Result, Error));
	TestFalse(TEXT("no package on disk"), FPackageName::DoesPackageExist(Path));
	TestEqual(TEXT("no nested package save"), Saves, 0);
	return true;
}

namespace UE::DreamFX::Editor::ReviewMirrorTests
{
	static UNiagaraSystem* NewNativeSystem()
	{
		const FString Name = TEXT("NS_Review_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UPackage* Package = CreatePackage(*(TEXT("/Game/DreamFXAutomation/") + Name));
		return NewObject<UNiagaraSystem>(Package, FName(*Name), RF_Public);
	}

	static bool Capture(FAutomationTestBase& Test, UNiagaraSystem& System, FString& Text)
	{
		// Simulate the clean state after an author save without ever writing a package.
		System.GetOutermost()->SetDirtyFlag(false);
		FString Error;
		if (!ReviewMirror::BuildSnapshot(System, MakeShared<FJsonObject>(), Text, Error))
		{
			Test.AddError(Error);
			return false;
		}
		return Test.TestFalse(TEXT("review remains read-only"), System.GetOutermost()->IsDirty());
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXReviewMirrorUserMaterialTest,
	"DreamFX.Native.ReviewMirror.UserMaterial", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXReviewMirrorUserMaterialTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor::ReviewMirrorTests;
	UMaterialInterface* First = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/EngineMaterials/DefaultMaterial.DefaultMaterial"));
	UMaterialInterface* Second = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/EngineMaterials/DefaultDeferredDecalMaterial.DefaultDeferredDecalMaterial"));
	if (!TestTrue(TEXT("two distinct native material defaults"), First && Second && First != Second)) { return false; }
	UNiagaraSystem* System = NewNativeSystem();
	FGCObjectScopeGuard Guard(System);
	FNiagaraParameterStore& Store = System->GetExposedParameters();
	const FNiagaraVariable Material(FNiagaraTypeDefinition::GetUMaterialDef(), TEXT("User.Material"));
	if (!TestTrue(TEXT("add user material"), Store.AddParameter(Material))) { return false; }
	FString Before, After, Restored;
	Store.SetUObject(First, Material);
	if (!Capture(*this, *System, Before)) { return false; }
	Store.SetUObject(Second, Material);
	if (!Capture(*this, *System, After)) { return false; }
	TestTrue(TEXT("changing only User.Material changes the snapshot"), Before != After
		&& Before.Contains(First->GetPathName()) && After.Contains(Second->GetPathName()) && !After.Contains(First->GetPathName()));
	Store.SetUObject(First, Material);
	if (!Capture(*this, *System, Restored)) { return false; }
	TestEqual(TEXT("restoring the default restores the same review"), Restored, Before);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXReviewMirrorDuplicateModuleTest,
	"DreamFX.Native.ReviewMirror.DuplicateModuleRI", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXReviewMirrorDuplicateModuleTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor::ReviewMirrorTests;
	UNiagaraSystem* System = NewNativeSystem();
	FGCObjectScopeGuard Guard(System);
	UNiagaraScript* Script = System->GetSystemUpdateScript();
	FNiagaraParameterStore& Store = Script->RapidIterationParameters;
	const FNiagaraVariable A(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Constants.Motes.GravityForce.Strength"));
	const FNiagaraVariable B(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Constants.Motes.GravityForce001.Strength"));
	auto Read = [&](float Left, float Right, FString& Text)
	{
		if (!TestTrue(TEXT("set first module"), Store.SetParameterValue(Left, A, true))
			|| !TestTrue(TEXT("set duplicate module"), Store.SetParameterValue(Right, B, true))
			|| !Capture(*this, *System, Text)) { return false; }
		TSharedPtr<FJsonObject> Snapshot;
		if (!TestTrue(TEXT("parse snapshot"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Snapshot)))
		{
			return false;
		}
		TMap<FString, double> Inputs;
		for (const auto& Group : Snapshot->GetArrayField(TEXT("parameters")))
		{
			const auto& Stack = Group->AsObject();
			if (Stack->GetStringField(TEXT("store")) != TEXT("rapidIteration")
				|| Stack->GetStringField(TEXT("owner")) != TEXT("system")
				|| Stack->GetStringField(TEXT("usage")) != TEXT("SystemUpdateScript")
				|| Stack->GetStringField(TEXT("usageId")) != Script->GetUsageId().ToString(EGuidFormats::Digits)) { continue; }
			for (const auto& Entry : Stack->GetArrayField(TEXT("values")))
			{
				const auto& Row = Entry->AsObject();
				Inputs.Add(Row->GetStringField(TEXT("name")), Row->GetNumberField(TEXT("value")));
			}
		}
		return TestEqual(TEXT("first instance retains its value"), Inputs.FindRef(A.GetName().ToString()), double(Left))
			&& TestEqual(TEXT("duplicate retains its value"), Inputs.FindRef(B.GetName().ToString()), double(Right));
	};
	FString Before, After, Restored;
	if (!Read(11.f, 22.f, Before) || !Read(22.f, 11.f, After) || !Read(11.f, 22.f, Restored)) { return false; }
	TestTrue(TEXT("swapping two RI values changes the review"), Before != After);
	TestEqual(TEXT("restoring both RI values restores the review"), Restored, Before);
	return true;
}

#endif
