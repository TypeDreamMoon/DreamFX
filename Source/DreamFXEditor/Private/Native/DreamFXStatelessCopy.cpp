#include "Native/DreamFXStatelessCreate.h"

#include "Dom/JsonObject.h"

#if DREAMFX_STATELESS_CREATE
#include "Diff/DreamFXAssetFacts.h"
#include "Diff/DreamFXBuildSafetyGate.h"
#include "Diff/DreamFXLossReview.h"
#include "DreamFXTypes.h"
#include "Materials/MaterialInterface.h"
#include "Misc/EngineVersion.h"
#include "Misc/PackageName.h"
#include "Native/DreamFXPackageRevision.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectHash.h"
#include "UObject/UnrealType.h"
#endif

namespace UE::DreamFX::Editor::Stateless
{
#if DREAMFX_STATELESS_CREATE
	// These keys do not designate a managed source. A review is valid only for a known
	// sample with the same loaded facts, on-disk segments, destination and complete recipe.
	static constexpr const TCHAR* RecipeKey = TEXT("DreamFX.Stateless.RecipeV1");
	static constexpr const TCHAR* BaselineKey = TEXT("DreamFX.Stateless.BaselineV1");

	static FString PrintObject(const TSharedRef<FJsonObject>& Object)
	{
		FString Text;
		auto Writer = TJsonWriterFactory<>::Create(&Text);
		return FJsonSerializer::Serialize(Object, Writer) ? Text : FString();
	}

	// Sort keys at both levels. Array order is semantic: range maxima cannot precede minima.
	static FString PrintSpec(const TSharedRef<FJsonObject>& Spec)
	{
		auto Sorted = MakeShared<FJsonObject>();
		TArray<FString> Keys;
		for (const auto& Entry : Spec->Values) { Keys.Emplace(FStringView(Entry.Key)); }
		Keys.Sort();
		for (const FString& Key : Keys)
		{
			const TSharedPtr<FJsonObject>* Field = nullptr;
			if (Spec->TryGetObjectField(Key, Field))
			{
				auto Entry = MakeShared<FJsonObject>();
				TArray<FString> Names;
				for (const auto& Member : (*Field)->Values) { Names.Emplace(FStringView(Member.Key)); }
				Names.Sort();
				for (const FString& Name : Names) { Entry->SetField(Name, (*Field)->TryGetField(Name)); }
				Sorted->SetObjectField(Key, Entry);
			}
			else { Sorted->SetField(Key, Spec->TryGetField(Key)); }
		}
		return PrintObject(Sorted);
	}

	static bool ReadBaseline(UNiagaraSystem& System, const FString& Recipe, FString& Baseline, FString& Error)
	{
		const auto& Handles = System.GetEmitterHandles();
		const int32 Index = Handles.Num() == 2 && Handles[0].GetEmitterMode() == ENiagaraEmitterMode::Stateless ? 0 : 1;
		if (Handles.Num() != 2 || Handles[Index].GetName() != TEXT("Sparks")
			|| Handles[Index].GetEmitterMode() != ENiagaraEmitterMode::Stateless
			|| Handles[1 - Index].GetName() != TEXT("Core") || !Handles[1 - Index].GetEmitterData()
			|| !Handles[0].GetIsEnabled() || !Handles[1].GetIsEnabled() || !System.GetSystemSpawnScript())
		{
			Error = TEXT("DFX8017: Expected the two original mixed sample handles.");
			return false;
		}
		const auto* SystemSource = Cast<UNiagaraScriptSource>(System.GetSystemSpawnScript()->GetLatestSource());
		const auto* CoreSource = Cast<UNiagaraScriptSource>(Handles[1 - Index].GetEmitterData()->GraphSource);
		if (!SystemSource || !SystemSource->NodeGraph || !CoreSource || !CoreSource->NodeGraph)
		{
			Error = TEXT("DFX8017: The sample no longer has its standard Niagara graphs.");
			return false;
		}
		TArray<FString> Template;
		if (!ReadTemplate(Template))
		{
			Error = TEXT("DFX8017: Unrecognized native template or plugin module.");
			return false;
		}
		const auto Inspection = MakeShared<FJsonObject>();
		DescribeSystem(System, Inspection);
		const auto Sparks = Inspection->GetArrayField(TEXT("emitters"))[Index]->AsObject();
		if (!Sparks->GetArrayField(TEXT("gaps")).IsEmpty() || Sparks->GetArrayField(TEXT("SpawnInfos")).Num() != 2
			|| Sparks->GetArrayField(TEXT("Modules")).IsEmpty() || Sparks->GetArrayField(TEXT("RendererProperties")).Num() != 1)
		{
			Error = TEXT("DFX8017: Lightweight sample has missing or unrecognized native state.");
			return false;
		}

		// Compare independent standard-system facts as well as the lightweight state. The editor
		// can discard a cached VM on reload, so compiled products aren't a source revision.
		TArray<FString> Facts;
		DescribeSystemFacts(&System, Facts);
		Facts.RemoveAll([](const FString& Fact) { return Fact.StartsWith(TEXT("compiled ")); });
		Facts.Add(TEXT("system graph ") + SystemSource->NodeGraph->GetChangeID().ToString());
		Facts.Add(TEXT("Core graph ") + CoreSource->NodeGraph->GetChangeID().ToString());
		Facts.Add(TEXT("engine ") + FEngineVersion::Current().ToString());
		Facts.Add(TEXT("recipe ") + Recipe);
		Facts.Add(TEXT("template ") + FString::Join(Template, TEXT(",")));
		const FString Native = PrintObject(Inspection);
		if (Native.IsEmpty()) { Error = TEXT("DFX8017: Failed to read the lightweight emitter."); return false; }
		Facts.Add(TEXT("native ") + Native);
		Baseline = FBuildSafetyGate::HashFacts(Facts);
		return true;
	}

