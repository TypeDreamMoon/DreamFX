#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Native/DreamFXGraphs.h"
#include "Generation/DreamFXGraphSurgeon.h"
#include "EdGraph/EdGraphPin.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeCustomHlsl.h"
#include "NiagaraNodeInput.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/GCObjectScopeGuard.h"

namespace UE::DreamFX::Editor::ScratchTests
{
	static FString Text(const TSharedRef<FJsonObject>& Document)
	{
		FString Serialized;
		FJsonSerializer::Serialize(Document, TJsonWriterFactory<>::Create(&Serialized));
		return Serialized;
	}

	static UNiagaraGraph* NewGraph(UNiagaraScript& Script)
	{
		Script.Usage = ENiagaraScriptUsage::Module;
		Script.CheckVersionDataAvailable();
		UNiagaraScriptSource* Source = NewObject<UNiagaraScriptSource>(&Script, NAME_None, RF_Transactional);
		Source->NodeGraph = NewObject<UNiagaraGraph>(Source, NAME_None, RF_Transactional);
		Script.SetLatestSource(Source);
		return Source->NodeGraph;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXReadScratchGraph,
	"DreamFX.Native.Graphs.InspectOriginal",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXReadScratchGraph::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	FString Error;
	TUniquePtr<FGraphSurgeon> Surgeon = FGraphSurgeon::Create(Error);
	if (!Surgeon) { AddError(Error); return false; }
	UNiagaraSystem* System = NewObject<UNiagaraSystem>();
	FGCObjectScopeGuard Guard(System);
	UNiagaraScript* Script = NewObject<UNiagaraScript>(System, TEXT("Vortex"));
	System->ScratchPadScripts.Add(Script);
	UNiagaraGraph* Graph = ScratchTests::NewGraph(*Script);
	FGraphNodeCreator<UNiagaraNodeCustomHlsl> Creator(*Graph);
	UNiagaraNodeCustomHlsl* Hlsl = Creator.CreateNode();
	Creator.Finalize();
	Surgeon->SetCustomHlsl(*Hlsl, TEXT("float swirl = 1.25;\n// sample"));
	const bool bDirty = System->GetOutermost()->IsDirty();
	const auto Full = MakeShared<FJsonObject>();
	if (!ReadScratchGraphs(*System, Full, Error)) { AddError(Error); return false; }
	TestTrue(TEXT("original source contains the multiline body"), ScratchTests::Text(Full).Contains(TEXT("float swirl = 1.25;\\n// sample")));
	TestFalse(TEXT("process-local types absent"), ScratchTests::Text(Full).Contains(TEXT("RegisteredTypeIndex")));
	const auto& Items = Full->GetArrayField(TEXT("graphs"));
	if (!TestEqual(TEXT("one declared script"), Items.Num(), 1)) { return false; }
	const FString Revision = Items[0]->AsObject()->GetStringField(TEXT("revision"));
	Hlsl->SetNodePosX(990.0f);
	Hlsl->NodeComment = TEXT("editor annotation");
	Hlsl->CreateNewGuid();
	const auto Outline = MakeShared<FJsonObject>();
	if (!ReadScratchGraphs(*System, Outline, Error, true, true)) { AddError(Error); return false; }
	TestTrue(TEXT("layout and GUIDs do not affect revision"), ScratchTests::Text(Outline).Contains(Revision));
	TestTrue(TEXT("comment available outside semantic document"), ScratchTests::Text(Outline).Contains(TEXT("editor annotation")));
	TestFalse(TEXT("outline omits source"), ScratchTests::Text(Outline).Contains(TEXT("swirl")));
	Surgeon->SetCustomHlsl(*Hlsl, TEXT("float swirl = 2.0;"));
	const auto Changed = MakeShared<FJsonObject>();
	if (!ReadScratchGraphs(*System, Changed, Error)) { AddError(Error); return false; }
	TestFalse(TEXT("source change affects revision"), ScratchTests::Text(Changed).Contains(Revision));
	TestEqual(TEXT("original dirty flag"), System->GetOutermost()->IsDirty(), bDirty);
	TestEqual(TEXT("read does not create scripts"), System->ScratchPadScripts.Num(), 1);
	System->ScratchPadScripts.Add(Script);
	const auto Duplicate = MakeShared<FJsonObject>();
	if (!ReadScratchGraphs(*System, Duplicate, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("duplicate owner reports ambiguity"), Duplicate->GetArrayField(TEXT("gaps")).Num(), 1);
	return true;
}

#endif
