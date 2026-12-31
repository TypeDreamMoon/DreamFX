#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Native/DreamFXGraphs.h"
#include "Native/DreamFXGraphsInternal.h"
#include "Schema/DreamFXModuleLibraryCache.h"
#include "Schema/DreamFXModuleLibrary.h"
#include "DreamFXParser.h"
#include "DreamFXSupportTestPackages.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "FXSystem.h"
#include "NiagaraComponent.h"
#include "NiagaraEmitterInstance.h"
#include "NiagaraSystemInstanceController.h"
#include "Engine/World.h"
#include "NiagaraDataSet.h"
#include "NiagaraSystemInstance.h"
#include "PreviewScene.h"
#include "Misc/PackageName.h"
#include "Misc/EngineVersionComparison.h"
#include "Adapter/DreamFXNiagaraAdapter.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraEmitterFactoryNew.h"
#include "NiagaraSystemFactoryNew.h"
#include "PackageTools.h"
#include "UObject/ReferenceChainSearch.h"
#include "UObject/SavePackage.h"
#include "Generation/DreamFXGenerator.h"
#include "Generation/DreamFXGraphSurgeon.h"
#include "Generation/DreamFXModuleGenerator.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeCustomHlsl.h"
#include "NiagaraNodeInput.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraScriptVariable.h"
#include "NiagaraValidationRule.h"
#include "UObject/UnrealType.h"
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
		// Niagara subscribes matching parameters in PostLoad. Establish the same state on
		// the unsaved authoring fixture before freezing the first-generation baseline.
		FSynchronizeWithParameterDefinitionsArgs Sync;
		Sync.bForceGatherDefinitions = true;
		Sync.bSubscribeAllNameMatchParameters = true;
		FVersionedNiagaraScript Adapter(Built.Script);
		Adapter.SynchronizeWithParameterDefinitions(Sync);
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
	const auto& PinType = Ports[0]->AsObject()->GetObjectField(TEXT("type"));
	const FString DeclaredType = PinType->GetStringField(TEXT("PinSubCategoryObject"));
	PinType->SetStringField(TEXT("PinSubCategoryObject"), TEXT("/Script/Engine.World"));
	TestFalse(TEXT("unregistered engine object refused"), RestoreScriptGraph(*NewObject<UNiagaraScript>(), Original, Error));
	TestTrue(TEXT("bad pin type localized"), Error.Contains(TEXT("n0.p0")));
	PinType->SetStringField(TEXT("PinSubCategoryObject"), DeclaredType);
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
	if (Graph.Nodes.IsEmpty() || Graph.Nodes[0]->Pins.IsEmpty()) { AddError(TEXT("No restored pin.")); return false; }
	UEdGraphPin& TestPin = *Graph.Nodes[0]->Pins[0];
	auto CheckPin = [&](const TCHAR* Label, bool bRestorable)
	{
		const auto Inspection = MakeShared<FJsonObject>();
		if (!ReadScriptGraph(*Candidate, TEXT("system"), Inspection, Error)) { AddError(Error); return; }
		TestEqual(Label, Inspection->GetBoolField(TEXT("canRestore")), bRestorable);
	};
	TestPin.bOrphanedPin = true;
	CheckPin(TEXT("orphaned pin blocks restore"), false);
	TestPin.bOrphanedPin = false;
#if !UE_VERSION_OLDER_THAN(5, 7, 0)
	TestPin.bDeprecated = true;
	CheckPin(TEXT("deprecated pin blocks restore"), false);
	TestPin.bDeprecated = false;
#endif
	CheckPin(TEXT("resolved pin restores eligibility"), true);
	FGraphNodeCreator<UEdGraphNode_Comment> CommentCreator(Graph);
	auto* Comment = CommentCreator.CreateNode();
	CommentCreator.Finalize();
	Comment->NodeComment = TEXT("Vortex note");
	Comment->NodeWidth = 430;
	Comment->NodeHeight = 240;
	Comment->FontSize = 21;
	const auto Layout = MakeShared<FJsonObject>();
	if (!ReadScratchGraphs(*System, Layout, Error, false, true)) { AddError(Error); return false; }
	const auto LayoutDocument = Layout->GetArrayField(TEXT("graphs"))[0]->AsObject().ToSharedRef();
	TestEqual(TEXT("comment excluded from revision"), LayoutDocument->GetStringField(TEXT("revision")),
		Original->GetStringField(TEXT("revision")));
	auto* Copy = NewObject<UNiagaraScript>();
	FGCObjectScopeGuard CopyGuard(Copy);
	if (!RestoreScriptGraph(*Copy, LayoutDocument, Error)) { AddError(Error); return false; }
	const auto* CopySource = Cast<UNiagaraScriptSource>(Copy->GetLatestSource());
	const auto* RestoredComment = CopySource && CopySource->NodeGraph
		? Cast<UEdGraphNode_Comment>(CopySource->NodeGraph->Nodes.Last()) : nullptr;
	if (!TestNotNull(TEXT("restored comment box"), RestoredComment)) { return false; }
	TestEqual(TEXT("comment style"), RestoredComment->FontSize, 21);
	TestEqual(TEXT("comment text"), RestoredComment->NodeComment, FString(TEXT("Vortex note")));
	auto* Existing = DuplicateObject<UNiagaraScript>(Candidate, System, TEXT("PreviousExtraction"));
	if (!Existing || !CompareMaterializedScript(*Candidate, *Existing, Error)) { AddError(Error); return false; }
	auto Surgeon = FGraphSurgeon::Create(Error);
	if (!Surgeon) { AddError(Error); return false; }
	bool bEdited = false;
	for (UEdGraphNode* Node : Graph.Nodes)
	{
		if (auto* Custom = Cast<UNiagaraNodeCustomHlsl>(Node))
		{
			Surgeon->SetCustomHlsl(*Custom, TEXT("// unsaved change in original"));
			bEdited = true;
		}
	}
	TestTrue(TEXT("edited native HLSL"), bEdited);
	TestFalse(TEXT("stale extraction refused"), CompareMaterializedScript(*Candidate, *Existing, Error));
	AddInfo(TEXT("Extraction comparison: ") + Error);
	TestTrue(TEXT("drift diagnosed at original field"), Error.Contains(TEXT(".properties.CustomHlsl")));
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

