#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Native/DreamFXGraphs.h"
#include "DreamFXParser.h"
#include "Misc/PackageName.h"
#include "Generation/DreamFXGenerator.h"
#include "Generation/DreamFXGraphSurgeon.h"
#include "Generation/DreamFXModuleGenerator.h"
#include "EdGraph/EdGraphPin.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeCustomHlsl.h"
#include "NiagaraNodeInput.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraScriptVariable.h"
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

namespace UE::DreamFX::Editor::ScratchTests
{
	static bool Vortex(FAutomationTestBase& Test, const TSharedRef<FJsonObject>& Document, bool bDynamic = false)
	{
		const FString Name = TEXT("DreamFXAutomation/M_Vortex_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString Source = FString::Printf(
			TEXT("%s(Name=\"%s\",Root=\"Game\"){ Settings={Usage=%s;} Inputs={float Strength=2.5;} Body={\n%s\n}}"),
			bDynamic ? TEXT("DynamicInput") : TEXT("Module"), *Name,
			bDynamic ? TEXT("DynamicInput; Output=float") : TEXT("[ParticleUpdate]"),
			bDynamic ? TEXT("return Strength * 2.0;") :
				TEXT("float3 V = Particles.Velocity;\nParticles.Velocity = V + float3(-V.y, V.x, 0.0) * Strength;"));
		FDiagnosticSink Diagnostics;
		FDocument Parsed;
		if (!FParser::ParseText(Source, TEXT("ScratchVortex.dfm"), Parsed, Diagnostics))
		{
			Test.AddError(Diagnostics.FormatAll());
			return false;
		}
		FGenerateOptions Options;
		Options.bSave = false;
		const auto Built = FModuleGenerator::Generate(Parsed, Options, Diagnostics);
		if (!Built.bSucceeded || !Built.Script) { Test.AddError(Diagnostics.FormatAll()); return false; }
		FString Error;
		if (!ReadScriptGraph(*Built.Script, TEXT("system"), Document, Error)) { Test.AddError(Error); return false; }
		if (!Document->GetBoolField(TEXT("canRestore")))
		{
			for (const auto& Gap : Document->GetArrayField(TEXT("gaps"))) { Test.AddError(Gap->AsString()); }
			return false;
		}
		Document->SetStringField(TEXT("name"), bDynamic ? TEXT("Gain") : TEXT("Vortex"));
		return true;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXRestoreScratchVortex,
	"DreamFX.Native.Graphs.Vortex",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXRestoreScratchVortex::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	FString Error;
	const auto Original = MakeShared<FJsonObject>();
	if (!ScratchTests::Vortex(*this, Original)) { return false; }
	TestEqual(TEXT("Input, MapGet, CustomHlsl, MapSet, Output"), Original->GetIntegerField(TEXT("nodeCount")), 5);
	const auto& Nodes = Original->GetObjectField(TEXT("graph"))->GetArrayField(TEXT("nodes"));
	if (Nodes.IsEmpty()) { AddError(TEXT("Vortex is empty.")); return false; }
	const auto& Root = Nodes[0]->AsObject();
	TestTrue(TEXT("output starts semantic traversal"), Root->GetStringField(TEXT("class")).EndsWith(TEXT("NiagaraNodeOutput")));
	const FString OutputClass = Root->GetStringField(TEXT("class"));
	Root->SetStringField(TEXT("class"), TEXT("/Script/NiagaraEditor.NiagaraNode_UNKNOWN"));
	TestFalse(TEXT("unknown node blocked"), RestoreScriptGraph(*NewObject<UNiagaraScript>(), Original, Error));
	TestTrue(TEXT("unknown node located"), Error.Contains(TEXT("n0")));
	Root->SetStringField(TEXT("class"), OutputClass);
	const auto& Ports = Root->GetArrayField(TEXT("pins"));
	if (Ports.IsEmpty()) { AddError(TEXT("Missing output ports.")); return false; }
	const auto Wire = Ports[0]->AsObject()->GetArrayField(TEXT("links"));
	Ports[0]->AsObject()->SetArrayField(TEXT("links"), {});
	TestFalse(TEXT("asymmetric link rejected"), RestoreScriptGraph(*NewObject<UNiagaraScript>(), Original, Error));
	TestTrue(TEXT("link error is specific"), Error.Contains(TEXT("wire")));
	Ports[0]->AsObject()->SetArrayField(TEXT("links"), Wire);
	Original->SetStringField(TEXT("Body"), TEXT("ambiguous"));
	TestFalse(TEXT("graph and Body are exclusive"), RestoreScriptGraph(*NewObject<UNiagaraScript>(), Original, Error));
	Original->RemoveField(TEXT("Body"));

	UNiagaraSystem* System = NewObject<UNiagaraSystem>();
	FGCObjectScopeGuard Guard(System);
	UNiagaraScript* Candidate = NewObject<UNiagaraScript>(System, TEXT("Vortex"));
	System->ScratchPadScripts.Add(Candidate);
	if (!RestoreScriptGraph(*Candidate, Original, Error)) { AddError(Error); return false; }
	TestFalse(TEXT("existing graph protected"), RestoreScriptGraph(*Candidate, Original, Error));
	auto* ScriptSource = Cast<UNiagaraScriptSource>(Candidate->GetLatestSource());
	if (!ScriptSource || !ScriptSource->NodeGraph) { AddError(TEXT("No restored source.")); return false; }
	UNiagaraGraph& Graph = *ScriptSource->NodeGraph;
	TestEqual(TEXT("independent native node count"), Graph.Nodes.Num(), 5);
	const FNiagaraVariable Strength(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Module.Strength"));
	const auto* Meta = Graph.GetAllMetaData().FindRef(Strength).Get();
	if (!Meta || !Meta->GetDefaultValueData()) { AddError(TEXT("No Strength default.")); return false; }
	float Default = 0.0f;
	FMemory::Memcpy(&Default, Meta->GetDefaultValueData(), sizeof(Default));
	TestEqual(TEXT("independent native default"), Default, 2.5f);
	int32 Inputs = 0;
	for (const UEdGraphNode* Node : Graph.Nodes)
	{
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin->Direction == EGPD_Input) { Inputs += Pin->LinkedTo.Num(); }
		}
	}
	TestEqual(TEXT("native wires agree"), Inputs, Original->GetIntegerField(TEXT("edgeCount")));
	return true;
}