	bool StampSample(UNiagaraSystem& System, const TSharedRef<FJsonObject>& Spec, FString& Error)
	{
		const FString Recipe = PrintSpec(Spec);
		FString Baseline;
		if (Recipe.IsEmpty() || !ReadBaseline(System, Recipe, Baseline, Error)) { return false; }
		FMetaData& Meta = System.GetOutermost()->GetMetaData();
		Meta.SetValue(&System, RecipeKey, *Recipe);
		Meta.SetValue(&System, BaselineKey, *Baseline);
		return true;
	}

	// The mixed sample has external standard-stack modules and sprite materials.
	// Include their saved revisions without changing the persisted recipe format.
	bool SampleDependencies(UNiagaraSystem& System, FString& Revision, FString& Error)
	{
		TArray<UObject*> Inner;
		GetObjectsWithOuter(&System, Inner);
		TSet<const UPackage*> Packages;
		for (const UObject* Object : Inner)
		{
			const UObject* Dependency = nullptr;
			if (const auto* Call = Cast<UNiagaraNodeFunctionCall>(Object)) { Dependency = Call->FunctionScript.Get(); }
			else if (const auto* Sprite = Cast<UNiagaraSpriteRendererProperties>(Object)) { Dependency = Sprite->Material.Get(); }
			if (Dependency && !Dependency->IsIn(&System)) { Packages.Add(Dependency->GetOutermost()); }
		}
		if (Packages.IsEmpty())
		{
			Error = TEXT("DFX8017: No saved module or sprite material dependencies found for the mixed sample.");
			return false;
		}
		TArray<FString> Revisions;
		for (const UPackage* Dependency : Packages)
		{
			if (Dependency->IsDirty())
			{
				Error = TEXT("DFX8017: Unsaved sample dependency: ") + Dependency->GetName();
				return false;
			}
			FString Why;
			if (!HasCurrentSavedPackage(Dependency, Why)) { Error = TEXT("DFX8017: ") + Why; return false; }
			Revisions.Add(Dependency->GetName() + TEXT("@") + LexToString(Dependency->GetSavedHash()));
		}
		Revisions.Sort();
		Revision = FString::Join(Revisions, TEXT("\n"));
		return true;
	}

