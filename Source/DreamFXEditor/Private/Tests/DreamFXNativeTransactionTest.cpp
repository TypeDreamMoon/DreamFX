#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Misc/ITransaction.h"
#include "ScopedTransaction.h"
#include "Workbench/DreamFXTemplates.h"
#include "Workbench/DreamFXTuning.h"
#include "Generation/DreamFXProvenance.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "Native/DreamFXNativeScopes.h"
#include "Native/DreamFXGraphs.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeAssignment.h"
#include "NiagaraScriptSource.h"
#include "UObject/UnrealType.h"
#include "Native/DreamFXNativeSnapshot.h"
#include "Native/DreamFXReviewMirror.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemEditorData.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::DreamFX::Editor::NativeReviewTests
{
	static bool CheckInvalidOwners(FAutomationTestBase& Test, UNiagaraSystem& System)
	{
		const auto* Source = Cast<UNiagaraScriptSource>(System.GetSystemSpawnScript()->GetLatestSource());
		const auto* Data = System.GetEmitterHandles().Num() == 1 ? System.GetEmitterHandles()[0].GetEmitterData() : nullptr;
		const auto* Emitter = Data ? Cast<UNiagaraScriptSource>(Data->GraphSource) : nullptr;
		if (!Source || !Source->NodeGraph || !Emitter || !Emitter->NodeGraph) { return false; }
		auto Check = [&](const UNiagaraGraph& Graph, const TCHAR* Expected)
		{
			const auto Result = MakeShared<FJsonObject>();
			FString Error;
			if (!SerializeGraph(Graph, Result, Error)) { Test.AddError(Error); return false; }
			const auto& Gaps = Result->GetArrayField(TEXT("gaps"));
			return Test.TestFalse(TEXT("stack is always review-only"), Result->GetBoolField(TEXT("canRestore")))
				&& (Expected ? Gaps.ContainsByPredicate([&](const auto& Gap) { return Gap->AsString().Contains(Expected); })
					: Gaps.IsEmpty());
		};
		bool bLink = false, bSetter = false;
		for (UEdGraphNode* Node : Source->NodeGraph->Nodes)
		{
			if (!Node || Node->GetClass()->GetName() != TEXT("NiagaraNodeEmitter")) { continue; }
			auto* Id = FindFProperty<FStructProperty>(Node->GetClass(), TEXT("EmitterHandleId"));
			if (!Id || Id->Struct != TBaseStructure<FGuid>::Get()) { return false; }
			TGuardValue<FGuid> Broken(*Id->ContainerPtrToValuePtr<FGuid>(Node), FGuid());
			bLink = Check(*Source->NodeGraph, TEXT("missing system emitter handle"));
			break;
		}
		for (UEdGraphNode* Node : Emitter->NodeGraph->Nodes)
		{
			auto* Assignment = Cast<UNiagaraNodeAssignment>(Node);
			if (!Assignment) { continue; }
			TGuardValue<TObjectPtr<UNiagaraScript>> Foreign(Assignment->FunctionScript, System.GetSystemSpawnScript());
			bSetter = Check(*Emitter->NodeGraph, TEXT("generated script owner"));
			break;
		}
		return bLink && bSetter && Check(*Source->NodeGraph, nullptr) && Check(*Emitter->NodeGraph, nullptr);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXNativeTransactionTest,
	"DreamFX.Native.Scopes.Transaction",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FDreamFXNativeTransactionTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::NativeScopes;
	if (!GEditor || !GEditor->Trans || IsRunningCommandlet())
	{
		AddError(TEXT("Run this test via editor automation with a real transaction buffer."));
		return false;
	}
	UNiagaraSystem* Sample = LoadObject<UNiagaraSystem>(nullptr,
		TEXT("/DreamFX/CheatSheet/NS_CheatSheetSparks.NS_CheatSheetSparks"));
	if (!TestNotNull(TEXT("build the sample first"), Sample)) { return false; }
	const FString Name = TEXT("NS_DreamFXNative_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString PackageName = TEXT("/Game/") + Name;
	const FString File = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	if (IFileManager::Get().FileExists(*File) || FindPackage(nullptr, *PackageName))
	{
		AddError(TEXT("Refusing to overwrite a fixture collision."));
		return false;
	}
	UPackage* Package = CreatePackage(*PackageName);
	Package->MarkAsFullyLoaded();
	TStrongObjectPtr<UNiagaraSystem> System(DuplicateObject<UNiagaraSystem>(Sample, Package, FName(*Name)));
	if (!TestNotNull(TEXT("isolated system"), System.Get())) { return false; }
	ON_SCOPE_EXIT
	{
		Package->SetDirtyFlag(false);
		System->ClearFlags(RF_Public | RF_Standalone);
		IFileManager::Get().Delete(*File, false, true, true);
	};
	System->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
	FProvenance::Clear(System.Get());
	System->SetBakeOutRapidIterationOnCook(false);
	FCompileStateInfo State;
	TArray<FString> Issues;
	FNiagaraAdapter::RequestCompileAsync(System.Get(), true);
	if (!FNiagaraAdapter::WaitAndCollect(System.Get(), false, State, Issues) || !FNiagaraAdapter::SaveSystem(System.Get(), Issues))
	{
		AddError(TEXT("Cannot prepare isolated system: ") + FString::Join(Issues, TEXT(", ")));
		return false;
	}
	const FMD5Hash Original = FMD5Hash::HashFile(*File);
	if (!TestTrue(TEXT("fixture on disk"), Original.IsValid())) { return false; }
	{
		const FObject Review = MakeShared<FJsonObject>();
		FString Json, Why;
		if (!ReviewMirror::BuildSnapshot(*System.Get(), Review, Json, Why)) { AddError(Why); return false; }
		const auto& Gaps = Review->GetArrayField(TEXT("gaps"));
		for (const auto& Gap : Gaps) { AddInfo(Gap->AsString()); }
		TestEqual(TEXT("stock sparks stack has no unexplained gaps"), Gaps.Num(), 0);
		TestTrue(TEXT("system emitter link and generated setter are reviewable"),
			Json.Contains(TEXT("emitterLink")) && Json.Contains(TEXT("generated:assignment/"))
			&& Json.Contains(TEXT("Particles.Color")) && !Json.Contains(TEXT("unresolved:NiagaraScript")));
		TestTrue(TEXT("detect dangling handles and foreign assignment scripts, then recover"),
			NativeReviewTests::CheckInvalidOwners(*this, *System.Get()));
		TestTrue(TEXT("stack review leaves the saved package alone"), !Package->IsDirty() && FMD5Hash::HashFile(*File) == Original);
	}
	const FObject Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("asset"), System->GetPathName());
	Request->SetStringField(TEXT("scope"), TEXT("Gravity"));
	Request->SetStringField(TEXT("action"), TEXT("readScope"));
	FString Error;
	{
		const FIoHash SavedHash = Package->GetSavedHash();
		Package->SetSavedHash(FIoHash::Zero);
		ON_SCOPE_EXIT { Package->SetSavedHash(SavedHash); };
		const FObject Stale = MakeShared<FJsonObject>();
		if (!RunNativeScope(Request, Stale, Error)) { AddError(Error); return false; }
		FString Why;
		TestTrue(TEXT("a stale asset remains readable"), Stale->TryGetStringField(TEXT("diskBlocked"), Why) && Why.Contains(PackageName));
		const FObject Review = MakeShared<FJsonObject>();
		TestFalse(TEXT("no stale review publication"), ReviewMirror::Export(*System.Get(), Review, Error));
		TestTrue(TEXT("refusal before opening a review path"), Error.Contains(PackageName) && !Review->HasField(TEXT("path")));
		Request->SetStringField(TEXT("action"), TEXT("previewEdit"));
		Request->SetStringField(TEXT("scope"), Stale->GetStringField(TEXT("scope")));
		Request->SetStringField(TEXT("revision"), Stale->GetStringField(TEXT("revision")));
		Request->SetStringField(TEXT("value"), TEXT("(0, 0, -440)"));
		Request->SetStringField(TEXT("target"), TEXT("native"));
		TestFalse(TEXT("a fresh token cannot authorize a stale package"), RunNativeScope(Request, MakeShared<FJsonObject>(), Error));
		TestTrue(TEXT("name the stale asset"), Error.Contains(PackageName));
		Request->SetStringField(TEXT("target"), TEXT("transient"));
		if (!RunNativeScope(Request, MakeShared<FJsonObject>(), Error)) { AddError(Error); return false; }
		TestTrue(TEXT("draft preserves the original"), !Package->IsDirty() && Original == FMD5Hash::HashFile(*File));
		Request->SetStringField(TEXT("action"), TEXT("readScope"));
	}
	const FObject Read = MakeShared<FJsonObject>();
	if (!RunNativeScope(Request, Read, Error)) { AddError(Error); return false; }
	const FString Scope = Read->GetStringField(TEXT("scope"));
	Request->SetStringField(TEXT("scope"), Scope);
	Request->SetStringField(TEXT("action"), TEXT("previewEdit"));
	Request->SetStringField(TEXT("revision"), Read->GetStringField(TEXT("revision")));
	Request->SetStringField(TEXT("value"), TEXT("(0, 0, -440)"));
	Request->SetStringField(TEXT("target"), TEXT("native"));
	const FObject Preview = MakeShared<FJsonObject>();
	if (!RunNativeScope(Request, Preview, Error)) { AddError(Error); return false; }
	Request->SetStringField(TEXT("action"), TEXT("applyEdit"));
	Request->SetStringField(TEXT("reviewId"), Preview->GetStringField(TEXT("reviewId")));
	TArray<TSharedPtr<FJsonValue>> Selected{ MakeShared<FJsonValueString>(Scope) };
	Request->SetArrayField(TEXT("selected"), Selected);
	Package->SetDirtyFlag(true);
	TestFalse(TEXT("concurrent dirty state"), RunNativeScope(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("preserve the competing edit"), Package->IsDirty());
	Package->SetDirtyFlag(false);
	const FObject Applied = MakeShared<FJsonObject>();
	if (!RunNativeScope(Request, Applied, Error)) { AddError(Error); return false; }
	TestTrue(TEXT("pending save"), Applied->GetBoolField(TEXT("pendingSave")) && Package->IsDirty());
	TestTrue(TEXT("apply never writes disk"), FMD5Hash::HashFile(*File) == Original);
	TestFalse(TEXT("repeated apply rejected"), RunNativeScope(Request, MakeShared<FJsonObject>(), Error));
	auto ReadGravity = [&](const FString& Expected)
	{
		const FObject Current = MakeShared<FJsonObject>();
		Request->SetStringField(TEXT("action"), TEXT("readScope"));
		if (!RunNativeScope(Request, Current, Error)) { AddError(Error); return false; }
		return TestEqual(TEXT("live constant"), Current->GetObjectField(TEXT("detail"))->GetStringField(TEXT("value")), Expected);
	};
	if (!ReadGravity(TEXT("(0, 0, -440)"))) { return false; }
	Request->SetStringField(TEXT("action"), TEXT("saveSelected"));
	Request->SetStringField(TEXT("revision"), Applied->GetStringField(TEXT("revision")));
	Selected.Reset();
	Request->SetArrayField(TEXT("selected"), Selected);
	TestFalse(TEXT("empty selection refuses save"), RunNativeScope(Request, MakeShared<FJsonObject>(), Error));
	Selected.Add(MakeShared<FJsonValueString>(System->GetPathName()));
	Selected.Add(MakeShared<FJsonValueString>(Sample->GetPathName()));
	Request->SetArrayField(TEXT("selected"), Selected);
	TestFalse(TEXT("batch save blocked"), RunNativeScope(Request, MakeShared<FJsonObject>(), Error));
	Selected.Pop();
	Request->SetArrayField(TEXT("selected"), Selected);
	Request->SetStringField(TEXT("revision"), Read->GetStringField(TEXT("revision")));
	TestFalse(TEXT("pre-apply revision rejected"), RunNativeScope(Request, MakeShared<FJsonObject>(), Error));
	Request->SetStringField(TEXT("revision"), Applied->GetStringField(TEXT("revision")));
	// The native edit has already dirtied the package. A second dirty flag alone
	// cannot tell us whether this save would include somebody else's work.
	auto RejectSave = [&](const TCHAR* Label)
	{
		Package->MarkPackageDirty();
		const FObject Refused = MakeShared<FJsonObject>();
		if (!TestFalse(Label, RunNativeScope(Request, Refused, Error))) { return false; }
		return TestTrue(TEXT("stale request fails before backup"), Error.Contains(TEXT("pending native transaction"))
				&& !Refused->HasField(TEXT("recoveryDirectory")) && !Refused->GetBoolField(TEXT("saved")))
			&& TestTrue(TEXT("unsaved changes kept"), Package->IsDirty() && Refused->GetBoolField(TEXT("dirty")))
			&& TestTrue(TEXT("disk unchanged"), FMD5Hash::HashFile(*File) == Original);
	};
	FMetaData& Metadata = Package->GetMetaData();
	Metadata.SetValue(System.Get(), TEXT("Artist.Note"), TEXT("draft"));
	if (!RejectSave(TEXT("refuse unrelated object metadata added after apply"))) { return false; }
	TestEqual(TEXT("artist note remains in memory"), Metadata.GetValue(System.Get(), TEXT("Artist.Note")), FString(TEXT("draft")));
	// Only this test fixture restores its previous contents, leaving the native
	// transaction pending for each independent failure and the final retry.
	Metadata.RemoveValue(System.Get(), TEXT("Artist.Note"));
	Metadata.RootMetaDataMap.Add(TEXT("Artist.RootNote"), TEXT("unsaved root"));
	if (!RejectSave(TEXT("refuse unrelated package metadata"))) { return false; }
	TestEqual(TEXT("root note preserved"), Metadata.RootMetaDataMap.FindRef(TEXT("Artist.RootNote")), FString(TEXT("unsaved root")));
	Metadata.RootMetaDataMap.Remove(TEXT("Artist.RootNote"));
	UNiagaraSystemEditorData* EditorData = Cast<UNiagaraSystemEditorData>(System->GetEditorData());
	if (!TestNotNull(TEXT("local system editor data"), EditorData)
		|| !TestTrue(TEXT("fixture owns its editor state"), EditorData->IsIn(System.Get()))) { return false; }
	Metadata.SetValue(EditorData, TEXT("Artist.Note"), TEXT("child draft"));
	if (!RejectSave(TEXT("refuse unrelated subobject metadata"))) { return false; }
	TestEqual(TEXT("child note preserved"), Metadata.GetValue(EditorData, TEXT("Artist.Note")), FString(TEXT("child draft")));
	Metadata.RemoveValue(EditorData, TEXT("Artist.Note"));
	const TRange<float> Range = EditorData->GetPlaybackRange();
	const float End = Range.GetUpperBoundValue() + 10.0f;
	EditorData->SetPlaybackRange(TRange<float>(Range.GetLowerBoundValue(), End));
	if (!RejectSave(TEXT("refuse unreviewed editor playback change"))) { return false; }
	TestEqual(TEXT("playback edit preserved"), EditorData->GetPlaybackRange().GetUpperBoundValue(), End);
	EditorData->SetPlaybackRange(Range);
	if (!TestTrue(TEXT("set test file read-only"), FPlatformFileManager::Get().GetPlatformFile().SetReadOnly(*File, true))) { return false; }
	TestFalse(TEXT("read-only save refused"), RunNativeScope(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("failure preserves disk and memory"), FMD5Hash::HashFile(*File) == Original && Package->IsDirty());
	if (!TestTrue(TEXT("return fixture to writable"), FPlatformFileManager::Get().GetPlatformFile().SetReadOnly(*File, false))) { return false; }
	const FObject Saved = MakeShared<FJsonObject>();
	if (!RunNativeScope(Request, Saved, Error)) { AddError(Error); return false; }
	const FMD5Hash NewFile = FMD5Hash::HashFile(*File);
	TestTrue(TEXT("only explicit save replaces the original"), NewFile.IsValid() && NewFile != Original);
	TestTrue(TEXT("save completes"), Saved->GetBoolField(TEXT("saved")) && !Package->IsDirty());
	const FString Recovery = Saved->GetStringField(TEXT("recoveryDirectory"));
	TestTrue(TEXT("verified pre-save backup"), FMD5Hash::HashFile(*(Recovery / TEXT("original.uasset"))) == Original);
	TestTrue(TEXT("pre-save manifest and post-save fingerprint"),
		IFileManager::Get().FileExists(*(Recovery / TEXT("manifest.json"))) &&
		IFileManager::Get().FileExists(*(Recovery / TEXT("result.json"))));
	TestFalse(TEXT("save consumed"), RunNativeScope(Request, MakeShared<FJsonObject>(), Error));
	const FString Transaction = Applied->GetStringField(TEXT("transactionId"));
	if (!TestEqual(TEXT("this is our undo record"), GEditor->Trans->GetUndoContext().TransactionId.ToString(), Transaction)
		|| !TestTrue(TEXT("Undo"), GEditor->UndoTransaction()) || !ReadGravity(TEXT("(0, 0, -680)"))) { return false; }
	// The real, saved gravity edit is now on the redo stack. Preview work must
	// neither displace it nor record any transient system as the last undo target.
	const FGuid Previous = GEditor->Trans->GetUndoContext(false).TransactionId;
	const int32 QueueLength = GEditor->Trans->GetQueueLength();
	const int32 RedoCount = GEditor->Trans->GetUndoCount();
	{
		FWorkbenchTuning Draft;
		FString PreviewError;
		auto* PreviewSystem = FWorkbenchTemplates::Preview(0, Draft, PreviewError);
		if (!TestNotNull(TEXT("draft with redo pending: ") + PreviewError, PreviewSystem)) { return false; }
		if (GUndo || GEditor->IsTransactionActive()) { AddError(TEXT("Preview left a live transaction.")); return false; }
		FScopedTransaction AnotherEdit(FText::FromString(TEXT("Unrelated editor operation")));
		if (!AnotherEdit.IsOutstanding() || !GUndo) { AddError(TEXT("Cannot simulate an active editor edit.")); return false; }
		const FGuid Active = GUndo->GetContext().TransactionId;
		PreviewError.Reset();
		TestNull(TEXT("refuse a nested preview"), FWorkbenchTemplates::Preview(0, Draft, PreviewError));
		TestTrue(TEXT("nested preview explains the conflict"), PreviewError.Contains(TEXT("DFX5097")));
		if (!TestTrue(TEXT("unrelated transaction is still active"), GUndo && GUndo->GetContext().TransactionId == Active)) { return false; }
		AnotherEdit.Cancel();
	}
	TestTrue(TEXT("undo stays on the previous edit"), GEditor->Trans->GetUndoContext(false).TransactionId == Previous);
	TestEqual(TEXT("same transaction count"), GEditor->Trans->GetQueueLength(), QueueLength);
	TestEqual(TEXT("same redo count"), GEditor->Trans->GetUndoCount(), RedoCount);
	if (!TestEqual(TEXT("this is our redo record"), GEditor->Trans->GetRedoContext().TransactionId.ToString(), Transaction)
		|| !TestTrue(TEXT("Redo"), GEditor->RedoTransaction()) || !ReadGravity(TEXT("(0, 0, -440)"))) { return false; }
	TestTrue(TEXT("undo and redo are memory only"), FMD5Hash::HashFile(*File) == NewFile);
	return true;
}

#endif
