#include "Native/DreamFXReviewMirror.h"

#if WITH_AUTOMATION_TESTS

#include "EdGraph/EdGraphPin.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSystem.h"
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

#endif
