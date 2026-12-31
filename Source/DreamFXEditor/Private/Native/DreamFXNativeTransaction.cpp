#include "Native/DreamFXNativeTransaction.h"

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Diff/DreamFXLossReview.h"
#include "Editor.h"
#include "HAL/FileManager.h"
#include "Misc/ITransaction.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Native/DreamFXPackageRevision.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "ScopedTransaction.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Package.h"
#include "Compat/DreamFXObjectTraversal.h"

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
		if (!Snapshot.DiskBlocker.IsEmpty()) { Error = Snapshot.DiskBlocker; return false; }
		if (!HasCurrentSavedPackage(Package, Error)) { return false; }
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
		GetObjectsWithOuter(Package, Objects, ObjectTraversal::Direct);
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
			// Editor checks and BeginTransaction can dispatch callbacks. Compare
			// again before the first Modify, while we still own no changes.
			FSnapshot Ready;
			Ready.Capture(*System);
			if (Ready.Stamp != Snapshot.Stamp)
			{
				Transaction.Cancel();
				Result->SetBoolField(TEXT("dirty"), Package->IsDirty());
				Error = TEXT("The package changed while starting the transaction. Inspect unsaved changes.");
				return false;
			}
			TArray<UNiagaraScript*> Written;
			bool bOK = TransactionId.IsValid();
			for (UNiagaraScript* Script : Scripts)
			{
				if (!bOK || !Matches(Script, Before) || !Script->Modify()) { bOK = false; break; }
				Written.Add(Script);
				bOK = Script->RapidIterationParameters.SetParameterData(reinterpret_cast<const uint8*>(&After), Variable, false);
			}
			Changed.Capture(*System);
			bOK &= Changed.bDirty && !Changed.bManaged && Changed.Blocker.IsEmpty() && Changed.DiskBlocker.IsEmpty()
				&& OutsideLiteral(Changed, Entry, Scripts) == Unselected;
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

	bool SaveSelected(const FObject& Request, const FObject& Result, const FSnapshot& Snapshot,
		const FEntry& Entry, FString& Error)
	{
		const FString Asset = Snapshot.System->GetPathName();
		const FPending* Record = Pending.Find(Asset);
		Result->SetBoolField(TEXT("saved"), false);
		Result->SetBoolField(TEXT("pendingSave"), Record && Snapshot.bDirty && Record->System.Get() == Snapshot.System);
		const TArray<TSharedPtr<FJsonValue>>* Selected = nullptr;
		if (!Request->TryGetArrayField(TEXT("selected"), Selected) || !Selected || Selected->Num() != 1
			|| !(*Selected)[0].IsValid() || (*Selected)[0]->Type != EJson::String || (*Selected)[0]->AsString() != Asset)
		{
			Error = TEXT("Select exactly this one asset object path for saveSelected.");
			return false;
		}
		FString Revision, Editor;
		if (!Record || Record->System.Get() != Snapshot.System || Record->Scope != Entry.Path || !Snapshot.bDirty
			|| !Request->TryGetStringField(TEXT("revision"), Revision) || Revision != Record->Revision
			|| Revision != Snapshot.Revision(Entry.Path) || !Entry.Script || Snapshot.bManaged)
		{
			Error = TEXT("No matching pending native transaction at ") + Entry.Path + TEXT(". Inspect unsaved changes.");
			return false;
		}
		if (!CheckEditor(Snapshot, Editor, Error)) { return false; }
		if (Editor != Record->Editor) { Error = TEXT("The asset editor changed since apply."); return false; }

		// Reuse the verified archive format, never the lossy-rebuild authorization
		// path. The domain and transaction ID distinguish this recovery record.
		FLossReview Backup;
		Backup.AssetPath = Snapshot.System->GetOutermost()->GetName();
		Backup.PackageFile = FPaths::ConvertRelativePathToFull(Snapshot.Filename);
		const FTCHARToUTF8 Key(*(TEXT("DreamFX.NativeGravity.v1|") + Record->Transaction.ToString() + Revision));
		Backup.LossId = FSHA1::HashBuffer(Key.Get(), Key.Length()).ToString();
		Backup.Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("DreamFX/BuildSafety")
			/ Backup.LossId.Left(16) / FGuid::NewGuid().ToString(EGuidFormats::Digits));
		Result->SetStringField(TEXT("recoveryDirectory"), Backup.Directory);
		if (!FLossReview::ReadPackage(Backup.PackageFile, Backup.Files))
		{
			Error = TEXT("Cannot fingerprint the package before save.");
			return false;
		}
		FString DigestNow;
		for (const FLossReview::FFile& File : Backup.Files) { DigestNow += File.Extension + File.Sha1; }
		if (DigestNow != Snapshot.FileDigest || !IFileManager::Get().MakeDirectory(*Backup.Directory, true) || !Backup.Backup())
		{
			Error = TEXT("Disk content changed or the package backup failed. Original not saved.");
			return false;
		}
		Result->SetStringField(TEXT("backupManifest"), Backup.Directory / TEXT("manifest.json"));
		if (!CheckEditor(Snapshot, Editor, Error) || Editor != Record->Editor)
		{
			if (Error.IsEmpty()) { Error = TEXT("The asset editor changed during backup."); }
			return false;
		}
		// This must be the last observation after all editor preflight calls.
		FSnapshot BeforeSave;
		BeforeSave.Capture(*Snapshot.System);
		if (BeforeSave.Revision(Entry.Path) != Record->Revision)
		{
			Result->SetBoolField(TEXT("dirty"), BeforeSave.bDirty);
			Error = TEXT("The package changed during backup. Inspect unsaved changes.");
			return false;
		}
		TArray<FString> Issues;
		if (!FNiagaraAdapter::SaveSystem(Snapshot.System, Issues))
		{
			// Never reload the package from disk over the user's in-memory value.
			Snapshot.System->GetOutermost()->SetDirtyFlag(true);
			Result->SetBoolField(TEXT("dirty"), true);
			TArray<FLossReview::FFile> Current;
			const bool bUnchanged = FLossReview::ReadPackage(Backup.PackageFile, Current) && Current == Backup.Files;
			Result->SetBoolField(TEXT("manualRecovery"), !bUnchanged);
			Error = TEXT("Save failed. Inspect the unsaved system and verified backup. ") + FString::Join(Issues, TEXT(", "));
			return false;
		}
		Pending.Remove(Asset);
		Result->SetBoolField(TEXT("pendingSave"), false);
		Result->SetBoolField(TEXT("saved"), true);
		const bool bRecorded = Backup.RecordSave();
		FSnapshot Saved;
		Saved.Capture(*Snapshot.System);
		Result->SetBoolField(TEXT("dirty"), Saved.bDirty);
		Result->SetStringField(TEXT("revision"), Saved.Revision(Entry.Path));
		const FEntry* Value = Saved.Entries.FindByPredicate([&](const FEntry& Row) { return Row.Path == Entry.Path; });
		if (!bRecorded || Saved.bDirty || !Saved.DiskBlocker.IsEmpty() || !Value || !Value->Script || Saved.FileDigest.IsEmpty()
			|| Saved.FileDigest == Snapshot.FileDigest || Compact(Value->Detail) != Compact(Entry.Detail))
		{
			Result->SetBoolField(TEXT("manualRecovery"), true);
			Error = TEXT("Save returned success but the recovery record or live value could not be verified. Inspect before retrying.");
			return false;
		}
		return true;
	}
}