namespace UE::DreamFX::Editor::ScratchTests
{
	static bool RestoreFixture(SupportTests::FCreatedPackages& Files, const TSharedRef<FJsonObject>& Request,
		const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		if (!GEditor || !GEditor->Trans || GEditor->IsTransactionActive() || GUndo)
		{
			Error = TEXT("Cannot run a fixture inside another transaction.");
			return false;
		}
		const FGuid Undo = GEditor->Trans->GetUndoContext(false).TransactionId;
		const int32 Count = GEditor->Trans->GetQueueLength();
		if (!RunGraphAction(Request, Result, Error) || !Result->GetBoolField(TEXT("saved"))
			|| !Files.Record(Request->GetStringField(TEXT("target")))) { return false; }
		if (GUndo || GEditor->IsTransactionActive() || Count != GEditor->Trans->GetQueueLength()
			|| Undo != GEditor->Trans->GetUndoContext(false).TransactionId)
		{
			Error = FString::Printf(TEXT("Graph transfer changed the editor undo history (%d -> %d, latest '%s')."),
				Count, GEditor->Trans->GetQueueLength(), *GEditor->Trans->GetUndoContext(false).Title.ToString());
			return false;
		}
		return true;
	}

	static bool Unload(FAutomationTestBase& Test, const FString& Asset)
	{
		UNiagaraSystem* Loaded = FindObject<UNiagaraSystem>(nullptr, *Asset);
		if (!Loaded) { Test.AddError(TEXT("No loaded target: ") + Asset); return false; }
		TWeakObjectPtr<UNiagaraSystem> Original(Loaded);
		for (int32 Attempt = 0; Attempt < 2 && Original.IsValid(); ++Attempt)
		{
			TArray<UPackage*> Packages = { Original->GetOutermost() };
			UPackageTools::FUnloadPackageParams Params(Packages);
			Params.bResetTransBuffer = false;
			UPackageTools::UnloadPackages(Params);
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		}
		if (Original.IsValid())
		{
			FReferenceChainSearch Held(Original.Get(), EReferenceChainSearchMode::Shortest | EReferenceChainSearchMode::PrintResults);
			Test.AddError(TEXT("Cannot claim a cold reload, original still resident: ") + Asset);
			return false;
		}
		return true;
	}