namespace UE::DreamFX::Editor::ScratchTests
{
	static TSharedPtr<FJsonObject> Refetch(const TSharedRef<FJsonObject>& Input)
	{
		TSharedPtr<FJsonObject> Output;
		FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text(Input)), Output);
		return Output;
	}

	static TSharedPtr<FJsonObject> HlslProperties(const TSharedRef<FJsonObject>& Document)
	{
		for (const auto& Item : Document->GetObjectField(TEXT("graph"))->GetArrayField(TEXT("nodes")))
		{
			const auto& Props = Item->AsObject()->GetObjectField(TEXT("properties"));
			if (Props->HasField(TEXT("CustomHlsl"))) { return Props; }
		}
		return nullptr;
	}

	static TSharedRef<FJsonObject> Catalog(const TArray<TSharedPtr<FJsonValue>>& Scripts)
	{
		auto Result = MakeShared<FJsonObject>();
		Result->SetArrayField(TEXT("graphs"), Scripts);
		Result->SetArrayField(TEXT("gaps"), TArray<TSharedPtr<FJsonValue>>{});
		return Result;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXScratchRecovery,
	"DreamFX.Native.Graphs.CompileRecovery",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXScratchRecovery::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const auto Document = MakeShared<FJsonObject>();
	if (!ScratchTests::Vortex(*this, Document)) { return false; }
	const auto Props = ScratchTests::HlslProperties(Document);
	if (!Props) { AddError(TEXT("Missing HLSL node.")); return false; }
	const FString Good = Props->GetStringField(TEXT("CustomHlsl"));
	const FString Target = TEXT("/Game/DreamFXAutomation/NS_ScratchRecovery_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	auto Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("action"), TEXT("restoreGraphs"));
	Request->SetStringField(TEXT("target"), Target);
	Request->SetBoolField(TEXT("save"), true);
	const auto Row = MakeShared<FJsonValueObject>(Document);
	Request->SetObjectField(TEXT("catalog"), ScratchTests::Catalog({ Row, Row }));
	FString Error;
	TestFalse(TEXT("duplicate owner blocked"), RunGraphAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("duplicate identity reported"), Error.Contains(TEXT("Ambiguous")));
	Request->SetObjectField(TEXT("catalog"), ScratchTests::Catalog({ Row }));
	Props->SetStringField(TEXT("CustomHlsl"), Good + TEXT("\nDreamFXMissingSwirlFunction();"));
	AddExpectedError(TEXT("DreamFXMissingSwirlFunction|Error compiling|Compile failed|Vector VM|向量VM"),
		EAutomationExpectedErrorFlags::Contains, 0);
	for (int32 Attempt = 0; Attempt < 2; ++Attempt)
	{
		const auto Failure = MakeShared<FJsonObject>();
		TestFalse(TEXT("broken HLSL blocked"), RunGraphAction(Request, Failure, Error));
		if (!TestTrue(TEXT("failed during compile"), Error.Contains(TEXT("Compile failed"))))
		{
			AddError(TEXT("Unexpected restore failure: ") + Error);
			return false;
		}
		TestFalse(TEXT("no false success"), Failure->GetBoolField(TEXT("saved")));
		TestFalse(TEXT("no file"), FPackageName::DoesPackageExist(Target));
		TestNull(TEXT("failed compile does not allocate target"), FindPackage(nullptr, *Target));
	}
	Props->SetStringField(TEXT("CustomHlsl"), Good);
	Request->RemoveField(TEXT("save"));
	const auto Result = MakeShared<FJsonObject>();
	if (!RunGraphAction(Request, Result, Error)) { AddError(Error); return false; }
	TestFalse(TEXT("transient by default"), Result->GetBoolField(TEXT("saved")));
	TestNull(TEXT("preview does not allocate target"), FindPackage(nullptr, *Target));
	return true;
}

#endif
