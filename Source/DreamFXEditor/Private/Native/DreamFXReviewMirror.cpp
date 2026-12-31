#include "Native/DreamFXReviewMirror.h"

#include "Diff/DreamFXAssetFacts.h"
#include "DreamFXModule.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Native/DreamFXGraphs.h"
#include "Native/DreamFXPackageRevision.h"
#include "Native/DreamFXReviewMirrorStore.h"
#include "NiagaraDataInterface.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraParameterStore.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"
#include "SourceFiles/DreamFXPaths.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::ReviewMirror
{
	namespace
	{
		bool IsManaged(const UNiagaraSystem& System)
		{
			// Also protect incomplete and legacy stamps whose source can no longer be resolved.
			if (const auto* Metadata = FMetaData::GetMapForObject(&System))
			{
				for (const auto& Pair : *Metadata)
				{
					if (Pair.Key.ToString().StartsWith(TEXT("DreamFX."))) { return true; }
				}
			}
			return FDreamFXPaths::IsDecompiledNamespaceAsset(System.GetOutermost()->GetName());
		}

		using FRows = TArray<TSharedPtr<FJsonValue>>;

		// Asset comparison deliberately normalizes duplicate module suffixes and object values.
		// A review of the same asset needs both, with the value attached to its exact stack.
		void AppendParameters(const FNiagaraParameterStore& Store, const FString& Owner,
			const UNiagaraScript* Script, FRows& Parameters, FRows& Gaps)
		{
			TArray<const FNiagaraVariableWithOffset*> Variables;
			for (const FNiagaraVariableWithOffset& Variable : Store.ReadParameterVariables())
			{
				Variables.Add(&Variable);
			}
			if (Variables.IsEmpty()) { return; }
			Variables.Sort([](const FNiagaraVariableWithOffset& A, const FNiagaraVariableWithOffset& B)
			{
				if (A.GetName() != B.GetName()) { return A.GetName().LexicalLess(B.GetName()); }
				return A.GetType().GetName() < B.GetType().GetName();
			});

			const TSharedRef<FJsonObject> Group = MakeShared<FJsonObject>();
			Group->SetStringField(TEXT("owner"), Owner);
			Group->SetStringField(TEXT("store"), Script ? TEXT("rapidIteration") : TEXT("user"));
			FString Scope = Owner;
			if (Script)
			{
				const FString Usage = StaticEnum<ENiagaraScriptUsage>()->GetNameStringByValue(int64(Script->GetUsage()));
				const FString Id = Script->GetUsageId().ToString(EGuidFormats::Digits);
				Group->SetStringField(TEXT("usage"), Usage);
				Group->SetStringField(TEXT("usageId"), Id);
				Scope += TEXT("/") + Usage + TEXT("/") + Id;
			}

			FRows Values;
			const TArray<uint8>& Data = Store.GetParameterDataArray();
			for (const FNiagaraVariableWithOffset* Variable : Variables)
			{
				const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
				const FString Name = Variable->GetName().ToString();
				Row->SetStringField(TEXT("name"), Name);
				Row->SetStringField(TEXT("type"), Variable->GetType().GetName());
				auto Gap = [&](const TCHAR* Reason)
				{
					Row->SetStringField(TEXT("gap"), Reason);
					Gaps.Add(MakeShared<FJsonValueString>(Scope + TEXT("/") + Name + TEXT(": ") + Reason));
				};
				const int32 Offset = Variable->Offset;
				if (Variable->IsDataInterface() || Variable->IsUObject())
				{
					const bool bInterface = Variable->IsDataInterface();
					if (bInterface ? !Store.GetDataInterfaces().IsValidIndex(Offset) : !Store.GetUObjects().IsValidIndex(Offset))
					{
						Gap(TEXT("Object slot missing."));
					}
					else
					{
						const UObject* Value = bInterface ? static_cast<UObject*>(Store.GetDataInterface(Offset))
							: Store.GetUObject(Offset).Get();
						if (!Value) { Row->SetField(TEXT("object"), MakeShared<FJsonValueNull>()); }
						else if (Value->IsAsset() && !Value->HasAnyFlags(RF_Transient))
						{
							Row->SetStringField(TEXT("object"), Value->GetPathName());
						}
						else { Gap(TEXT("Private or transient object has no stable asset reference.")); }
					}
				}
				else
				{
					const int32 Size = Variable->GetSizeInBytes();
					if (Size <= 0 || Offset < 0 || Offset > Data.Num() - Size)
					{
						Gap(TEXT("Parameter bytes missing."));
					}
					else
					{
						Row->SetStringField(TEXT("bytes"), BytesToHex(Data.GetData() + Offset, Size));
						if (Variable->GetType() == FNiagaraTypeDefinition::GetFloatDef() && Size == sizeof(float))
						{
							float Value;
							FMemory::Memcpy(&Value, Data.GetData() + Offset, sizeof(Value));
							if (FMath::IsFinite(Value)) { Row->SetNumberField(TEXT("value"), Value); }
						}
					}
				}
				Values.Add(MakeShared<FJsonValueObject>(Row));
			}
			Group->SetArrayField(TEXT("values"), Values);
			Parameters.Add(MakeShared<FJsonValueObject>(Group));
		}

		void GatherGaps(const FJsonObject& Object, const FString& Owner, FRows& Gaps)
		{
			const FRows* Reasons = nullptr;
			if (Object.TryGetArrayField(TEXT("gaps"), Reasons))
			{
				for (const TSharedPtr<FJsonValue>& Gap : *Reasons)
				{
					Gaps.Add(MakeShared<FJsonValueString>(Owner + TEXT(": ") + Gap->AsString()));
				}
			}
		}

		// Never publish local absolute paths that survive reflection or are embedded in scripts.
		// Reject instead of rewriting user code or silently obscuring an input value.
		bool HasLocalPath(const FString& Text)
		{
			if (Text.Contains(TEXT("/Users/")) || Text.Contains(TEXT("/home/"))
				|| Text.Contains(TEXT("/tmp/")) || Text.Contains(TEXT("/mnt/"))
				|| Text.Contains(TEXT("/Engine/Transient.")) || Text.Contains(TEXT("\\\\\\\\")))
			{
				return true;
			}
			for (int32 Index = 1; Index + 1 < Text.Len(); ++Index)
			{
				if (Text[Index] == ':' && FChar::IsAlpha(Text[Index - 1])
					&& (Text[Index + 1] == '/' || Text[Index + 1] == '\\')
					&& (Index == 1 || !FChar::IsAlnum(Text[Index - 2]))) { return true; }
			}
			return false;
		}
	}

	bool BuildSnapshot(UNiagaraSystem& System, const TSharedRef<FJsonObject>& Result, FString& Text, FString& Error)
	{
		Text.Reset();
		Error.Reset();
		if (!IsInGameThread()) { Error = TEXT("Review requires the game thread."); return false; }
		if (IsManaged(System))
		{
			Error = TEXT("Managed and decompiled assets use the existing source review workflow.");
			return false;
		}
		UPackage* Package = System.GetOutermost();
		if (Package->IsDirty())
		{
			Error = TEXT("Save native changes before exporting a review.");
			return false;
		}
		const TSharedRef<FJsonObject> Snapshot = MakeShared<FJsonObject>();
		Snapshot->SetStringField(TEXT("format"), TEXT("DreamFXReview/1"));
		Snapshot->SetStringField(TEXT("asset"), System.GetPathName());
		Snapshot->SetBoolField(TEXT("reviewOnly"), true);
		FRows Gaps, Facts, Stacks;

		TArray<FString> Descriptions;
		DescribeSystemFacts(&System, Descriptions);
		Descriptions.Sort([](const FString& A, const FString& B) { return A.Compare(B, ESearchCase::CaseSensitive) < 0; });
		for (const FString& Fact : Descriptions)
		{
			// Derived VM facts depend on the compile cache. Never compile as a side effect of review.
			if (!Fact.StartsWith(TEXT("compiled "))) { Facts.Add(MakeShared<FJsonValueString>(Fact)); }
		}
		Snapshot->SetArrayField(TEXT("facts"), Facts);
		auto AddStack = [&](const FString& Owner, const UNiagaraScriptSourceBase* Base, bool bEnabled, bool bStandard)
		{
			const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("owner"), Owner);
			Row->SetBoolField(TEXT("enabled"), bEnabled);
			if (const UNiagaraScriptSource* Source = Cast<UNiagaraScriptSource>(Base); Source && Source->NodeGraph)
			{
				if (!SerializeGraph(*Source->NodeGraph, Row, Error)) { return false; }
				GatherGaps(*Row, Owner, Gaps);
			}
			else
			{
				Gaps.Add(MakeShared<FJsonValueString>(Owner + (bStandard
					? TEXT(": no readable stack graph.") : TEXT(": lightweight emitter has no standard stack. Inspect in Niagara."))));
			}
			Stacks.Add(MakeShared<FJsonValueObject>(Row));
			return true;
		};

		const UNiagaraScript* Spawn = System.GetSystemSpawnScript();
		const UNiagaraScript* Update = System.GetSystemUpdateScript();
		FRows Parameters;
		AppendParameters(System.GetExposedParameters(), TEXT("system"), nullptr, Parameters, Gaps);
		if (Spawn) { AppendParameters(Spawn->RapidIterationParameters, TEXT("system"), Spawn, Parameters, Gaps); }
		if (Update) { AppendParameters(Update->RapidIterationParameters, TEXT("system"), Update, Parameters, Gaps); }
		const UNiagaraScriptSourceBase* SpawnSource = Spawn ? Spawn->GetLatestSource() : nullptr;
		const UNiagaraScriptSourceBase* UpdateSource = Update ? Update->GetLatestSource() : nullptr;
		if (!AddStack(TEXT("system"), SpawnSource, true, true)) { return false; }
		if (UpdateSource != SpawnSource && !AddStack(TEXT("system:update"), UpdateSource, true, true)) { return false; }
		for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
		{
			const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
			const FString Owner = TEXT("emitter:") + Handle.GetName().ToString();
			if (Data)
			{
				TArray<UNiagaraScript*> Scripts;
				Data->GetScripts(Scripts, /*bCompilableOnly=*/false, /*bEnabledOnly=*/false);
				for (const UNiagaraScript* Script : Scripts)
				{
					if (Script) { AppendParameters(Script->RapidIterationParameters, Owner, Script, Parameters, Gaps); }
				}
			}
			if (!AddStack(Owner, Data ? Data->GraphSource.Get() : nullptr,
				Handle.GetIsEnabled(), Handle.GetEmitterMode() == ENiagaraEmitterMode::Standard)) { return false; }
		}
		Snapshot->SetArrayField(TEXT("parameters"), Parameters);
		Snapshot->SetArrayField(TEXT("stacks"), Stacks);

		const TSharedRef<FJsonObject> Scratch = MakeShared<FJsonObject>();
		if (!ReadScratchGraphs(System, Scratch, Error)) { return false; }
		GatherGaps(*Scratch, TEXT("scratch"), Gaps);
		for (const TSharedPtr<FJsonValue>& Value : Scratch->GetArrayField(TEXT("graphs")))
		{
			const TSharedPtr<FJsonObject>& Row = Value->AsObject();
			GatherGaps(*Row, Row->GetStringField(TEXT("owner")) + TEXT("/") + Row->GetStringField(TEXT("name")), Gaps);
		}
		Snapshot->SetObjectField(TEXT("scratch"), Scratch);
		Snapshot->SetArrayField(TEXT("gaps"), Gaps);
		if (Package->IsDirty() || !FJsonSerializer::Serialize(Snapshot, TJsonWriterFactory<>::Create(&Text)))
		{
			Error = TEXT("Review could not produce a clean snapshot.");
			return false;
		}
		if (HasLocalPath(Text))
		{
			Error = TEXT("Review contains a local path or transient reference. Inspect the asset before sharing.");
			Text.Reset();
			return false;
		}
		Text.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
		if (!Text.EndsWith(TEXT("\n"))) { Text += TEXT("\n"); }
		Result->SetArrayField(TEXT("gaps"), Gaps);
		return true;
	}

	bool Export(UNiagaraSystem& System, const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		const FString Package = System.GetOutermost()->GetName();
		if (!IsPackage(Package) || !System.GetPathName().Equals(FDreamFXPaths::ToObjectPath(Package), ESearchCase::CaseSensitive)
			|| !System.IsAsset() || !FPackageName::DoesPackageExist(Package))
		{
			Error = TEXT("Expected a saved, top-level Niagara system matching its package name.");
			return false;
		}
		FString Text;
		// BuildSnapshot is also used for in-memory inspection. Only publication
		// requires a verified baseline for the saved package.
		if (!HasCurrentSavedPackage(System.GetOutermost(), Error)
			|| !BuildSnapshot(System, Result, Text, Error)) { return false; }
		const FStore Store{FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / TEXT("DreamFXReview"))};
		const FString Previous = PreviousPackage(Package);
		if (!Previous.IsEmpty())
		{
			Result->SetStringField(TEXT("previousPackage"), Previous);
			UE_LOG(LogDreamFX, Display, TEXT("Review move %s -> %s. Inspect previous review for manual retirement."),
				*Previous, *Package);
		}
		if (!HasCurrentSavedPackage(System.GetOutermost(), Error)
			|| !Store.Publish(Package, Text, Result, Error, !Previous.IsEmpty())) { return false; }
		AcknowledgeMove(Package);
		return true;
	}
}

