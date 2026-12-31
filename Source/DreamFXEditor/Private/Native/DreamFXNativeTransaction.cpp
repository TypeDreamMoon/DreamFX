#include "Native/DreamFXNativeTransaction.h"

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Editor.h"
#include "HAL/FileManager.h"
#include "Misc/ITransaction.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "ScopedTransaction.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Package.h"
#include "UObject/UObjectHash.h"

namespace UE::DreamFX::Editor::NativeScopes
{
	struct FPending
	{
		TWeakObjectPtr<UNiagaraSystem> System;
		FString Editor;
		FString Scope;
		FString Revision;
		FGuid Transaction;
	};

	static TMap<FString, FPending> Pending;

	static bool CheckEditor(const FSnapshot& Snapshot, FString& EditorIdentity, FString& Error)
	{
		if (!GEditor || IsRunningCommandlet() || GEditor->PlayWorld || GIsTransacting || GUndo
			|| !GEditor->CanTransact() || GEditor->IsTransactionActive())
		{
			Error = TEXT("Native writes require the idle interactive editor outside PIE and other transactions.");
			return false;
		}
		UNiagaraSystem* System = Snapshot.System;
		UPackage* Package = System->GetOutermost();
		if (Snapshot.bManaged || !Snapshot.Blocker.IsEmpty() || !Package->GetName().StartsWith(TEXT("/Game/"))
			|| Package->GetName().Contains(TEXT("/Decompiled/")) || !System->IsAsset() || !System->HasAnyFlags(RF_Transactional)
			|| !Package->IsFullyLoaded() || Package->HasAnyPackageFlags(PKG_Cooked | PKG_ContainsMap)
			|| Snapshot.FileDigest.IsEmpty() || !Snapshot.Filename.EndsWith(TEXT(".uasset"))
			|| !FPaths::IsUnderDirectory(FPaths::ConvertRelativePathToFull(Snapshot.Filename),
				FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir()))
			|| !FPaths::IsSamePath(Snapshot.Filename, FPackageName::LongPackageNameToFilename(
				Package->GetName(), FPackageName::GetAssetPackageExtension())))
		{
			Error = TEXT("Native edits require a fully loaded, unmanaged, transactional system already saved under /Game/.");
			return false;
		}
		if (IFileManager::Get().IsReadOnly(*Snapshot.Filename))
		{
			Error = TEXT("Package file is read-only. Check out the asset before editing.");
			return false;
		}
		TArray<UObject*> Objects;
		GetObjectsWithOuter(Package, Objects, EGetObjectsFlags::None);
		for (UObject* Other : Objects)
		{
			if (Other && Other != System && Other->HasAnyFlags(RF_Public | RF_Standalone) && !Other->HasAnyFlags(RF_Transient))
			{
				Error = TEXT("The package has another top-level object: ") + Other->GetPathName();
				return false;
			}
		}
		for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
		{
			if (!Handle.GetEmitterData() || Handle.GetEmitterData()->SimTarget != ENiagaraSimTarget::CPUSim)
			{
				Error = TEXT("Native writes currently require a CPU-only system.");
				return false;
			}
		}
		TArray<FString> Problems;
		if (!System->ShouldUseRapidIterationParameters() || System->HasOutstandingCompilationRequests()
			|| System->NeedsRequestCompile() || !FNiagaraAdapter::VerifyCompiledStateCurrent(System, Problems))
		{
			Error = TEXT("Open the system with rapid iteration enabled and wait for a current VM. ") + FString::Join(Problems, TEXT(", "));
			return false;
		}
		UAssetEditorSubsystem* Editors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
		if (!Editors) { Error = TEXT("Asset editor state unavailable."); return false; }
		EditorIdentity = FString::Printf(TEXT("%p"), static_cast<void*>(Editors->FindEditorForAsset(System, false)));
		return true;
	}

	bool CanTransact(const FSnapshot& Snapshot, FString& EditorIdentity, FString& Error)
	{
		if (Snapshot.bDirty || Snapshot.System->GetOutermost()->IsDirty())
		{
			Error = TEXT("Preserve the existing unsaved changes first. Only a transient review is available.");
			return false;
		}
		return CheckEditor(Snapshot, EditorIdentity, Error);
	}

	// Compare all recorded rows, removing only the bytes and display spelling of
	// this exact parameter. Its value is checked independently in every store.
	static FString OutsideLiteral(const FSnapshot& Snapshot, const FEntry& Entry, const TArray<UNiagaraScript*>& Scripts)
	{
		FString Text = Snapshot.Context;
		const FString Parameter = Entry.Parameter.ToString();
		for (const FEntry& Row : Snapshot.Entries)
		{
			if (Row.Path == Entry.Path)
			{
				Text += Row.Path + Row.Parameter.ToString();
				continue;
			}
			if (Row.Kind != TEXT("stack") || !Scripts.Contains(Row.StackScript))
			{
				Text += Compact(Row.Detail);
				continue;
			}
			const FObject Stack = MakeShared<FJsonObject>();
			FJsonObject::Duplicate(TSharedPtr<const FJsonObject>(Row.Detail), TSharedPtr<FJsonObject>(Stack));
			for (const TSharedPtr<FJsonValue>& Value : Stack->GetArrayField(TEXT("rapidIteration")))
			{
				const TSharedPtr<FJsonObject>& Item = Value->AsObject();
				if (Item->GetStringField(TEXT("parameter")) != Parameter) { continue; }
				Item->RemoveField(TEXT("bytes"));
				Item->RemoveField(TEXT("value"));
			}
			Text += Compact(Stack);
		}
		return Digest(Text);
	}

	bool Apply(const FSnapshot& Snapshot, const FEntry& Entry, const TArray<UNiagaraScript*>& Scripts,
		const FVector3f& Before, const FVector3f& After, const FString& EditorIdentity, const FObject& Result, FString& Error)
	{
		FString EditorNow;
		if (!CanTransact(Snapshot, EditorNow, Error)) { return false; }
		if (EditorNow != EditorIdentity) { Error = TEXT("The asset editor changed. Preview again."); return false; }
		UNiagaraSystem* System = Snapshot.System;
		UPackage* Package = System->GetOutermost();
		const FNiagaraVariable Variable(FNiagaraTypeDefinition::GetVec3Def(), Entry.Parameter);
		auto Matches = [&](const UNiagaraScript* Script, const FVector3f& Value)
		{
			const uint8* Data = Script->RapidIterationParameters.GetParameterData(Variable);
			return Data && FMemory::Memcmp(Data, &Value, sizeof(Value)) == 0;
		};
		for (const UNiagaraScript* Script : Scripts)
		{
			if (!Script->HasAnyFlags(RF_Transactional) || !Script->IsIn(System) || !Matches(Script, Before))
			{
				Error = TEXT("Rapid iteration store changed or cannot participate in Undo.");
				return false;
			}
		}
		const FString Unselected = OutsideLiteral(Snapshot, Entry, Scripts);
		FSnapshot Changed;
		FGuid TransactionId;
		{
			FScopedTransaction Transaction(TEXT("DreamFXNativeGravity"),
				NSLOCTEXT("DreamFX", "NativeGravity", "Edit Niagara Gravity"), System);
			if (!Transaction.IsOutstanding() || !GUndo)
			{
				Transaction.Cancel();
				Error = TEXT("Cannot begin a standalone Undo transaction.");
				return false;
			}
			TransactionId = GUndo->GetContext().TransactionId;
			TArray<UNiagaraScript*> Written;
			bool bOK = TransactionId.IsValid();
			for (UNiagaraScript* Script : Scripts)
			{
				if (!bOK || !Matches(Script, Before) || !Script->Modify()) { bOK = false; break; }
				Written.Add(Script);
				bOK = Script->RapidIterationParameters.SetParameterData(reinterpret_cast<const uint8*>(&After), Variable, false);
			}
			Changed.Capture(*System);
			bOK &= Changed.bDirty && !Changed.bManaged && Changed.Blocker.IsEmpty() && OutsideLiteral(Changed, Entry, Scripts) == Unselected;
			for (UNiagaraScript* Script : Scripts) { bOK &= Matches(Script, After); }
			if (!bOK)
			{
				// Cancel drops transaction records. It does not restore bytes. Restore only
				// values we still own and never undo the previous editor operation.
				for (UNiagaraScript* Script : Written)
				{
					if (Matches(Script, After))
					{
						Script->RapidIterationParameters.SetParameterData(reinterpret_cast<const uint8*>(&Before), Variable, false);
					}
				}
				Transaction.Cancel();
				FSnapshot Restored;
				Restored.Capture(*System);
				bool bRecovered = OutsideLiteral(Restored, Entry, Scripts) == Unselected && !Restored.bManaged;
				for (UNiagaraScript* Script : Scripts) { bRecovered &= Matches(Script, Before); }
				if (bRecovered) { Package->SetDirtyFlag(Snapshot.bDirty); }
				Result->SetBoolField(TEXT("dirty"), Package->IsDirty());
				Result->SetBoolField(TEXT("rolledBack"), bRecovered);
				Error = bRecovered ? TEXT("Edit failed verification and was rolled back.") :
					TEXT("Unexpected concurrent changes. Inspect the unsaved system before continuing.");
				return false;
			}
		}
		const FString Revision = Changed.Revision(Entry.Path);
		FPending& Record = Pending.FindOrAdd(System->GetPathName());
		Record.System = System;
		Record.Editor = EditorNow;
		Record.Scope = Entry.Path;
		Record.Revision = Revision;
		Record.Transaction = TransactionId;
		Result->SetStringField(TEXT("transactionId"), TransactionId.ToString());
		Result->SetStringField(TEXT("revision"), Revision);
		Result->SetBoolField(TEXT("dirty"), Package->IsDirty());
		Result->SetBoolField(TEXT("pendingSave"), true);
		return true;
	}
}