	static bool SourceRevision(UNiagaraSystem& Source, const FString& Recipe, FString& Revision, FString& Error)
	{
		UPackage* Package = Source.GetOutermost();
		const FString Name = Package->GetName();
		if (Package->IsDirty() || !Name.StartsWith(TEXT("/Game/DreamFXStateless/NS_"))
			|| Package->GetMetaData().GetValue(&Source, RecipeKey) != Recipe || Recipe.IsEmpty())
		{
			Error = TEXT("DFX8017: Copy requires a clean, saved sample with its original recipe.");
			return false;
		}
		FString Baseline;
		FString Why, Dependencies;
		if (!HasCurrentSavedPackage(Package, Why)) { Error = TEXT("DFX8017: ") + Why; return false; }
		if (!ReadBaseline(Source, Recipe, Baseline, Error) || !SampleDependencies(Source, Dependencies, Error)) { return false; }
		if (Package->GetMetaData().GetValue(&Source, BaselineKey) != Baseline || Package->IsDirty())
		{
			Error = TEXT("DFX8017: Native sample state has changed. Inspect it in Niagara before authoring a new sample.");
			return false;
		}
		TArray<FLossReview::FFile> Files;
		if (!FLossReview::ReadPackage(FPackageName::LongPackageNameToFilename(Name, FPackageName::GetAssetPackageExtension()), Files))
		{
			Error = TEXT("DFX8017: Source package segments could not be read.");
			return false;
		}
		FString Fingerprint = Source.GetPathName() + TEXT("\n") + Baseline + TEXT("\n") + Dependencies;
		for (const FLossReview::FFile& File : Files) { Fingerprint += TEXT("\n") + File.Extension + TEXT(" ") + File.Sha1; }
		Revision = HashSourceText(Fingerprint);
		return true;
	}
#endif

	bool CopySample(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, bool bSave, FString& Error)
	{
		Result->SetBoolField(TEXT("saved"), false);
#if DREAMFX_STATELESS_CREATE
		FString Target;
		Request->TryGetStringField(TEXT("target"), Target);
		if (!TargetAvailable(Target, Error)) { return false; }
		TStrongObjectPtr<UNiagaraSystem> Source(ResolveSystem(Request, Error));
		if (!Source) { return false; }
		const FString Recipe = Source->GetOutermost()->GetMetaData().GetValue(Source.Get(), RecipeKey);
		FString Revision;
		if (!SourceRevision(*Source.Get(), Recipe, Revision, Error)) { return false; }
		TSharedPtr<FJsonObject> Before;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Recipe), Before) || !Before)
		{
			Error = TEXT("DFX8017: Source recipe cannot be decoded.");
			return false;
		}
		const TSharedPtr<FJsonObject>* Proposed = nullptr;
		if (Request->HasField(TEXT("spec")) && !Request->TryGetObjectField(TEXT("spec"), Proposed))
		{
			Error = TEXT("DFX8017: A change must supply the entire spark spec.");
			return false;
		}
		const auto Next = Proposed ? Proposed->ToSharedRef() : Before.ToSharedRef();
		const FString Review = HashSourceText(Revision + TEXT("\n") + Target + TEXT("\n") + PrintSpec(Next));
		FString Supplied;
		if (bSave && (!Request->TryGetStringField(TEXT("review"), Supplied) || Supplied != Review))
		{
			Error = TEXT("DFX8017: Missing or stale previewCopy review. Preview the exact new request first.");
			return false;
		}

		const auto Candidate = MakeShared<FJsonObject>();
		Candidate->SetStringField(TEXT("target"), Target);
		Candidate->SetObjectField(TEXT("spec"), Next);
		auto Unchanged = [&]()
		{
			FString Current;
			if (!SourceRevision(*Source.Get(), Recipe, Current, Error)) { return false; }
			if (Revision == Current) { return true; }
			Error = TEXT("DFX8017: Source changed during compilation. Review again.");
			return false;
		};
		if (!Create(Candidate, Result, bSave, Unchanged, Error)) { return false; }
		TArray<TSharedPtr<FJsonValue>> Changes;
		for (const auto& Entry : Before->Values)
		{
			const auto NewValue = Next->TryGetField(Entry.Key);
			if (!NewValue || FJsonValue::CompareEqual(*Entry.Value, *NewValue)) { continue; }
			auto Change = MakeShared<FJsonObject>();
			Change->SetStringField(TEXT("field"), FString(FStringView(Entry.Key)));
			Change->SetField(TEXT("before"), Entry.Value);
			Change->SetField(TEXT("after"), NewValue);
			Changes.Add(MakeShared<FJsonValueObject>(Change));
		}
		Result->SetArrayField(TEXT("changes"), Changes);
		Result->SetStringField(TEXT("sourceRevision"), Revision);
		Result->SetStringField(TEXT("target"), Target);
		Result->SetObjectField(TEXT("spec"), Next);
		if (!bSave) { Result->SetStringField(TEXT("review"), Review); }
		return true;
#else
		Error = TEXT("DFX8017: Copy requires the supported UE 5.8 Niagara backend.");
		return false;
#endif
	}
}
