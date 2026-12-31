#include "Native/DreamFXGraphsInternal.h"

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Generation/DreamFXPreviewHistory.h"
#include "Misc/PackageName.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraGraph.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemFactoryNew.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::DreamFX::Editor::ScratchGraphs
{
	static bool ValidName(const FString& Name)
	{
		return !Name.IsEmpty() && Name.Len() < NAME_SIZE && !Name.Equals(TEXT("None"), ESearchCase::IgnoreCase)
			&& FName::IsValidXName(Name, INVALID_OBJECTNAME_CHARACTERS);
	}

	static bool NewTarget(const FString& Path)
	{
		return Path.StartsWith(TEXT("/Game/"), ESearchCase::CaseSensitive)
			&& FPackageName::IsValidLongPackageName(Path) && ValidName(FPackageName::GetShortName(Path))
			&& !FindPackage(nullptr, *Path) && !FPackageName::DoesPackageExist(Path);
	}

	struct FDeclaration
	{
		FString Owner;
		FString Name;
		FString Identity;
		FObject Document;
		UNiagaraScript* Script = nullptr;
		FWriteContext Writer;
	};

	static bool Declare(UNiagaraSystem& System, TArray<FDeclaration>& Declarations, FString& Error)
	{
		// No view model is held across calls. The shell is always new and may have empty stacks.
		TMap<FString, UNiagaraScratchPadContainer*> Containers;
		for (const FDeclaration& Decl : Declarations)
		{
			if (Decl.Owner == TEXT("system") || Containers.Contains(Decl.Owner)) { continue; }
			const FString EmitterName = Decl.Owner.RightChop(8);
			TArray<FString> Errors;
			if (!FNiagaraAdapter::AddEmitter(&System, FName(*EmitterName), Errors))
			{
				Error = Decl.Owner + TEXT(": ") + FString::Join(Errors, TEXT(" / "));
				return false;
			}
			for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
			{
				if (Handle.GetName().ToString() != EmitterName) { continue; }
				FVersionedNiagaraEmitterData* Data = Handle.GetInstance().GetEmitterData();
				if (Data && Data->ScratchPads) { Containers.Add(Decl.Owner, Data->ScratchPads); }
			}
			if (!Containers.Contains(Decl.Owner))
			{
				Error = TEXT("Cannot create exact Scratch Pad owner ") + Decl.Owner;
				return false;
			}
		}
		for (FDeclaration& Decl : Declarations)
		{
			UNiagaraScratchPadContainer* Container = Containers.FindRef(Decl.Owner);
			UObject* Outer = Container ? static_cast<UObject*>(Container) : &System;
			if (FindObject<UObject>(Outer, *Decl.Name))
			{
				Error = TEXT("Private name already in use: ") + Decl.Identity;
				return false;
			}
			Decl.Script = NewObject<UNiagaraScript>(Outer, FName(*Decl.Name), RF_Transactional);
			if (Container) { Container->Scripts.Add(Decl.Script); }
			else { System.ScratchPadScripts.Add(Decl.Script); }
		}
		return true;
	}

	static bool Rebuild(TArray<FDeclaration>& Declarations, FString& Error)
	{
		TArray<FDeclaration*> Pending;
		for (FDeclaration& Decl : Declarations) { Pending.Add(&Decl); }
		TArray<FDeclaration*> Ready;
		while (Pending.Num())
		{
			const int32 Previous = Pending.Num();
			for (int32 I = Pending.Num() - 1; I >= 0; --I)
			{
				FDeclaration& Decl = *Pending[I];
				const TSharedPtr<FJsonObject>* Graph = nullptr;
				const FArray* Nodes = nullptr;
				if (!Decl.Document->TryGetObjectField(TEXT("graph"), Graph) || !(*Graph)->TryGetArrayField(TEXT("nodes"), Nodes))
				{
					Error = Decl.Identity + TEXT(" needs a full graph, not an outline.");
					return false;
				}
				bool bWaiting = false;
				for (const auto& Row : *Nodes)
				{
					const TSharedPtr<FJsonObject>* Props = nullptr;
					FString Ref;
					if (!Row || Row->Type != EJson::Object || !Row->AsObject()->TryGetObjectField(TEXT("properties"), Props)
						|| !(*Props)->TryGetStringField(TEXT("FunctionScript"), Ref) || !Ref.StartsWith(TEXT("private:"))) { continue; }
					FDeclaration* Peer = Declarations.FindByPredicate([&](const FDeclaration& Item) { return Item.Identity == Ref; });
					if (!Peer || (Decl.Owner != Peer->Owner && Peer->Owner != TEXT("system")))
					{
						Error = Decl.Identity + TEXT(" has a missing or out-of-scope reference to ") + Ref;
						return false;
					}
					if (!Ready.Contains(Peer)) { bWaiting = true; break; }
					Decl.Writer.Scripts.Add(Peer->Identity, Peer->Script);
					auto* Source = Cast<UNiagaraScriptSource>(Peer->Script->GetLatestSource());
					TMap<FGuid, FString> Bindings;
					BindingTokens(*Source->NodeGraph, Peer->Identity, Bindings);
					for (const auto& Pair : Bindings) { Decl.Writer.Tokens.Add(Pair.Value, Pair.Key); }
				}
				if (bWaiting) { continue; }
				if (!Decl.Writer.Populate(*Decl.Script, Decl.Document))
				{
					Error = Decl.Identity + TEXT(": ") + Decl.Writer.Error;
					return false;
				}
				Ready.Add(&Decl);
				Pending.RemoveAt(I);
			}
			if (Pending.Num() == Previous)
			{
				Error = TEXT("Cycle in private script references:");
				for (const auto* Item : Pending) { Error += TEXT(" ") + Item->Identity; }
				return false;
			}
		}
		for (FDeclaration* Item : Ready)
		{
			FDeclaration& Decl = *Item;
			if (!Decl.Writer.Check(*Decl.Script, Decl.Document))
			{
				Error = Decl.Identity + TEXT(": ") + Decl.Writer.Error;
				return false;
			}
		}
		return true;
	}

	bool RestoreGraphs(const FObject& Request, const FObject& Result, FString& Error)
	{
		Result->SetBoolField(TEXT("saved"), false);
		Result->SetStringField(TEXT("scope"), TEXT("scratchScriptsOnly"));
		const TSharedPtr<FJsonObject>* Catalog = nullptr;
		const FArray* Graphs = nullptr;
		const FArray* Gaps = nullptr;
		bool bSave = false;
		FString Target;
		if (!Request->TryGetObjectField(TEXT("catalog"), Catalog)
			|| !(*Catalog)->TryGetArrayField(TEXT("graphs"), Graphs) || Graphs->IsEmpty() || Graphs->Num() > 128
			|| !(*Catalog)->TryGetArrayField(TEXT("gaps"), Gaps) || Gaps->Num()
			|| (Request->HasField(TEXT("save")) && (!Request->HasTypedField<EJson::Boolean>(TEXT("save"))
				|| !Request->TryGetBoolField(TEXT("save"), bSave))))
		{
			Error = TEXT("Provide a complete graph catalog with 1-128 scripts, no catalog gaps and an optional Boolean save flag.");
			return false;
		}
		if (bSave && (!Request->TryGetStringField(TEXT("target"), Target) || !NewTarget(Target)))
		{
			Error = TEXT("Saving requires an unused /Game package path. Existing and unsaved targets are protected.");
			return false;
		}

		FDependencies Dependencies;
		TArray<FDeclaration> Declarations;
		TSet<FString> Identities;
		for (const FValue& Entry : *Graphs)
		{
			if (!Entry || Entry->Type != EJson::Object) { Error = TEXT("Invalid graph declaration."); return false; }
			const FObject Row = Entry->AsObject().ToSharedRef();
			FString Owner, Name;
			if (!Row->TryGetStringField(TEXT("owner"), Owner) || !Row->TryGetStringField(TEXT("name"), Name)
				|| !ValidName(Name) || (Owner != TEXT("system") && (!Owner.StartsWith(TEXT("emitter:"), ESearchCase::CaseSensitive)
					|| !ValidName(Owner.RightChop(8)))))
			{
				Error = TEXT("Invalid name or owner. Only system and emitter:<name> can be created.");
				return false;
			}
			const FString Identity = TEXT("private:") + Owner + TEXT("/") + Name;
			if (Identities.Contains(Identity.ToLower()))
			{
				Error = TEXT("Ambiguous private declaration ") + Identity;
				return false;
			}
			Identities.Add(Identity.ToLower());
			Declarations.Add({ Owner, Name, Identity, Row, nullptr, {} });
			Declarations.Last().Writer.Dependencies = bSave ? &Dependencies : nullptr;
		}

		// Compile in an isolated object first. Failed validation, unknown nodes and translation
		// errors leave no package, no registry entry and no new file at the requested destination.
		FPreviewHistory ShellHistory;
		if (!ShellHistory.Begin()) { Error = TEXT("Finish the active editor operation before creating a Scratch Pad container."); return false; }
		TStrongObjectPtr<UNiagaraSystem> System(NewObject<UNiagaraSystem>(GetTransientPackage(), NAME_None, RF_Transactional));
		UNiagaraSystemFactoryNew::InitializeSystem(System.Get(), true);
		if (!Declare(*System.Get(), Declarations, Error)) { return false; }
		// AddEmitter may have recorded the shell in UE's undo buffer. Release
		// that history before script compilation or assigning new script owners.
		if (!ShellHistory.Finish()) { Error = TEXT("Scratch Pad shell lost its isolated editor transaction."); return false; }
		if (!Rebuild(Declarations, Error)) { return false; }
		const bool bConsumer = (*Catalog)->HasField(TEXT("source"));
		if (bConsumer)
		{
			FString Source;
			if (!(*Catalog)->HasTypedField<EJson::String>(TEXT("source")) || !(*Catalog)->TryGetStringField(TEXT("source"), Source))
			{
				Error = TEXT("The consumer needs a DreamFXLang system source string.");
				return false;
			}
			FScriptTable Scripts;
			for (const auto& Decl : Declarations) { Scripts.Add(Decl.Identity, Decl.Script); }
			TStrongObjectPtr<UNiagaraSystem> Consumer;
			if (!BuildConsumer(Source, Scripts, Consumer, bSave ? &Dependencies : nullptr, Error)) { return false; }
			System.Reset(Consumer.Get());
			Result->SetStringField(TEXT("scope"), TEXT("consumerSystem"));
		}
		TArray<FString> Errors;
		FCompileStateInfo State;
		if (!FNiagaraAdapter::CompileAndWait(System.Get(), false, State, Errors) || State.bIsStale || State.bHasErrors)
		{
			Error = TEXT("Scratch Pad container compile failed: ") + State.StatusName + TEXT(" ") + FString::Join(Errors, TEXT(" / "));
			return false;
		}
		if (!ReadScratchGraphs(*System.Get(), Result, Error)) { return false; }
		const auto& Restored = Result->GetArrayField(TEXT("graphs"));
		if (Restored.Num() != Declarations.Num() || Result->GetArrayField(TEXT("gaps")).Num())
		{
			Error = TEXT("Scratch Pad owner catalog changed after compilation.");
			return false;
		}
		for (const auto& Entry : Restored)
		{
			const auto& Row = Entry->AsObject();
			const FString Owner = Row->GetStringField(TEXT("owner"));
			const FString Name = Row->GetStringField(TEXT("name"));
			const auto* Decl = Declarations.FindByPredicate([&](const FDeclaration& D) { return D.Owner == Owner && D.Name == Name; });
			if (!Decl || Row->GetArrayField(TEXT("gaps")).Num()
				|| !FJsonValue::CompareEqual(*Row->TryGetField(TEXT("graph")), *Decl->Document->TryGetField(TEXT("graph"))))
			{
				Error = TEXT("Semantic graph changed after system compile: ") + Owner + TEXT("/") + Name;
				return false;
			}
		}
		if (bConsumer && !ExportConsumer(*System.Get(), Result, Error)) { return false; }
		Result->SetStringField(TEXT("compileStatus"), State.StatusName);
		if (!bSave) { return true; }
		if (!Dependencies.Verify(Error)) { return false; }
		if (!NewTarget(Target)) { Error = TEXT("The target was claimed during graph compilation."); return false; }
		UPackage* Package = CreatePackage(*Target);
		const FString Asset = FPackageName::GetShortName(Target);
		if (!Package || !System->Rename(*Asset, Package, REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty))
		{
			Error = TEXT("Could not move the verified container into its new package.");
			return false;
		}
		System->ClearFlags(RF_Transient);
		System->SetFlags(RF_Public | RF_Standalone);
		if (bConsumer && !CheckReferences(*System.Get(), Error)) { return false; }
		Result->SetStringField(TEXT("asset"), System->GetPathName());
		FAssetRegistryModule::AssetCreated(System.Get());
		if (!Dependencies.Verify(Error)) { return false; }
		if (FPackageName::DoesPackageExist(Target) || !FNiagaraAdapter::SaveSystem(System.Get(), Errors))
		{
			Error = TEXT("Save failed. The new container remains in memory: ") + Target + TEXT(" ") + FString::Join(Errors, TEXT(" / "));
			return false;
		}
		Result->SetBoolField(TEXT("saved"), true);
		return true;
	}
}