	static bool VerifyNative(FAutomationTestBase& Test, UNiagaraSystem& System)
	{
		TArray<FString> Errors;
		FCompileStateInfo State;
		if (!FNiagaraAdapter::CompileAndWait(&System, false, State, Errors) || State.bHasErrors || State.bIsStale)
		{
			Test.AddError(TEXT("Reloaded container failed to compile. ") + FString::Join(Errors, TEXT(" ")));
			return false;
		}
		if (!Test.TestEqual(TEXT("system-owned Vortex and Gain"), System.ScratchPadScripts.Num(), 2)
			|| !Test.TestEqual(TEXT("emitter owners"), System.GetEmitterHandles().Num(), 2)) { return false; }
		TSet<UNiagaraScript*> Scripts;
		for (UNiagaraScript* Script : System.ScratchPadScripts)
		{
			if (!Script || Script->GetOuter() != &System) { Test.AddError(TEXT("Bad system scope.")); return false; }
			Scripts.Add(Script);
		}
		for (const auto& Handle : System.GetEmitterHandles())
		{
			const auto* Data = Handle.GetInstance().GetEmitterData();
			if (!Data || !Data->ScratchPads || Data->ScratchPads->Scripts.Num() != 1)
			{
				Test.AddError(TEXT("Missing or extra emitter-private script."));
				return false;
			}
			UNiagaraScript* Script = Data->ScratchPads->Scripts[0];
			if (!Script || Script->GetOuter() != Data->ScratchPads.Get() || Script->GetName() != TEXT("Vortex"))
			{
				Test.AddError(TEXT("Emitter script alias or scope mismatch."));
				return false;
			}
			Scripts.Add(Script);
		}
		if (!Test.TestEqual(TEXT("no merged private scopes"), Scripts.Num(), 4)) { return false; }
		for (UNiagaraScript* Script : Scripts)
		{
			auto* Source = Cast<UNiagaraScriptSource>(Script->GetLatestSource());
			if (!Source || !Source->NodeGraph || Source->NodeGraph->GetOutermost() != System.GetOutermost())
			{
				Test.AddError(TEXT("Foreign or missing private graph."));
				return false;
			}
			for (const UEdGraphNode* Node : Source->NodeGraph->Nodes)
			{
				if (!Node || Node->GetOuter() != Source->NodeGraph.Get()) { Test.AddError(TEXT("Foreign node.")); return false; }
				for (const UEdGraphPin* Pin : Node->Pins)
				{
					for (const UEdGraphPin* Other : Pin->LinkedTo)
					{
						if (!Other || Other->GetOwningNode()->GetOuter() != Node->GetOuter())
						{
							Test.AddError(TEXT("Foreign wire."));
							return false;
						}
					}
				}
			}
			ScratchGraphs::Compile(*Script);
			const auto Status = Script->GetLastCompileStatus();
			if ((Status != ENiagaraScriptCompileStatus::NCS_UpToDate && Status != ENiagaraScriptCompileStatus::NCS_UpToDateWithWarnings)
				|| !Script->AreScriptAndSourceSynchronized())
			{
				Test.AddError(TEXT("Stale or failed reloaded private VM: ") + Script->GetPathName());
				return false;
			}
		}
		return true;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXScratchColdGenerations,
	"DreamFX.Native.Graphs.FourColdGenerations",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXScratchColdGenerations::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const auto Module = MakeShared<FJsonObject>();
	const auto Gain = MakeShared<FJsonObject>();
	if (!ScratchTests::Vortex(*this, Module) || !ScratchTests::Vortex(*this, Gain, true)) { return false; }
	const auto A = ScratchTests::Refetch(Module);
	const auto B = ScratchTests::Refetch(Module);
	if (!A || !B) { AddError(TEXT("Cannot reparse Vortex.")); return false; }
	A->SetStringField(TEXT("owner"), TEXT("emitter:Left"));
	B->SetStringField(TEXT("owner"), TEXT("emitter:Right"));
	const auto Props = ScratchTests::HlslProperties(B.ToSharedRef());
	if (!Props) { AddError(TEXT("Missing HLSL.")); return false; }
	Props->SetStringField(TEXT("CustomHlsl"), Props->GetStringField(TEXT("CustomHlsl")) + TEXT("\n// only Right"));
	auto Input = ScratchTests::Catalog({ MakeShared<FJsonValueObject>(Module), MakeShared<FJsonValueObject>(Gain),
		MakeShared<FJsonValueObject>(A), MakeShared<FJsonValueObject>(B) });
	SupportTests::FCreatedPackages Files(*this, TEXT("/Game/DreamFXAutomation/"));
	const FString Prefix = TEXT("/Game/DreamFXAutomation/NS_ScratchCold_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	FString Error, Baseline;
	for (int32 Round = 1; Round <= 4; ++Round)
	{
		const FString Target = Prefix + TEXT("_") + FString::FromInt(Round);
		auto Request = MakeShared<FJsonObject>();
		Request->SetStringField(TEXT("action"), TEXT("restoreGraphs"));
		Request->SetObjectField(TEXT("catalog"), Input);
		Request->SetStringField(TEXT("target"), Target);
		Request->SetBoolField(TEXT("save"), true);
		const auto Result = MakeShared<FJsonObject>();
		if (!ScratchTests::RestoreFixture(Files, Request, Result, Error)) { AddError(Error); return false; }
		if (!TestTrue(TEXT("new file saved"), Result->GetBoolField(TEXT("saved")) && FPackageName::DoesPackageExist(Target))) { return false; }
		TestFalse(TEXT("same path cannot be overwritten"), RunGraphAction(Request, MakeShared<FJsonObject>(), Error));
		const FString Asset = Result->GetStringField(TEXT("asset"));
		if (!ScratchTests::Unload(*this, Asset)) { return false; }
		UNiagaraSystem* Reloaded = LoadObject<UNiagaraSystem>(nullptr, *Asset);
		if (!TestNotNull(TEXT("disk reload"), Reloaded) || !ScratchTests::VerifyNative(*this, *Reloaded)) { return false; }
		const auto Read = MakeShared<FJsonObject>();
		if (!ReadScratchGraphs(*Reloaded, Read, Error)) { AddError(Error); return false; }
		if (!TestTrue(TEXT("catalog clean"), Read->GetArrayField(TEXT("gaps")).IsEmpty())
			|| !TestEqual(TEXT("four scopes and usages"), Read->GetArrayField(TEXT("graphs")).Num(), 4)) { return false; }
		const auto& Before = Result->GetArrayField(TEXT("graphs"));
		const auto& After = Read->GetArrayField(TEXT("graphs"));
		for (int32 Index = 0; Index < After.Num(); ++Index)
		{
			const auto& Row = After[Index]->AsObject();
			if (!TestTrue(TEXT("no semantic loss"), FJsonValue::CompareEqual(*Before[Index], *After[Index]))) { return false; }
			if (!TestEqual(TEXT("only right graph was edited"), ScratchTests::Text(Row.ToSharedRef()).Contains(TEXT("only Right")),
				Row->GetStringField(TEXT("owner")) == TEXT("emitter:Right"))) { return false; }
		}
		const auto Lookup = MakeShared<FJsonObject>();
		Lookup->SetStringField(TEXT("action"), TEXT("readGraph"));
		Lookup->SetStringField(TEXT("asset"), Asset);
		Lookup->SetStringField(TEXT("name"), TEXT("Vortex"));
		const auto Choices = MakeShared<FJsonObject>();
		TestFalse(TEXT("ambiguous short name"), RunGraphAction(Lookup, Choices, Error));
		TestEqual(TEXT("three candidates"), Choices->GetArrayField(TEXT("graphs")).Num(), 3);
		Lookup->SetStringField(TEXT("owner"), TEXT("emitter:Right"));
		const auto One = MakeShared<FJsonObject>();
		if (!RunGraphAction(Lookup, One, Error)) { AddError(Error); return false; }
		TestEqual(TEXT("exact owner"), One->GetArrayField(TEXT("graphs")).Num(), 1);
		const FString Canonical = ScratchTests::Text(Read);
		if (Round == 1) { Baseline = Canonical; }
		if (Canonical != Baseline) { AddError(TEXT("Canonical export drift in generation ") + FString::FromInt(Round)); return false; }
		if (!ScratchTests::Unload(*this, Asset)) { return false; }
		const auto Reparsed = ScratchTests::Refetch(Read);
		if (!Reparsed) { AddError(TEXT("Cold input failed to parse.")); return false; }
		Input = Reparsed.ToSharedRef();
		AddInfo(FString::Printf(TEXT("Generation %d: %s, four private scripts, %d canonical characters"), Round, *Asset, Canonical.Len()));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXGraphResolution,
	"DreamFX.Native.Graphs.ResolutionScope",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXGraphResolution::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	auto* Script = NewObject<UNiagaraScript>();
	FGCObjectScopeGuard Guard(Script);
	Script->Usage = ENiagaraScriptUsage::Module;
	const FString Ref = TEXT("private:emitter:Left/Vortex");
	TMap<FString, UNiagaraScript*> Declarations;
	Declarations.Add(Ref, Script);
	FString Error;
	const auto Shared = FModuleLibraryCache::Get({});
	TestFalse(TEXT("no graph aliases before scope"), UsesGraphScripts());
	{
		const ScratchGraphs::FScriptScope Scope(Declarations);
		TestTrue(TEXT("graph scope acquired"), Scope.bActive);
		const ScratchGraphs::FScriptScope Nested(Declarations);
		TestFalse(TEXT("nested scope refused"), Nested.bActive);
		const auto Library = FModuleLibraryCache::Get({});
		TestTrue(TEXT("isolated probe caches"), &Library.Get() != &Shared.Get());
		TestTrue(TEXT("qualified private module"), Library->FindModule(Ref, Error) == Script);
		TestNull(TEXT("module cannot be used as a dynamic input"), Library->FindDynamicInput(Ref, Error));
		TestNull(TEXT("no sibling search"), Library->FindModule(TEXT("private:emitter:Right/Vortex"), Error));
		TestEqual(TEXT("quote private identity"), Library->FindAddressableName(Script, false), TEXT("`") + Ref + TEXT("`"));
	}
	TestFalse(TEXT("scope restored"), UsesGraphScripts());
	TestNull(TEXT("no global alias"), ResolveGraphScript(Ref, false, Error));
	TestTrue(TEXT("private fallback disabled"), GraphScriptName(Script).IsEmpty());
	return true;
}

namespace UE::DreamFX::Editor::ScratchTests
{
	static FString ConsumerSource()
	{
		return TEXT("System(Name=\"GraphConsumer\",Root=\"Game\"){ Emitter Motes { ")
			TEXT("Settings={ AllocationMode=Fixed; PreAllocationCount=32; } ")
			TEXT("EmitterUpdate = { EmitterState(LifeCycleMode=Self,LoopBehavior=Infinite); SpawnRate(SpawnRate=8.0); } ")
			TEXT("ParticleSpawn = { Vector Particles.Velocity=(1.0,2.0,0.0); float Particles.Lifetime=1.0; } ")
			TEXT("ParticleUpdate = { `private:emitter:Motes/Vortex`(Strength=`private:system/Gain`(Strength=0.25)); } ")
			TEXT("SpriteRenderer R {} } }");
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXGraphConsumer,
	"DreamFX.Native.Graphs.ConsumerSystem",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXGraphConsumer::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const auto Module = MakeShared<FJsonObject>();
	const auto Gain = MakeShared<FJsonObject>();
	if (!ScratchTests::Vortex(*this, Module) || !ScratchTests::Vortex(*this, Gain, true)) { return false; }
	Module->SetStringField(TEXT("owner"), TEXT("emitter:Motes"));
	const auto Input = ScratchTests::Catalog({ MakeShared<FJsonValueObject>(Gain), MakeShared<FJsonValueObject>(Module) });
	const FString Source = ScratchTests::ConsumerSource();
	const FString Target = TEXT("/Game/DreamFXAutomation/NS_ScratchConsumer_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	auto Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("action"), TEXT("restoreGraphs"));
	Request->SetStringField(TEXT("target"), Target);
	Request->SetBoolField(TEXT("save"), true);
	Request->SetObjectField(TEXT("catalog"), Input);
	FString Error;
	Input->SetStringField(TEXT("source"), Source.Replace(TEXT("emitter:Motes"), TEXT("emitter:Other")));
	TestFalse(TEXT("cross-emitter private script rejected"), RunGraphAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("scope error"), Error.Contains(TEXT("cannot consume")));
	Input->SetStringField(TEXT("source"), Source.Replace(TEXT("GraphConsumer"), TEXT("ExistingProjectAsset")));
	TestFalse(TEXT("embedded target redirect rejected"), RunGraphAction(Request, MakeShared<FJsonObject>(), Error));
	Input->SetStringField(TEXT("source"), Source.Replace(TEXT("Emitter Motes"), TEXT("Settings={EffectType=\"/Game/Other.Other\";} Emitter Motes")));
	TestFalse(TEXT("consumer source cannot load external setting paths"), RunGraphAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("unsupported system field identified"), Error.Contains(TEXT("EffectType")));
	Input->SetStringField(TEXT("source"), Source.Replace(TEXT("SpriteRenderer R {}"), TEXT("SpriteRenderer R { Material=\"/Game/Other.Other\"; }")));
	TestFalse(TEXT("consumer cannot replace the stock sprite material"), RunGraphAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("unsupported renderer field identified"), Error.Contains(TEXT("Material")));
	TestNull(TEXT("no package from invalid source"), FindPackage(nullptr, *Target));
	Input->SetStringField(TEXT("source"), Source);
	const auto Result = MakeShared<FJsonObject>();
	SupportTests::FCreatedPackages Files(*this, TEXT("/Game/DreamFXAutomation/"));
	if (!ScratchTests::RestoreFixture(Files, Request, Result, Error)) { AddError(Error); return false; }
	if (!TestTrue(TEXT("consumer saved"), Result->GetBoolField(TEXT("saved"))) ||
		!TestEqual(TEXT("full consumer"), Result->GetStringField(TEXT("scope")), FString(TEXT("consumerSystem")))) { return false; }
	const FString Asset = Result->GetStringField(TEXT("asset"));
	if (!ScratchTests::Unload(*this, Asset)) { return false; }
	auto* System = LoadObject<UNiagaraSystem>(nullptr, *Asset);
	if (!System || System->ScratchPadScripts.Num() != 1 || System->GetEmitterHandles().Num() != 1)
	{
		AddError(TEXT("Wrong reloaded system topology."));
		return false;
	}
	FCompileStateInfo State;
	TArray<FString> Errors;
	if (!FNiagaraAdapter::CompileAndWait(System, false, State, Errors) || State.bHasErrors || State.bIsStale)
	{
		AddError(FString::Join(Errors, TEXT(" ")));
		return false;
	}
	const auto* Data = System->GetEmitterHandles()[0].GetInstance().GetEmitterData();
	if (!Data || !Data->ScratchPads || Data->ScratchPads->Scripts.Num() != 1 || !Data->UpdateScriptProps.Script)
	{
		AddError(TEXT("Missing emitter-private owner or update script."));
		return false;
	}
	TestTrue(TEXT("real particle update VM has bytecode"), Data->UpdateScriptProps.Script->GetVMExecutableData().HasByteCode());
	const auto* Update = Cast<UNiagaraScriptSource>(Data->UpdateScriptProps.Script->GetLatestSource());
	if (!Update || !Update->NodeGraph) { AddError(TEXT("Missing consumer update graph.")); return false; }
	bool bModule = false, bDynamic = false;
	for (const UEdGraphNode* Node : Update->NodeGraph->Nodes)
	{
		if (const auto* Call = Cast<UNiagaraNodeFunctionCall>(Node))
		{
			bModule |= Call->FunctionScript == Data->ScratchPads->Scripts[0];
			bDynamic |= Call->FunctionScript == System->ScratchPadScripts[0];
		}
	}
	TestTrue(TEXT("module and dynamic input point into the saved system"), bModule && bDynamic);
	const bool bDirty = System->GetOutermost()->IsDirty();
	auto Inspect = MakeShared<FJsonObject>();
	Inspect->SetStringField(TEXT("action"), TEXT("readGraph"));
	Inspect->SetStringField(TEXT("asset"), Asset);
	Inspect->SetBoolField(TEXT("consumers"), true);
	const auto Export = MakeShared<FJsonObject>();
	const FGuid BeforeRead = GEditor->Trans->GetUndoContext(false).TransactionId;
	const int32 BeforeCount = GEditor->Trans->GetQueueLength();
	if (!RunGraphAction(Inspect, Export, Error)) { AddError(Error); return false; }
	TestTrue(TEXT("consumer read preserved editor history"), BeforeCount == GEditor->Trans->GetQueueLength()
		&& BeforeRead == GEditor->Trans->GetUndoContext(false).TransactionId);
	TestEqual(TEXT("source dirty state unchanged"), System->GetOutermost()->IsDirty(), bDirty);
	TestEqual(TEXT("two private bindings"), Export->GetArrayField(TEXT("privateCalls")).Num(), 2);
	Request->SetBoolField(TEXT("save"), false);
	Request->SetObjectField(TEXT("catalog"), Export);
	const auto Rebuilt = MakeShared<FJsonObject>();
	if (!RunGraphAction(Request, Rebuilt, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("consumer source stable"), Rebuilt->GetStringField(TEXT("source")), Export->GetStringField(TEXT("source")));
	TestFalse(TEXT("no aliases outside graph action"), UsesGraphScripts());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXGraphScriptFields,
	"DreamFX.Native.Graphs.NonDefaultScriptFields",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXGraphScriptFields::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	auto Fixture = []()
	{
		auto* Script = NewObject<UNiagaraScript>();
		auto* Graph = ScratchTests::NewGraph(*Script);
		FGraphNodeCreator<UNiagaraNodeInput> Start(*Graph);
		auto* In = Start.CreateNode();
		In->Usage = ENiagaraInputNodeUsage::Parameter;
		In->Input = FNiagaraVariable(FNiagaraTypeDefinition::GetParameterMapDef(), TEXT("MapIn"));
		Start.Finalize();
		FGraphNodeCreator<UNiagaraNodeOutput> End(*Graph);
		auto* Out = End.CreateNode();
		Out->SetUsage(ENiagaraScriptUsage::Module);
		Out->Outputs.Emplace(FNiagaraTypeDefinition::GetParameterMapDef(), FName(TEXT("Output")));
		End.Finalize();
		In->GetOutputPin(0)->MakeLinkTo(Out->GetInputPin(0));
		Graph->NotifyGraphChanged();
		return Script;
	};
	auto* Original = Fixture();
	FGCObjectScopeGuard Guard(Original);
	auto* Existing = Fixture();
	FGCObjectScopeGuard ExistingGuard(Existing);
	FString Error;
	const auto Baseline = MakeShared<FJsonObject>();
	if (!ReadScriptGraph(*Original, TEXT("system"), Baseline, Error)
		|| !CompareMaterializedScript(*Original, *Existing, Error)) { AddError(Error); return false; }
	const FString Revision = Baseline->GetStringField(TEXT("revision"));
	auto Check = [&](const FString& Field)
	{
		const auto Result = MakeShared<FJsonObject>();
		if (!ReadScriptGraph(*Original, TEXT("system"), Result, Error)) { AddError(Error); return FString(); }
		TestFalse(Field + TEXT(" blocks restore"), Result->GetBoolField(TEXT("canRestore")));
		TestTrue(Field + TEXT(" changes revision"), Result->GetStringField(TEXT("revision")) != Revision);
		TestTrue(Field + TEXT(" reported in gaps"), Result->GetArrayField(TEXT("gaps")).ContainsByPredicate(
			[&](const auto& Gap) { return Gap->AsString().Contains(Field); }));
		TestFalse(Field + TEXT(" blocks extraction reuse"), CompareMaterializedScript(*Original, *Existing, Error));
		TestTrue(Field + TEXT(" identified in comparison"), Error.Contains(Field));
		TestFalse(Field + TEXT(" blocks fresh restoration"), RestoreScriptGraph(*NewObject<UNiagaraScript>(), Result, Error));
		return Result->GetStringField(TEXT("revision"));
	};

	UClass* RuleClass = FindObject<UClass>(nullptr, TEXT("/Script/NiagaraEditor.NiagaraValidationRule_NoEvents"));
	if (!RuleClass || !RuleClass->IsChildOf(UNiagaraValidationRule::StaticClass()))
	{
		AddError(TEXT("Missing installed validation rule."));
		return false;
	}
	auto* Rule = NewObject<UNiagaraValidationRule>(Original, RuleClass);
	Original->ValidationRules.Add(Rule);
	const FString RuleRevision = Check(TEXT("ValidationRules"));
	const auto* Severity = FindFProperty<FEnumProperty>(RuleClass, TEXT("Severity"));
	if (!Severity) { AddError(TEXT("Missing severity field.")); return false; }
	Severity->GetUnderlyingProperty()->SetIntPropertyValue(Severity->ContainerPtrToValuePtr<void>(Rule),
		static_cast<int64>(ENiagaraValidationSeverity::Error));
	TestTrue(TEXT("rule contents affect revision"), Check(TEXT("ValidationRules")) != RuleRevision);
	Original->ValidationRules.Reset();
	const auto* Movie = FindFProperty<FStructProperty>(Original->GetClass(), TEXT("PreviewMoviePath"));
#if UE_VERSION_OLDER_THAN(5, 7, 0)
	TestNull(TEXT("5.6 scripts have no preview movie path"), Movie);
#else
	if (!Movie || Movie->Struct->GetFName() != TEXT("SoftObjectPath")) { AddError(TEXT("No preview movie path.")); return false; }
	auto* Path = Movie->ContainerPtrToValuePtr<FSoftObjectPath>(Original);
	*Path = FSoftObjectPath(TEXT("/Game/Movies/First.First"));
	const FString First = Check(TEXT("PreviewMoviePath"));
	*Path = FSoftObjectPath(TEXT("/Game/Movies/Second.Second"));
	TestTrue(TEXT("movie change affects revision"), Check(TEXT("PreviewMoviePath")) != First);
	Path->Reset();
#endif
	if (!CompareMaterializedScript(*Original, *Existing, Error)) { AddError(Error); return false; }
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXGraphDependencies,
	"DreamFX.Native.Graphs.DependencyRevision",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXGraphDependencies::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Module = TEXT("DreamFXAutomation/M_GraphDependency_") + Suffix;
	const FString Target = TEXT("/Game/DreamFXAutomation/NS_GraphDependency_") + Suffix;
	const FString Casename = FString::Printf(TEXT("Module(Name=\"%s\",Root=\"Game\"){Settings={Usage=[ParticleUpdate];}")
		TEXT("Body={Particles.SpriteRotation = 1.25;}}"), *Module);
	FDiagnosticSink Diagnostics;
	FDocument Parsed;
	if (!FParser::ParseText(Casename, TEXT("Dependency.dfm"), Parsed, Diagnostics))
	{
		AddError(Diagnostics.FormatAll());
		return false;
	}
	FGenerateOptions Options;
	Options.bSave = false;
	Options.bForce = true;
	const auto Generated = FModuleGenerator::Generate(Parsed, Options, Diagnostics);
	if (!Generated.bSucceeded || !Generated.Script) { AddError(Diagnostics.FormatAll()); return false; }
	UNiagaraScript* Dependency = Generated.Script;
	FGCObjectScopeGuard Guard(Dependency);
	const auto Document = MakeShared<FJsonObject>();
	if (!ScratchTests::Vortex(*this, Document)) { return false; }
	Document->GetObjectField(TEXT("graph"))->GetObjectField(TEXT("settings"))->SetStringField(
		TEXT("DeprecationRecommendation"), Dependency->GetPathName());
	auto Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("action"), TEXT("restoreGraphs"));
	Request->SetObjectField(TEXT("catalog"), ScratchTests::Catalog({ MakeShared<FJsonValueObject>(Document) }));
	Request->SetStringField(TEXT("target"), Target);
	FString Error;
	if (!RunGraphAction(Request, MakeShared<FJsonObject>(), Error)) { AddError(Error); return false; }
	Request->SetBoolField(TEXT("save"), true);
	TestFalse(TEXT("unsaved public dependency blocked"), RunGraphAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("names the unsaved package"), Error.Contains(Module));
	TestNull(TEXT("no target on missing dependency"), FindPackage(nullptr, *Target));

	UPackage* Package = Dependency->GetOutermost();
	const FString File = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	Args.Error = GWarn;
	if (FPackageName::DoesPackageExist(Package->GetName()) || !UPackage::SavePackage(Package, Dependency, *File, Args))
	{
		AddError(TEXT("Could not persist the private test dependency."));
		return false;
	}
	SupportTests::FCreatedPackages Files(*this, TEXT("/Game/DreamFXAutomation/"));
	if (!Files.Record(Package->GetName())) { return false; }
	ScratchGraphs::FDependencies Captured;
	if (!Captured.Capture(*Dependency, Error) || !Captured.Verify(Error)) { AddError(Error); return false; }
	Package->SetDirtyFlag(true);
	TestFalse(TEXT("dirty after capture rejected"), Captured.Verify(Error));
	TestTrue(TEXT("specific dependency diagnostic"), Error.Contains(TEXT("dirty")) && Error.Contains(Module));
	TestFalse(TEXT("dirty on entry rejected"), RunGraphAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("dirty dependency untouched"), Package->IsDirty());
	TestNull(TEXT("dirty dependency creates no target"), FindPackage(nullptr, *Target));
	Package->SetDirtyFlag(false); // owned fixture, no data changed
	TestTrue(TEXT("unchanged original bytes accepted after recovery"), Captured.Verify(Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXGraphParentScope,
	"DreamFX.Native.Graphs.ParentScope",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXGraphParentScope::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Name = TEXT("NE_GraphParent_") + Id;
	auto* Package = CreatePackage(*(TEXT("/Game/DreamFXAutomation/") + Name));
	auto* Parent = NewObject<UNiagaraEmitter>(Package, FName(*Name), RF_Public | RF_Standalone | RF_Transactional);
	FGCObjectScopeGuard ParentGuard(Parent);
	UNiagaraEmitterFactoryNew::InitializeEmitter(Parent, false);
	Parent->bIsInheritable = true;
	auto* Data = Parent->GetLatestEmitterData();
	if (!Data || !Data->ScratchPads) { AddError(TEXT("Missing native parent Scratch Pad.")); return false; }
	const auto Input = MakeShared<FJsonObject>();
	if (!ScratchTests::Vortex(*this, Input)) { return false; }
	auto* Script = NewObject<UNiagaraScript>(Data->ScratchPads.Get(), TEXT("Vortex"), RF_Transactional);
	Data->ScratchPads->Scripts.Add(Script);
	FString Error;
	if (!RestoreScriptGraph(*Script, Input, Error)) { AddError(Error); return false; }
	const FGuid Version = Parent->GetExposedVersion().VersionGuid;
	auto* System = NewObject<UNiagaraSystem>(GetTransientPackage(), NAME_None, RF_Transient);
	FGCObjectScopeGuard SystemGuard(System);
	UNiagaraSystemFactoryNew::InitializeSystem(System, true);
	TArray<FString> Errors;
	if (!FNiagaraAdapter::ResetEmitterFromParent(System, TEXT("Child"), Parent, Version, Errors))
	{
		AddError(FString::Join(Errors, TEXT(" ")));
		return false;
	}
	const bool bDirty = Package->IsDirty();
	const auto Result = MakeShared<FJsonObject>();
	if (!ReadScratchGraphs(*System, Result, Error)) { AddError(Error); return false; }
	const auto& Graphs = Result->GetArrayField(TEXT("graphs"));
	if (!TestEqual(TEXT("one inherited script"), Graphs.Num(), 1)) { return false; }
	const auto& Document = Graphs[0]->AsObject();
	TestEqual(TEXT("parent scope"), Document->GetStringField(TEXT("owner")), FString(TEXT("parent:Child")));
	TestEqual(TEXT("parent asset"), Document->GetStringField(TEXT("parentAsset")), Parent->GetPathName());
	TestEqual(TEXT("parent version"), Document->GetStringField(TEXT("parentVersion")), Version.ToString(EGuidFormats::Digits));
	TestFalse(TEXT("inherited script read-only"), Document->GetBoolField(TEXT("canRestore")));
	auto Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("action"), TEXT("restoreGraphs"));
	Request->SetObjectField(TEXT("catalog"), Result);
	TestFalse(TEXT("cannot flatten into child"), RunGraphAction(Request, MakeShared<FJsonObject>(), Error));
	TestEqual(TEXT("parent catalog preserved"), Data->ScratchPads->Scripts.Num(), 1);
	TestTrue(TEXT("original script owner preserved"), Script->GetOuter() == Data->ScratchPads.Get());
	TestEqual(TEXT("parent package dirty state preserved"), Package->IsDirty(), bDirty);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXGraphConsumerRuntime,
	"DreamFX.Native.Graphs.ConsumerRuntime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FDreamFXGraphConsumerRuntime::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const auto Module = MakeShared<FJsonObject>();
	const auto Gain = MakeShared<FJsonObject>();
	if (!ScratchTests::Vortex(*this, Module) || !ScratchTests::Vortex(*this, Gain, true)) { return false; }
	Module->SetStringField(TEXT("owner"), TEXT("emitter:Motes"));
	const auto Catalog = ScratchTests::Catalog({ MakeShared<FJsonValueObject>(Gain), MakeShared<FJsonValueObject>(Module) });
	Catalog->SetStringField(TEXT("source"), ScratchTests::ConsumerSource());
	const auto Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("action"), TEXT("restoreGraphs"));
	Request->SetStringField(TEXT("target"), TEXT("/Game/DreamFXAutomation/NS_GraphRuntime_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	Request->SetBoolField(TEXT("save"), true);
	Request->SetObjectField(TEXT("catalog"), Catalog);
	FString Error;
	const auto Result = MakeShared<FJsonObject>();
	SupportTests::FCreatedPackages Files(*this, TEXT("/Game/DreamFXAutomation/"));
	if (!ScratchTests::RestoreFixture(Files, Request, Result, Error)) { AddError(Error); return false; }
	const FString Path = Result->GetStringField(TEXT("asset"));
	if (!Result->GetBoolField(TEXT("saved")) || !ScratchTests::Unload(*this, Path)) { return false; }
	auto* System = LoadObject<UNiagaraSystem>(nullptr, *Path);
	if (!System) { AddError(TEXT("Cannot reload runtime fixture.")); return false; }
	FGCObjectScopeGuard Guard(System);
	FCompileStateInfo State;
	TArray<FString> Errors;
	if (!FNiagaraAdapter::CompileAndWait(System, false, State, Errors) || State.bHasErrors || State.bIsStale || !System->IsReadyToRun())
	{
		AddError(TEXT("Reloaded fixture not ready. ") + FString::Join(Errors, TEXT(" ")));
		return false;
	}
	const auto* Data = System->GetEmitterHandles().Num() == 1 ? System->GetEmitterHandles()[0].GetInstance().GetEmitterData() : nullptr;
	if (!Data || !Data->UpdateScriptProps.Script || !Data->UpdateScriptProps.Script->GetVMExecutableData().HasByteCode())
	{
		AddError(TEXT("No particle update VM."));
		return false;
	}

	FPreviewScene Scene(FPreviewScene::ConstructionValues().SetTransactional(false).SetCreateDefaultLighting(false));
	UWorld* World = Scene.GetWorld();
	if (!World || !World->Scene) { AddError(TEXT("No private preview world.")); return false; }
	if (!World->FXSystem) { World->FXSystem = FFXSystemInterface::Create(World->GetFeatureLevel(), World->Scene); }
	if (!World->FXSystem) { AddError(TEXT("No preview FX system.")); return false; }
	// The component owns the override parameter store and the lifetime of the simulation.
	auto* Component = NewObject<UNiagaraComponent>(World);
	Component->SetAutoActivate(false);
	Component->SetForceSolo(true);
	Component->SetAllowScalability(false);
	Component->SetAsset(System);
	Scene.AddComponent(Component, FTransform::Identity);
	Component->Activate(true);
	if (!Component->IsActive()) { AddError(TEXT("Vortex component did not activate.")); return false; }

	TOptional<FVector3f> Previous;
	int32 PreviousFrame = INDEX_NONE;
	for (int32 Frame = 1; Frame <= 24; ++Frame)
	{
		Component->AdvanceSimulation(1, 1.0f / 60.0f);
		const auto Controller = Component->GetSystemInstanceController();
		if (!Controller || !Controller->IsValid() || !Controller->IsSolo())
		{
			AddError(TEXT("Vortex component has no active solo controller."));
			return false;
		}
		Controller->WaitForConcurrentTickAndFinalize();
		const FNiagaraSystemInstance* Instance = Controller->IsValid() && Controller->IsSolo()
			? Controller->GetSoloSystemInstance() : nullptr;
		if (!Instance || Instance->IsComplete()) { AddError(TEXT("Vortex simulation ended before readback.")); return false; }
		const auto Emitters = Instance->GetEmitters();
		if (Emitters.Num() != 1 || Emitters[0]->IsDisabled() || Emitters[0]->GetSimTarget() != ENiagaraSimTarget::CPUSim)
		{
			AddError(TEXT("Expected one active CPU emitter."));
			return false;
		}
		if (!Emitters[0]->GetNumParticles())
		{
			Previous.Reset();
			continue;
		}
		const auto& Set = Emitters[0]->GetParticleData();
		const auto* Buffer = Set.GetCurrentData();
		const auto& Type = FNiagaraTypeDefinition::GetVec3Def();
		const auto* Short = Set.GetVariableLayout(FNiagaraVariableBase(Type, TEXT("Velocity")));
		const auto* Full = Set.GetVariableLayout(FNiagaraVariableBase(Type, TEXT("Particles.Velocity")));
		const auto* Layout = Short ? Short : Full;
		if ((Short && Full) || !Layout || Layout->GetNumFloatComponents() != 3 || !Buffer || !Buffer->GetNumInstances())
		{
			AddError(TEXT("Cannot identify particle velocity unambiguously."));
			return false;
		}
		FVector3f Velocity;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			Velocity[Axis] = *Buffer->GetInstancePtrFloat(Layout->GetFloatComponentStart() + Axis, 0);
		}
		if (Velocity.ContainsNaN() || Velocity.SizeSquared() < 0.01f)
		{
			AddError(TEXT("A stationary or invalid sample cannot prove rotation."));
			return false;
		}
		if (Previous.IsSet())
		{
			if (!TestEqual(TEXT("consecutive particle frames"), Frame, PreviousFrame + 1)) { return false; }
			// The dynamic input doubles 0.25. The module adds this coefficient times
			// the perpendicular XY vector, leaving the third component unchanged.
			const FVector3f V = Previous.GetValue();
			const FVector3f Expected(V.X - V.Y * 0.5f, V.Y + V.X * 0.5f, V.Z);
			AddInfo(FString::Printf(TEXT("Frame %d velocity %s -> %s (expected %s)"), Frame,
				*V.ToString(), *Velocity.ToString(), *Expected.ToString()));
			return TestTrue(TEXT("Vortex uses Gain(0.25) in the reloaded update VM"), Velocity.Equals(Expected, 0.0001f));
		}
		Previous = Velocity;
		PreviousFrame = Frame;
	}
	AddError(TEXT("No consecutive CPU particle samples in 24 fixed steps."));
	return false;
}

#endif