namespace UE::DreamFX::Editor
{
	bool RunMirrorAction(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		Error.Reset();
		Result->SetStringField(TEXT("status"), TEXT("refused"));
		if (!IsInGameThread()) { Error = TEXT("Review requires the game thread."); return false; }
		FString Action;
		if (Request->HasField(TEXT("action")) && (!Request->TryGetStringField(TEXT("action"), Action)
			|| !Action.Equals(TEXT("reviewMirror"), ESearchCase::IgnoreCase)))
		{
			Error = TEXT("Expected the reviewMirror action.");
			return false;
		}
		bool bApply = false;
		if (Request->HasField(TEXT("nativeApply")) && (!Request->HasTypedField<EJson::Boolean>(TEXT("nativeApply"))
			|| !Request->TryGetBoolField(TEXT("nativeApply"), bApply) || !bApply))
		{
			Error = TEXT("Review export requires explicit write consent.");
			return false;
		}
		for (const auto& Pair : Request->Values)
		{
			if (Pair.Key != TEXT("action") && Pair.Key != TEXT("asset") && Pair.Key != TEXT("requestId")
				&& Pair.Key != TEXT("protocol") && Pair.Key != TEXT("nativeApply"))
			{
				Error = TEXT("Unknown review field: ") + FString(Pair.Key);
				return false;
			}
		}
		FString Asset;
		if (!Request->HasTypedField<EJson::String>(TEXT("asset")) || !Request->TryGetStringField(TEXT("asset"), Asset))
		{
			Error = TEXT("Review requires one asset.");
			return false;
		}
		const FString Package = FPackageName::ObjectPathToPackageName(Asset);
		if (!ReviewMirror::IsPackage(Package) || (Asset != Package && Asset != FDreamFXPaths::ToObjectPath(Package))
			|| !FPackageName::DoesPackageExist(Package))
		{
			Error = TEXT("Use an existing long package name or matching top-level object path.");
			return false;
		}
		const FString Object = FDreamFXPaths::ToObjectPath(Package);
		UNiagaraSystem* System = LoadObject<UNiagaraSystem>(nullptr, *Object, nullptr, LOAD_NoWarn | LOAD_NoRedirects);
		if (!System || !System->GetPathName().Equals(Object, ESearchCase::CaseSensitive))
		{
			Error = TEXT("Missing Niagara system, redirect or non-canonical asset path.");
			return false;
		}
		return ReviewMirror::Export(*System, Result, Error);
	}
}
