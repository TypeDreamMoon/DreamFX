#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS
#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Decompiler/DreamFXDecompiler.h"
#include "Diff/DreamFXAssetFacts.h"
#include "DreamFXParser.h"
#include "DreamFXSupportTestPackages.h"
#include "Editor.h"
#include "ScopedTransaction.h"
#include "Generation/DreamFXGenerator.h"
#include "Generation/DreamFXProvenance.h"
#include "UObject/MetaData.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "NiagaraEffectType.h"
#include "NiagaraSystem.h"
#include "PackageTools.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::DreamFX::Editor::EffectTypeTest
{
	struct FCase
	{
		const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		SupportTests::FCreatedPackages Owned;

		explicit FCase(FAutomationTestBase& Test) : Owned(Test, TEXT("/Game/DreamFXAutomation/")) {}

		FString Name(const FString& Stem) const { return TEXT("DreamFXAutomation/") + Stem + TEXT("_") + Id; }
		FString Package(const FString& Stem) const { return TEXT("/Game/") + Name(Stem); }
		FString Filename(const FString& Stem) const
		{
			return FPackageName::LongPackageNameToFilename(Package(Stem), FPackageName::GetAssetPackageExtension());
		}

		UNiagaraEffectType* Type()
		{
			const FString File = Filename(TEXT("NET_Test"));
			if (IFileManager::Get().FileExists(*File)) { return nullptr; }
			UPackage* Pkg = CreatePackage(*Package(TEXT("NET_Test")));
			UNiagaraEffectType* TypeAsset = NewObject<UNiagaraEffectType>(Pkg, *FPackageName::GetShortName(Pkg),
				RF_Public | RF_Standalone | RF_Transactional);
			FSavePackageArgs Args;
			Args.TopLevelFlags = RF_Public | RF_Standalone;
			return UPackage::SavePackage(Pkg, TypeAsset, *File, Args) && Owned.Record(Pkg->GetName()) ? TypeAsset : nullptr;
		}

		static FString Text(const FString& Settings)
		{
			return TEXT("System(Name=\"Example\", Root=\"Game\") { ") + Settings
				+ TEXT(" Emitter Motes { ParticleSpawn = { float Particles.Lifetime = 2.0; } SpriteRenderer R {} } }");
		}

		UNiagaraSystem* Build(FAutomationTestBase& Test, const FString& Source, const FString& Stem, bool bSave = false, bool bResave = false)
		{
			FDiagnosticSink Sink;
			FDocument Doc;
			if (!FParser::ParseText(Source, TEXT("EffectTypeTest.dfs"), Doc, Sink))
			{
				Test.AddError(Sink.FormatAll());
				TArray<FString> Lines;
				Source.ParseIntoArrayLines(Lines, false);
				for (const auto& Issue : Sink.GetDiagnostics())
				{
					if (Lines.IsValidIndex(Issue.Location.Line - 1))
					{
						Test.AddInfo(FString::Printf(TEXT("S01 export line %d: %s"), Issue.Location.Line, *Lines[Issue.Location.Line - 1]));
					}
				}
				return nullptr;
			}
			Doc.Name = Name(Stem);
			Doc.Root = TEXT("Game");
			FGenerateOptions Options;
			Options.bSave = bSave;
			Options.bForce = true;
			if (bSave)
			{
				if (bResave ? !Owned.Unchanged(Package(Stem)) : IFileManager::Get().FileExists(*Filename(Stem)))
				{
					Test.AddError(TEXT("Test destination occupied or changed."));
					return nullptr;
				}
			}
			const FGenerateResult Built = FGenerator::Generate(Doc, Options, Sink);
			if (!Built.bSucceeded) { Test.AddError(Sink.FormatAll()); return nullptr; }
			if (bSave && !Owned.Record(Package(Stem), bResave)) { return nullptr; }
			return Built.System;
		}

		FString Export(FAutomationTestBase& Test, UNiagaraSystem* System)
		{
			FDiagnosticSink Sink;
			const FDecompileResult Result = FDecompiler::Decompile(System, TEXT("Game"), Sink);
			if (!Result.bSucceeded) { Test.AddError(Sink.FormatAll()); }
			Test.TestEqual(TEXT("No unexplained gaps"), Result.UnsupportedFeatures.Num(), 0);
			return Result.Source;
		}
	};

	FString EffectFact(UNiagaraSystem* System)
	{
		TArray<FString> Facts;
		DescribeSystemFacts(System, Facts);
		for (const FString& Fact : Facts)
		{
			if (Fact.Contains(TEXT("EffectType"))) { return Fact; }
		}
		return FString();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXEffectTypeRoundTrip, "DreamFX.Native.Settings.EffectTypeRoundTrip",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXEffectTypeRoundTrip::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::EffectTypeTest;
	FCase Fixture(*this);
	TStrongObjectPtr<UNiagaraEffectType> Type(Fixture.Type());
	if (!TestNotNull(TEXT("saved Effect Type"), Type.Get())) { return false; }
	if (!GEditor || GEditor->IsTransactionActive() || GUndo) { AddError(TEXT("Cannot isolate the source's undo record.")); return false; }
	FScopedTransaction SourceRecord(FText::FromString(TEXT("DreamFX isolated source build")));
	TStrongObjectPtr<UNiagaraSystem> Original(Fixture.Build(*this, FCase::Text(TEXT("")), TEXT("NS_Source")));
	SourceRecord.Cancel();
	if (!TestNotNull(TEXT("source"), Original.Get())) { return false; }
	TestFalse(TEXT("default omits EffectType"), Fixture.Export(*this, Original.Get()).Contains(TEXT("EffectType =")));
	Original->SetEffectType(Type.Get());
	const FString Path = Type->GetPathName();
	const FString File = Fixture.Filename(TEXT("NS_Source"));
	if (IFileManager::Get().FileExists(*File)) { return false; }
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	if (!TestTrue(TEXT("save original"), UPackage::SavePackage(Original->GetOutermost(), Original.Get(), *File, Args))) { return false; }
	TArray<uint8> Before;
	if (!FFileHelper::LoadFileToArray(Before, *File)) { return false; }
	if (!Fixture.Owned.Record(Fixture.Package(TEXT("NS_Source")))) { return false; }
	const bool bDirty = Original->GetOutermost()->IsDirty();
	FString Json;
	TArray<FString> Errors;
	TestTrue(TEXT("native properties readable"), FNiagaraAdapter::GetSystemProperties(Original.Get(), Json, Errors));
	const FString Source = Fixture.Export(*this, Original.Get());
	const FString Fact = EffectFact(Original.Get());
	AddInfo(FString::Printf(TEXT("S01 raw=%s external=%d exported=%d fact=%s bytes=%d dirty=%d"), *Path,
		Json.Contains(Path), Source.Contains(Path), *Fact, FTCHARToUTF8(*Source).Length(), bDirty));
	TestTrue(TEXT("export names the exact reference"), Source.Contains(TEXT("EffectType = \"") + Path + TEXT("\";")));
	TestFalse(TEXT("renderer merge identity is engine-owned"), Source.Contains(TEXT("MergeId =")));
	TestFalse(TEXT("renderer parent version is engine-owned"), Source.Contains(TEXT("OuterEmitterVersion =")));
	TestEqual(TEXT("second source export"), Fixture.Export(*this, Original.Get()), Source);

	const FString Target = TEXT("NS_Cold");
	if (!GEditor || GEditor->IsTransactionActive() || GUndo) { AddError(TEXT("Cannot isolate the mirror's undo record.")); return false; }
	FScopedTransaction MirrorRecord(FText::FromString(TEXT("DreamFX isolated mirror build")));
	UNiagaraSystem* Mirror = Fixture.Build(*this, Source, Target, true);
	MirrorRecord.Cancel();
	if (!TestNotNull(TEXT("cold target"), Mirror)) { return false; }
	TestTrue(TEXT("new target resolves the reference"), Mirror->GetEffectType() == Type.Get());
	const FString ObjectPath = Mirror->GetPathName();
	TWeakObjectPtr<UNiagaraSystem> OldMirror(Mirror);
	if (!Fixture.Owned.Unload({Fixture.Package(Target)}) || !TestFalse(TEXT("old object was unloaded"), OldMirror.IsValid())) { return false; }
	TStrongObjectPtr<UNiagaraSystem> Reloaded(LoadObject<UNiagaraSystem>(nullptr, *ObjectPath));
	if (!TestNotNull(TEXT("reload from disk"), Reloaded.Get())) { return false; }
	TestTrue(TEXT("reference survived reload"), Reloaded->GetEffectType() == Type.Get());
	TestEqual(TEXT("native fact survives"), EffectFact(Reloaded.Get()), Fact);
	const FString Again = Fixture.Export(*this, Reloaded.Get());
	TestTrue(TEXT("re-export names the same reference"), Again.Contains(Path));
	TestEqual(TEXT("repeatable mirror export"), Fixture.Export(*this, Reloaded.Get()), Again);
	TStrongObjectPtr<UNiagaraSystem> Omitted(Fixture.Build(*this, FCase::Text(TEXT("")), TEXT("NS_Omitted")));
	if (!TestNotNull(TEXT("missing-field control"), Omitted.Get())) { return false; }
	TestTrue(TEXT("independent facts identify omitted effect type"), Fact.Contains(TEXT("NET_Test_")) && Fact != EffectFact(Omitted.Get()));
	TArray<uint8> After;
	TestTrue(TEXT("original bytes unchanged"), FFileHelper::LoadFileToArray(After, *File) && Before == After);
	TestEqual(TEXT("original dirty state unchanged"), Original->GetOutermost()->IsDirty(), bDirty);
	// The reloaded system still owns an import of NET_Test. Release its loader and
	// the remaining strong references before removing the saved fixtures.
	Reloaded.Reset();
	Original.Reset();
	Type.Reset();
	return Fixture.Owned.Unload({Fixture.Package(Target), Fixture.Package(TEXT("NS_Source")), Fixture.Package(TEXT("NET_Test"))});
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXEffectTypeInvalid, "DreamFX.Native.Settings.EffectTypeInvalid",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXEffectTypeOmission,
	"DreamFX.Native.Settings.EffectTypeOmission",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXEffectTypeOmission::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::EffectTypeTest;
	FCase Fixture(*this);
	TStrongObjectPtr<UNiagaraEffectType> Type(Fixture.Type());
	if (!TestNotNull(TEXT("saved Effect Type"), Type.Get())) { return false; }

	const FString Seed = FCase::Text(FString::Printf(TEXT("Settings = { EffectType = \"%s\"; }"), *Type->GetPathName()));
	const FString Stem = TEXT("NS_MissingType");
	const FString File = Fixture.Filename(Stem);
	UNiagaraSystem* Original = Fixture.Build(*this, Seed, Stem, true);
	if (!Original || !TestTrue(TEXT("seed has the chosen type"), Original->GetEffectType() == Type.Get())) { return false; }
	TArray<uint8> Before, After;
	if (!TestTrue(TEXT("seed package readable"), FFileHelper::LoadFileToArray(Before, *File))) { return false; }

	auto Rebuild = [&](const FString& Body, FDiagnosticSink& Sink)
	{
		FDocument Doc;
		if (!FParser::ParseText(FCase::Text(Body), TEXT("EffectTypeTest.dfs"), Doc, Sink)) { return FGenerateResult(); }
		Doc.Name = Fixture.Name(Stem);
		FGenerateOptions Options;
		Options.bForce = Options.bSave = true;
		return FGenerator::Generate(Doc, Options, Sink);
	};
	// Reuse exactly the same disk target. A cold mirror cannot prove that an in-place reset was reviewed.
	AddExpectedError(TEXT("build safety: '.*NS_MissingType_"), EAutomationExpectedErrorFlags::Contains, 0);
	AddExpectedError(TEXT("lost \\| system EffectType"), EAutomationExpectedErrorFlags::Contains, 1);
	FDiagnosticSink Sink;
	TestFalse(TEXT("omitting an active reference cannot authorize its removal"), Rebuild(FString(), Sink).bSucceeded);
	TestTrue(TEXT("loss review required"), Sink.FormatAll().Contains(TEXT("DFX8018")));
	if (!TestTrue(TEXT("refusal preserves original bytes including stamp"),
		FFileHelper::LoadFileToArray(After, *File) && Before == After)) { return false; }

	Sink.Reset();
	const FGenerateResult Cleared = Rebuild(TEXT("Settings = { EffectType = None; }"), Sink);
	if (!Cleared.bSucceeded || !Cleared.System) { AddError(Sink.FormatAll()); return false; }
	if (!Fixture.Owned.Record(Fixture.Package(Stem), true)) { return false; }
	TestNull(TEXT("explicitly approved None clears in place"), Cleared.System->GetEffectType());
	TestTrue(TEXT("explicit change saved"), FFileHelper::LoadFileToArray(After, *File) && Before != After);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXExistingPackageFailure,
	"DreamFX.Native.Settings.LiveBuildRollback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FDreamFXExistingPackageFailure::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::EffectTypeTest;
	FCase Fixture(*this);
	const FString Stem = TEXT("NS_LiveRollback");
	UNiagaraSystem* System = Fixture.Build(*this, FCase::Text(TEXT("")), Stem, true);
	if (!System) { return false; }
	const FString ObjectPath = System->GetPathName();
	const FString File = Fixture.Filename(Stem);
	const int32 Seed = System->GetRandomSeed();
	FProvenanceStamp Baseline;
	TArray<uint8> Before, After;
	if (!TestTrue(TEXT("original stamp"), FProvenance::Read(System, Baseline))
		|| !TestTrue(TEXT("original bytes"), FFileHelper::LoadFileToArray(Before, *File))) { return false; }

	FDocument Doc;
	FDiagnosticSink Sink;
	if (!FParser::ParseText(FCase::Text(TEXT("Settings = { RandomSeed = 77813; }")), TEXT("EffectTypeTest.dfs"), Doc, Sink))
	{
		AddError(Sink.FormatAll());
		return false;
	}
	Doc.Name = Fixture.Name(Stem);
	FGenerateOptions Options;
	Options.bSave = Options.bForce = true;
	UPackage* Package = System->GetOutermost();
	Package->GetMetaData().SetValue(System, TEXT("Artist.Note"), TEXT("unsaved"));
	Package->SetDirtyFlag(true);
	if (!TestTrue(TEXT("dirty fixture"), Package->IsDirty())
		|| !TestTrue(TEXT("live edit recorded"), FString(Package->GetMetaData().GetValue(System, TEXT("Artist.Note"))) == TEXT("unsaved"))
		|| !TestTrue(TEXT("live object addressable"), FindObject<UNiagaraSystem>(nullptr, *ObjectPath) == System)) { return false; }
	TestFalse(TEXT("a force build cannot discard a dirty package"), FGenerator::Generate(Doc, Options, Sink).bSucceeded);
	if (!TestTrue(TEXT("same package preserved"), FindObject<UNiagaraSystem>(nullptr, *ObjectPath) == System)
		|| !TestTrue(TEXT("prior dirty flag retained"), Package->IsDirty())
		|| !TestTrue(TEXT("live edit preserved"), FString(Package->GetMetaData().GetValue(System, TEXT("Artist.Note"))) == TEXT("unsaved")))
	{
		AddInfo(Sink.FormatAll());
		return false;
	}
	TestTrue(TEXT("dirty target refusal"), Sink.FormatAll().Contains(TEXT("DFX5030")));
	TestEqual(TEXT("no mutation before rejection"), System->GetRandomSeed(), Seed);
	Package->GetMetaData().RemoveValue(System, TEXT("Artist.Note"));
	Package->SetDirtyFlag(false);

	// An explicit GPU build on a CPU-only system fails after applying the plan.
	Sink.Reset();
	Options.bStrictGpu = true;
	const FGenerateResult Refused = FGenerator::Generate(Doc, Options, Sink);
	TestFalse(TEXT("strict compile failed"), Refused.bSucceeded);
	TestNull(TEXT("no stale pointer to discarded object"), Refused.System);
	TestTrue(TEXT("failed after compile"), Sink.FormatAll().Contains(TEXT("DFX6005")));
	System = FindObject<UNiagaraSystem>(nullptr, *ObjectPath);
	if (!TestNotNull(TEXT("original reloaded"), System)) { return false; }
	TestFalse(TEXT("save all cannot persist the rejected plan"), System->GetOutermost()->IsDirty());
	TestEqual(TEXT("original seed"), System->GetRandomSeed(), Seed);
	TestTrue(TEXT("original stamp restored"), FProvenance::IsUpToDate(System, Baseline.SourceHash));
	TestTrue(TEXT("disk unchanged"), FFileHelper::LoadFileToArray(After, *File) && Before == After);
	Sink.Reset();
	Options.bStrictGpu = false;
	const FGenerateResult Recovered = FGenerator::Generate(Doc, Options, Sink);
	if (!Recovered.bSucceeded || !Recovered.System) { AddError(Sink.FormatAll()); return false; }
	if (!Fixture.Owned.Record(Fixture.Package(Stem), true)) { return false; }
	TestEqual(TEXT("corrected request saved"), Recovered.System->GetRandomSeed(), 77813);
	return true;
}

bool FDreamFXEffectTypeInvalid::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::EffectTypeTest;
	FCase Fixture(*this);
	TStrongObjectPtr<UNiagaraEffectType> Type(Fixture.Type());
	if (!TestNotNull(TEXT("saved Effect Type"), Type.Get())) { return false; }
	const FString UsingType = FCase::Text(FString::Printf(TEXT("Settings = { EffectType = \"%s\"; }"), *Type->GetPathName()));
	TStrongObjectPtr<UNiagaraSystem> Original(Fixture.Build(*this, UsingType, TEXT("NS_Change"), true));
	if (!TestNotNull(TEXT("valid seed"), Original.Get())) { return false; }
	TestTrue(TEXT("valid reference first"), Original->GetEffectType() == Type.Get());
	const FString File = Fixture.Filename(TEXT("NS_Change"));
	TArray<uint8> Before;
	if (!FFileHelper::LoadFileToArray(Before, *File)) { return false; }
	const bool bDirty = Original->GetOutermost()->IsDirty();
	const TArray<FString> Invalid = { TEXT("\"/Game/DreamFXAutomation/NoSuch_") + Fixture.Id + TEXT("\""),
		TEXT("\"/NoMount_") + Fixture.Id + TEXT("/NoAsset\""), TEXT("\"/Engine/EngineMaterials/DefaultMaterial.DefaultMaterial\""),
		TEXT("\"") + Type->GetPathName() + TEXT(":SubObject\""), TEXT("true"), TEXT("\"\"") };
	for (const FString& Value : Invalid)
	{
		FDocument Doc;
		FDiagnosticSink Sink;
		const FString Bad = FCase::Text(TEXT("Settings = { EffectType = ") + Value + TEXT("; }"));
		if (!FParser::ParseText(Bad, TEXT("EffectTypeTest.dfs"), Doc, Sink))
		{
			AddError(Sink.FormatAll()); return false;
		}
		Doc.Name = Fixture.Name(TEXT("NS_Change"));
		FGenerateOptions Options;
		Options.bForce = true;
		const FGenerateResult Failed = FGenerator::Generate(Doc, Options, Sink);
		TestFalse(TEXT("invalid reference refused"), Failed.bSucceeded);
		TestTrue(TEXT("field named in diagnostic"), Sink.FormatAll().Contains(TEXT("EffectType")));
		TestNull(TEXT("before acquiring a mutable target"), Failed.System);
		TestTrue(TEXT("previous reference intact"), Original->GetEffectType() == Type.Get());
		TestEqual(TEXT("no dirtying"), Original->GetOutermost()->IsDirty(), bDirty);
		TArray<uint8> After;
		TestTrue(TEXT("no package or stamp change"), FFileHelper::LoadFileToArray(After, *File) && Before == After);
	}
	UNiagaraSystem* Cleared = Fixture.Build(*this, FCase::Text(TEXT("Settings = { EffectType = None; }")), TEXT("NS_Change"), true, true);
	if (!TestNotNull(TEXT("explicit None allowed"), Cleared)) { return false; }
	TestNull(TEXT("None clears old reference"), Cleared->GetEffectType());
	TestFalse(TEXT("default omitted after clearing"), Fixture.Export(*this, Cleared).Contains(TEXT("EffectType =")));
	return true;
}
#endif
