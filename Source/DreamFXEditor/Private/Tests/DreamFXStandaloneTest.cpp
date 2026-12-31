#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "DreamFXParser.h"
#include "Editor.h"
#include "ScopedTransaction.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraph/EdGraphSchema.h"
#include "Native/DreamFXGraphs.h"
#include "UObject/StrongObjectPtr.h"
#include "Generation/DreamFXGenerator.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "Native/DreamFXStandalone.h"
#include "NiagaraEmitter.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeAssignment.h"
#include "NiagaraNodeInput.h"
#include "NiagaraNodeOp.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraRendererProperties.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSystem.h"
#include "PackageTools.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::StandaloneTests
{
	static FString ObjectPath(const FString& Package)
	{
		return Package + TEXT(".") + FPackageName::GetShortName(Package);
	}

	static FString File(const FString& Package)
	{
		return FPackageName::LongPackageNameToFilename(Package, FPackageName::GetAssetPackageExtension());
	}

	struct FFixture
	{
		explicit FFixture(FAutomationTestBase& InTest) : Test(InTest) {}

		FAutomationTestBase& Test;
		const FString Root = TEXT("/Game/DreamFXAutomation/Standalone_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		TMap<FString, FMD5Hash> Files;

		bool Unchanged(const FString& Package) const
		{
			const auto* Loaded = FindPackage(nullptr, *Package);
			const auto* Hash = Files.Find(Package);
			return Test.TestTrue(TEXT("Standalone fixture is clean and unchanged: ") + Package,
				(!Loaded || !Loaded->IsDirty()) && Hash && Hash->IsValid() && FMD5Hash::HashFile(*File(Package)) == *Hash);
		}

		~FFixture()
		{
			// A consumer can still open a parent while its async linker is being
			// flushed. Drain the complete dependency set before removing any file.
			if (Files.IsEmpty() || !DropAll(/*bRequireLoaded=*/false)) { return; }
			for (const auto& Entry : Files) { if (!Unchanged(Entry.Key)) { return; } }
			for (const auto& Entry : Files)
			{
				if (!Unchanged(Entry.Key) || !Test.TestTrue(TEXT("remove only the unchanged test package"),
					IFileManager::Get().Delete(*File(Entry.Key)))) { return; }
			}
			IFileManager::Get().DeleteDirectory(*FPaths::GetPath(File(Root / TEXT("Fixture"))), false, false);
		}

		bool Fresh(const FString& Package)
		{
			return Test.TestTrue(TEXT("fresh automation destination"), Package.StartsWith(Root + TEXT("/"))
				&& !FindPackage(nullptr, *Package) && !FPackageName::DoesPackageExist(Package));
		}

		bool Track(const FString& Package)
		{
			const FMD5Hash Hash = FMD5Hash::HashFile(*File(Package));
			if (!Test.TestTrue(TEXT("record saved package bytes"), Hash.IsValid())) { return false; }
			Files.Add(Package, Hash);
			return true;
		}

		bool DropAll(bool bRequireLoaded = true)
		{
			TArray<UPackage*> Packages;
			for (const auto& Entry : Files)
			{
				if (!Unchanged(Entry.Key)) { return false; }
				UPackage* Package = FindPackage(nullptr, *Entry.Key);
				if (!bRequireLoaded && !Package) { continue; }
				if (!Test.TestNotNull(TEXT("package is loaded before unload"), Package)) { return false; }
				Packages.Add(Package);
			}
			if (Packages.IsEmpty()) { return true; }
			UPackageTools::FUnloadPackageParams Options(Packages);
			Options.bResetTransBuffer = false;
			UPackageTools::UnloadPackages(Options);
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			for (const auto& Entry : Files)
			{
				if (FindObject<UObject>(nullptr, *ObjectPath(Entry.Key)))
				{
					Test.AddError(TEXT("Cannot claim a reload, asset stayed resident: ") + Entry.Key + TEXT(" ") + Options.OutErrorMessage.ToString());
					return false;
				}
			}
			return true;
		}

		bool Create(const FString& Package, const TCHAR* Kind, const FGuid& Version,
			const TSharedRef<FJsonObject>& Declaration, const TCHAR* ExpectedError = nullptr)
		{
			if (!ExpectedError && !Fresh(Package)) { return false; }
			TSharedRef<FJsonObject> Request = MakeShared<FJsonObject>();
			Request->SetStringField(TEXT("action"), TEXT("standaloneCreate"));
			Request->SetStringField(TEXT("asset"), Package);
			Request->SetStringField(TEXT("kind"), Kind);
			Request->SetStringField(TEXT("version"), Version.ToString());
			Request->SetObjectField(TEXT("declaration"), Declaration);
			TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
			FString Error;
			const bool bCreated = RunStandaloneAction(Request, Result, Error);
			if (ExpectedError)
			{
				return Test.TestTrue(TEXT("reject invalid creation and identify the cause: ") + Error,
					!bCreated && Error.Contains(ExpectedError) && !Result->GetBoolField(TEXT("saved")));
			}
			if (!bCreated) { Test.AddError(Error); return false; }
			return Track(Package)
				&& Test.TestTrue(TEXT("creation saved exactly the requested version"), Result->GetBoolField(TEXT("saved"))
					&& Result->GetStringField(TEXT("version")) == Version.ToString()
					&& !Result->GetStringField(TEXT("inputDigest")).IsEmpty());
		}

		bool Read(const FString& Package, const TCHAR* Kind, const FGuid& Version)
		{
			TSharedRef<FJsonObject> Request = MakeShared<FJsonObject>();
			Request->SetStringField(TEXT("action"), TEXT("standaloneRead"));
			Request->SetStringField(TEXT("asset"), Package);
			Request->SetStringField(TEXT("kind"), Kind);
			TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
			FString Error;
			if (!RunStandaloneAction(Request, Result, Error)) { Test.AddError(Error); return false; }
			return Test.TestTrue(TEXT("read preserves exposed version, clean state and disk bytes"),
				Result->GetStringField(TEXT("version")) == Version.ToString()
				&& Result->GetStringField(TEXT("usage")) == Kind && !Result->GetBoolField(TEXT("saved"))
				&& !Result->GetBoolField(TEXT("dirty")) && Files.FindChecked(Package) == FMD5Hash::HashFile(*File(Package)));
		}

		bool Consumer(const FString& Package, const FString& Emitter, const FString& Filename)
		{
			if (!Fresh(Package)) { return false; }
			const FString Text = FString::Printf(TEXT("System(Name=\"%s\",Root=\"Game\"){ %s }"),
				*Package.RightChop(6), *Emitter);
			FDocument Document;
			FDiagnosticSink Diagnostics;
			if (!GEditor || GEditor->IsTransactionActive() || GUndo) { Test.AddError(TEXT("Cannot isolate consumer history.")); return false; }
			FScopedTransaction Record(FText::FromString(TEXT("DreamFX isolated parent consumer")));
			const bool bBuilt = FParser::ParseText(Text, Filename, Document, Diagnostics)
				&& FGenerator::Generate(Document, FGenerateOptions(), Diagnostics).bSucceeded;
			Record.Cancel();
			if (!bBuilt)
			{
				Test.AddError(Diagnostics.FormatAll());
				return false;
			}
			return Track(Package);
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXStandaloneFunctionTest, "DreamFX.Native.Standalone.Function",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXStandaloneFunctionTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor::StandaloneTests;
	FFixture Fixture(*this);
	const FString Package = Fixture.Root / TEXT("NF_Subtract");
	const FGuid Version = FGuid::NewGuid();
	TSharedRef<FJsonObject> Declaration = MakeShared<FJsonObject>();
	Declaration->SetStringField(TEXT("operation"), TEXT("PrivateCall"));
	Declaration->SetStringField(TEXT("type"), TEXT("float"));
	if (!Fixture.Create(Package, TEXT("Function"), Version, Declaration, TEXT("Function requires"))
		|| !Fixture.Fresh(Package)) { return false; }

	Declaration->SetStringField(TEXT("operation"), TEXT("Subtract"));
	if (!Fixture.Create(Package, TEXT("Function"), Version, Declaration)
		|| !Fixture.DropAll()
		|| !Fixture.Create(Package, TEXT("Function"), Version, Declaration, TEXT("never replaces"))
		|| !Fixture.Read(Package, TEXT("Function"), Version)) { return false; }

	UNiagaraScript* Script = FindObject<UNiagaraScript>(nullptr, *ObjectPath(Package));
	if (!TestNotNull(TEXT("native function reloaded"), Script)) { return false; }
	TestTrue(TEXT("function usage and version survive"), Script->GetUsage() == ENiagaraScriptUsage::Function
		&& Script->GetExposedVersion().VersionGuid == Version);
	UNiagaraScriptSource* Source = Cast<UNiagaraScriptSource>(Script->GetSource(Version));
	if (!Source || !Source->NodeGraph) { AddError(TEXT("missing function graph")); return false; }
	UNiagaraNodeOp* Op = nullptr;
	UNiagaraNodeOutput* Output = nullptr;
	for (UEdGraphNode* Node : Source->NodeGraph->Nodes)
	{
		if (Node->IsA<UNiagaraNodeOp>()) { Op = CastChecked<UNiagaraNodeOp>(Node); }
		if (Node->IsA<UNiagaraNodeOutput>()) { Output = CastChecked<UNiagaraNodeOutput>(Node); }
	}
	if (!TestTrue(TEXT("two inputs, one op, one output"), Source->NodeGraph->Nodes.Num() == 4 && Op && Output))
	{
		return false;
	}
	TestEqual(TEXT("native op"), Op->OpName, FName(TEXT("Numeric::Subtract")));
	for (int32 Index = 0; Index < 2; ++Index)
	{
		const UEdGraphPin* Pin = Op->GetInputPin(Index);
		if (!TestTrue(TEXT("one wire per operand"), Pin && Pin->LinkedTo.Num() == 1)) { return false; }
		const UNiagaraNodeInput* Input = Cast<UNiagaraNodeInput>(Pin->LinkedTo[0]->GetOwningNode());
		TestTrue(TEXT("operand order and type"), Input && Input->Input.GetName() == FName(Index ? TEXT("B") : TEXT("A"))
			&& Input->Input.GetType() == FNiagaraTypeDefinition::GetFloatDef() && Input->IsRequired());
	}
	const UEdGraphPin* Result = Output->GetInputPin(0);
	TestTrue(TEXT("typed result is wired to the op"), Result && Result->LinkedTo.Num() == 1
		&& Result->LinkedTo[0] == Op->GetOutputPin(0) && Output->GetUsage() == ENiagaraScriptUsage::Function
		&& Output->Outputs.Num() == 1 && Output->Outputs[0].GetType() == FNiagaraTypeDefinition::GetFloatDef());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXStandaloneParentTest, "DreamFX.Native.Standalone.SharedParent",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXStandaloneParentTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor::StandaloneTests;
	FFixture Fixture(*this);
	const FString Base = Fixture.Root / TEXT("NE_Base");
	const FString Shared = Fixture.Root / TEXT("NE_Shared");
	const FString First = Fixture.Root / TEXT("NS_First");
	const FString Second = Fixture.Root / TEXT("NS_Second");
	const FGuid BaseVersion = FGuid::NewGuid();
	const FGuid SharedVersion = FGuid::NewGuid();

	TSharedRef<FJsonObject> BaseDecl = MakeShared<FJsonObject>();
	BaseDecl->SetStringField(TEXT("dfe"), TEXT("Emitter(Name=\"Base\",Root=\"Game\"){Settings={Enabled=false;}}"));
	if (!Fixture.Create(Base, TEXT("Emitter"), BaseVersion, BaseDecl, TEXT("Enabled"))
		|| !Fixture.Fresh(Base)) { return false; }
	BaseDecl->SetStringField(TEXT("dfe"), TEXT("Emitter(Name=\"Base\",Root=\"Game\"){"
		"Settings={LocalSpace=true; Determinism=true; RandomSeed=71;}"
		"ParticleSpawn={float Particles.SharedMarker=2.0;} SpriteRenderer Card {}}"));
	if (!Fixture.Create(Base, TEXT("Emitter"), BaseVersion, BaseDecl)) { return false; }
	UNiagaraEmitter* Original = FindObject<UNiagaraEmitter>(nullptr, *ObjectPath(Base));
	if (!TestNotNull(TEXT("created base"), Original)) { return false; }
	Original->GetLatestEmitterData()->RandomSeed = 72;
	Original->GetOutermost()->SetDirtyFlag(true);
	TSharedRef<FJsonObject> ChildDecl = MakeShared<FJsonObject>();
	ChildDecl->SetStringField(TEXT("dfe"), TEXT("Emitter(Name=\"Shared\",Root=\"Game\"){Settings={RandomSeed=81;}}"));
	ChildDecl->SetStringField(TEXT("parent"), ObjectPath(Base));
	ChildDecl->SetStringField(TEXT("parentVersion"), BaseVersion.ToString());
	if (!Fixture.Create(Base, TEXT("Emitter"), BaseVersion, BaseDecl, TEXT("never replaces"))
		|| !Fixture.Create(Shared, TEXT("Emitter"), SharedVersion, ChildDecl, TEXT("clean"))) { return false; }
	TestTrue(TEXT("refusal keeps the dirty parent and original disk bytes"), Original->GetOutermost()->IsDirty()
		&& Original->GetLatestEmitterData()->RandomSeed == 72
		&& FMD5Hash::HashFile(*File(Base)) == Fixture.Files.FindChecked(Base));
	Original->GetLatestEmitterData()->RandomSeed = 71;
	Original->GetOutermost()->SetDirtyFlag(false);

	const FIoHash ParentHash = Original->GetOutermost()->GetSavedHash();
	Original->GetOutermost()->SetSavedHash(FIoHash::Zero);
	const bool bStaleRefused = Fixture.Create(Shared, TEXT("Emitter"), SharedVersion, ChildDecl, TEXT("revision"));
	Original->GetOutermost()->SetSavedHash(ParentHash);
	if (!bStaleRefused || !Fixture.Fresh(Shared)) { return false; }
	ChildDecl->SetStringField(TEXT("parentVersion"), FGuid::NewGuid().ToString());
	if (!Fixture.Create(Shared, TEXT("Emitter"), SharedVersion, ChildDecl, TEXT("missing version"))
		|| !Fixture.Fresh(Shared)) { return false; }
	ChildDecl->SetStringField(TEXT("parentVersion"), BaseVersion.ToString());
	if (!Fixture.Create(Shared, TEXT("Emitter"), SharedVersion, ChildDecl)) { return false; }
	const FString Header = FString::Printf(TEXT("Emitter Sparks inherits \"%s\" version \"%s\" "),
		*ObjectPath(Shared), *SharedVersion.ToString());
	if (!Fixture.Consumer(First, Header + TEXT("{}"), TEXT("First.dfs"))
		|| !Fixture.Consumer(Second, Header + TEXT("{Settings={LocalSpace=false; RandomSeed=91;}}"), TEXT("Second.dfs"))
		|| !Fixture.DropAll()
		|| !Fixture.Read(Base, TEXT("Emitter"), BaseVersion)
		|| !Fixture.Read(Shared, TEXT("Emitter"), SharedVersion)) { return false; }

	UNiagaraEmitter* BaseObject = FindObject<UNiagaraEmitter>(nullptr, *ObjectPath(Base));
	UNiagaraEmitter* SharedObject = FindObject<UNiagaraEmitter>(nullptr, *ObjectPath(Shared));
	if (!TestNotNull(TEXT("base reloaded"), BaseObject) || !TestNotNull(TEXT("shared reloaded"), SharedObject))
	{
		return false;
	}
	const FVersionedNiagaraEmitterData* SharedData = SharedObject->GetEmitterData(SharedVersion);
	if (!TestNotNull(TEXT("shared emitter version"), SharedData)) { return false; }
	TestTrue(TEXT("shared retains pinned base, inherited settings and own override"),
		SharedData->GetParent().Emitter == BaseObject && SharedData->GetParent().Version == BaseVersion
		&& SharedData->bLocalSpace && SharedData->RandomSeed == 81 && BaseObject->GetLatestEmitterData()->RandomSeed == 71);
	TestTrue(TEXT("inherited renderer belongs to the new version"), SharedData->GetRenderers().Num() == 1
		&& SharedData->GetRenderers()[0] && SharedData->GetRenderers()[0]->OuterEmitterVersion == SharedVersion
		&& SharedData->GetRenderers()[0]->IsIn(SharedObject));
	for (const FString& Package : {First, Second})
	{
		UNiagaraSystem* System = LoadObject<UNiagaraSystem>(nullptr, *ObjectPath(Package));
		if (!TestTrue(TEXT("reload a single emitter consumer"), System && System->GetEmitterHandles().Num() == 1))
		{
			return false;
		}
		const FVersionedNiagaraEmitterData* Data = System->GetEmitterHandles()[0].GetEmitterData();
		if (!TestNotNull(TEXT("consumer emitter data"), Data)) { return false; }
		TestTrue(TEXT("exact shared native parent"), Data->GetParent().Emitter == SharedObject
			&& Data->GetParent().Version == SharedVersion);
		TestTrue(TEXT("overrides stay local to the second consumer"),
			Data->bLocalSpace == (Package == First) && Data->RandomSeed == (Package == First ? 81 : 91));
		const auto* Source = Cast<UNiagaraScriptSource>(Data->GraphSource);
		if (!Source || !Source->NodeGraph) { AddError(TEXT("missing consumer graph")); return false; }
		bool bHasMarker = false;
		for (const UEdGraphNode* Node : Source->NodeGraph->Nodes)
		{
			if (const auto* Assignment = Cast<UNiagaraNodeAssignment>(Node))
			{
				for (const FNiagaraVariable& Target : Assignment->GetAssignmentTargets())
				{
					bHasMarker |= Target.GetName() == FName(TEXT("Particles.SharedMarker"));
				}
			}
		}
		TestTrue(TEXT("both consumers retain the inherited stack"), bHasMarker);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXStandaloneSourceTest, "DreamFX.Native.Standalone.FromIsSourceOnly",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXStandaloneSourceTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor::StandaloneTests;
	FFixture Fixture(*this);
	const FString Package = Fixture.Root / TEXT("NE_Fragment");
	const FString Filename = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Automation")
		/ FPackageName::GetShortName(Fixture.Root) / TEXT("Fragment.dfe"));
	const FString Source = FString::Printf(TEXT("Emitter(Name=\"%s\",Root=\"Game\"){Settings={LocalSpace=true;}}"),
		*Package.RightChop(6));
	if (!Fixture.Fresh(Package)
		|| !TestTrue(TEXT("write unique fragment"), FFileHelper::SaveStringToFile(Source, *Filename,
			FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), FILEWRITE_NoReplaceExisting)))
	{
		return false;
	}
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(Filename));
	};
	const FString Consumer = Fixture.Root / TEXT("NS_Copy");
	if (!Fixture.Consumer(Consumer, TEXT("Emitter Copy from \"Fragment.dfe\" {}"), FPaths::ChangeExtension(Filename, TEXT("dfs"))))
	{
		return false;
	}
	UNiagaraSystem* System = FindObject<UNiagaraSystem>(nullptr, *ObjectPath(Consumer));
	if (!TestTrue(TEXT("source copy produced one emitter"), System && System->GetEmitterHandles().Num() == 1)) { return false; }
	const FVersionedNiagaraEmitterData* Data = System->GetEmitterHandles()[0].GetEmitterData();
	TestTrue(TEXT("copy preserves source setting without inheritance"), Data && Data->bLocalSpace && !Data->GetParent().Emitter);
	return Fixture.Fresh(Package);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXStandaloneGraphTest, "DreamFX.Native.Standalone.FunctionGraph",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXStandaloneGraphTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::StandaloneTests;
	FFixture Fixture(*this);
	const FString Package = Fixture.Root / TEXT("NF_Identity");
	const FGuid Version = FGuid::NewGuid();
	TSharedRef<FJsonObject> Document = MakeShared<FJsonObject>();
	FString Error;
	{
		TStrongObjectPtr<UNiagaraScript> Script(NewObject<UNiagaraScript>());
		Script->Usage = ENiagaraScriptUsage::Function;
		Script->CheckVersionDataAvailable();
		auto* Source = NewObject<UNiagaraScriptSource>(Script.Get());
		auto* Graph = NewObject<UNiagaraGraph>(Source);
		Source->NodeGraph = Graph;
		FGraphNodeCreator<UNiagaraNodeInput> InputCreator(*Graph);
		auto* Input = InputCreator.CreateNode();
		Input->Usage = ENiagaraInputNodeUsage::Parameter;
		Input->Input = FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Value"));
		Input->Input.AllocateData();
		InputCreator.Finalize();
		FGraphNodeCreator<UNiagaraNodeOutput> OutputCreator(*Graph);
		auto* Output = OutputCreator.CreateNode();
		Output->SetUsage(ENiagaraScriptUsage::Function);
		Output->Outputs.Add(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Result")));
		OutputCreator.Finalize();
		if (!TestTrue(TEXT("identity link"), Graph->GetSchema()->TryCreateConnection(Input->GetOutputPin(0),
			Output->GetInputPin(0)))) { return false; }
		Graph->NotifyGraphChanged();
		Script->SetLatestSource(Source);
		if (!ReadScriptGraph(*Script, TEXT("standalone"), Document, Error)) { AddError(Error); return false; }
	}
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	const auto Declaration = MakeShared<FJsonObject>();
	Declaration->SetObjectField(TEXT("scriptGraph"), Document);
	Document->SetStringField(TEXT("owner"), TEXT("emitter:Wrong"));
	if (!Fixture.Create(Package, TEXT("Function"), Version, Declaration, TEXT("standalone Function graph"))) { return false; }
	Document->SetStringField(TEXT("owner"), TEXT("standalone"));
	Declaration->SetStringField(TEXT("operation"), TEXT("Add"));
	if (!Fixture.Create(Package, TEXT("Function"), Version, Declaration, TEXT("operation"))) { return false; }
	Declaration->RemoveField(TEXT("operation"));
	if (!Fixture.Create(Package, TEXT("Function"), Version, Declaration)
		|| !Fixture.DropAll() || !Fixture.Read(Package, TEXT("Function"), Version)) { return false; }

	UNiagaraScript* Reloaded = FindObject<UNiagaraScript>(nullptr, *ObjectPath(Package));
	if (!TestNotNull(TEXT("restored function loaded"), Reloaded)) { return false; }
	const auto Actual = MakeShared<FJsonObject>();
	if (!ReadScriptGraph(*Reloaded, TEXT("standalone"), Actual, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("same semantic graph after saving and reloading"), Actual->GetStringField(TEXT("revision")),
		Document->GetStringField(TEXT("revision")));
	TestEqual(TEXT("exactly two nodes"), Actual->GetIntegerField(TEXT("nodeCount")), 2);
	TestEqual(TEXT("one wire"), Actual->GetIntegerField(TEXT("edgeCount")), 1);
	return true;
}

#endif
