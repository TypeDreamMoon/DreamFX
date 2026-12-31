#include "Native/DreamFXReviewMirror.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Containers/Ticker.h"
#include "DreamFXModule.h"
#include "Editor.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/PackageName.h"
#include "Native/DreamFXReviewMirrorStore.h"
#include "NiagaraSystem.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "Compat/DreamFXObjectTraversal.h"
#include "Workspace/DreamFXPullOnSave.h"

#if WITH_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#endif

namespace UE::DreamFX::Editor::ReviewMirror
{
	struct FQueue
	{
		TMap<FString, TWeakObjectPtr<UNiagaraSystem>> Pending;
		TMap<FString, FString> Moves;
		bool bExporting = false;

		void Rename(const FString& Old, const FString& New)
		{
			Pending.Remove(Old);
			FString Previous;
			if (!Moves.RemoveAndCopyValue(Old, Previous)) { Previous = Old; }
			if (Previous == New) { Moves.Remove(New); }
			else { Moves.Add(New, Previous); }
		}

		bool Enqueue(UNiagaraSystem* System, const TArray<FString>& Directories, FPullOnSaveFacts Facts)
		{
			if (bExporting || !System) { return false; }
			const FString Package = System->GetOutermost()->GetName();
			// Only reuse the exclusions, never the source write-back setting or action.
			Facts.bSettingOn = IsSelected(Package, Directories);
			if (FPullOnSave::Decide(Facts) != EPullOnSaveSkip::None) { return false; }
			Pending.Add(Package, System);
			return true;
		}

		void Drain(const TArray<FString>& Directories, TFunctionRef<void(UNiagaraSystem&)> Visit)
		{
			if (bExporting) { return; }
			TGuardValue<bool> Guard(bExporting, true);
			auto Work = MoveTemp(Pending);
			Pending.Reset();
			for (const auto& Pair : Work)
			{
				UNiagaraSystem* System = Pair.Value.Get();
				if (System && System->GetOutermost()->GetName() == Pair.Key && IsSelected(Pair.Key, Directories))
				{
					Visit(*System);
				}
			}
		}
	};

	static FQueue Queue;
	static FDelegateHandle SavedHandle, RenamedHandle;
	static FTSTicker::FDelegateHandle TickHandle;

	FString PreviousPackage(const FString& Package) { return Queue.Moves.FindRef(Package); }
	void AcknowledgeMove(const FString& Package) { Queue.Moves.Remove(Package); }

	static TArray<FString> Directories()
	{
		TArray<FString> Selected;
		if (GConfig)
		{
			GConfig->GetArray(TEXT("DreamFX.ReviewMirror"), TEXT("Directories"), Selected, GEditorIni);
		}
		return Selected;
	}

	static bool DrainPending(float)
	{
		TickHandle.Reset();
		const bool bSkip = IsRunningCommandlet() || GIsAutomationTesting || FPullOnSave::IsSelfSaving()
			|| (GEditor && GEditor->PlayWorld);
		if (bSkip) { Queue.Pending.Reset(); return false; }
		Queue.Drain(Directories(), [](UNiagaraSystem& System)
		{
			const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
			FString Error;
			if (!Export(System, Result, Error))
			{
				UE_LOG(LogDreamFX, Warning, TEXT("Review mirror skipped %s: %s"), *System.GetPathName(), *Error);
			}
		});
		return false;
	}

	static void Saved(const FString& Filename, UPackage* Package, FObjectPostSaveContext Context)
	{
		if (!IsInGameThread() || !Package || !Context.SaveSucceeded() || Queue.bExporting) { return; }
		const TArray<FString> Selected = Directories();
		if (!IsSelected(Package->GetName(), Selected)) { return; }
		FString Target;
		if (!FPackageName::TryConvertFilenameToLongPackageName(Filename, Target) || Target != Package->GetName()) { return; }

		FPullOnSaveFacts Facts;
		Facts.bSelfSave = FPullOnSave::IsSelfSaving();
		Facts.bCommandlet = IsRunningCommandlet();
		Facts.bAutomation = GIsAutomationTesting;
		Facts.bProceduralSave = Context.IsProceduralSave() || Context.IsCooking();
		Facts.bAutoSave = (Context.GetSaveFlags() & SAVE_FromAutosave) != 0;
		Facts.bPlaySession = GEditor && GEditor->PlayWorld;
		ForEachObjectWithPackage(Package, [&Selected, Facts](UObject* Object)
		{
			if (Queue.Enqueue(Cast<UNiagaraSystem>(Object), Selected, Facts) && !TickHandle.IsValid())
			{
				TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&DrainPending));
			}
			return true;
		}, ObjectTraversal::Direct);
	}

	static void Renamed(const FAssetData& Asset, const FString& OldObjectPath)
	{
		if (!IsInGameThread() || IsRunningCommandlet() || GIsAutomationTesting || FPullOnSave::IsSelfSaving()
			|| Asset.AssetClassPath != UNiagaraSystem::StaticClass()->GetClassPathName()) { return; }
		const FString Old = FPackageName::ObjectPathToPackageName(OldObjectPath);
		const FString New = Asset.PackageName.ToString();
		if (!IsPackage(Old) || !IsPackage(New)) { return; }
		Queue.Rename(Old, New);
		const TArray<FString> Selected = Directories();
		if (IsSelected(Old, Selected) && !IsSelected(New, Selected))
		{
			UE_LOG(LogDreamFX, Display, TEXT("%s moved outside review directories. Inspect the previous review manually."), *Old);
		}
	}
}

namespace UE::DreamFX::Editor
{
	void RegisterReviewMirror()
	{
		using namespace ReviewMirror;
		if (SavedHandle.IsValid()) { return; }
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		RenamedHandle = Registry.OnAssetRenamed().AddStatic(&Renamed);
		SavedHandle = UPackage::PackageSavedWithContextEvent.AddStatic(&Saved);
	}

	void UnregisterReviewMirror()
	{
		using namespace ReviewMirror;
		if (!SavedHandle.IsValid()) { return; }
		UPackage::PackageSavedWithContextEvent.Remove(SavedHandle);
		SavedHandle.Reset();
		if (FAssetRegistryModule* Module = FModuleManager::GetModulePtr<FAssetRegistryModule>(TEXT("AssetRegistry")))
		{
			Module->Get().OnAssetRenamed().Remove(RenamedHandle);
		}
		RenamedHandle.Reset();
		if (TickHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
			TickHandle.Reset();
		}
		Queue = {};
	}
}

#if WITH_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXReviewMirrorHooksTest,
	"DreamFX.Native.ReviewMirror.SaveHooks", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXReviewMirrorHooksTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const FString Package = TEXT("/Game/DreamFXAutomation/NS_Hooks_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UNiagaraSystem* System = NewObject<UNiagaraSystem>(CreatePackage(*Package), FName(*FPackageName::GetShortName(Package)), RF_Public);
	const TArray<FString> Selected{TEXT("/Game/DreamFXAutomation")};
	ReviewMirror::FQueue Work;
	TestFalse(TEXT("opt out"), Work.Enqueue(System, {}, {}));
	for (bool FPullOnSaveFacts::* Skip : {&FPullOnSaveFacts::bAutoSave, &FPullOnSaveFacts::bAutomation,
		&FPullOnSaveFacts::bCommandlet, &FPullOnSaveFacts::bSelfSave, &FPullOnSaveFacts::bPlaySession,
		&FPullOnSaveFacts::bProceduralSave})
	{
		FPullOnSaveFacts Facts;
		Facts.*Skip = true;
		TestFalse(TEXT("skip non-author save"), Work.Enqueue(System, Selected, Facts));
	}
	for (int32 I = 0; I < 3; ++I) { TestTrue(TEXT("queue author save"), Work.Enqueue(System, Selected, {})); }
	int32 Exports = 0;
	auto Visit = [&](UNiagaraSystem&)
	{
		++Exports;
		TestFalse(TEXT("no recursion"), Work.Enqueue(System, Selected, {}));
	};
	Work.Drain(Selected, Visit);
	Work.Drain(Selected, Visit);
	TestEqual(TEXT("coalesce, drain once"), Exports, 1);
	Work.Enqueue(System, Selected, {});
	Work.Drain({}, Visit);
	TestEqual(TEXT("recheck opt-in before export"), Exports, 1);
	Work.Enqueue(System, Selected, {});
	const FString Next = Package + TEXT("_Renamed");
	const FString Last = Next + TEXT("_Moved");
	Work.Rename(Package, Next);
	Work.Rename(Next, Last);
	Work.Drain(Selected, Visit);
	TestEqual(TEXT("stale pending save dropped on rename"), Exports, 1);
	TestEqual(TEXT("multi-step rename keeps original"), Work.Moves.FindRef(Last), Package);
	Work.Rename(Last, Package);
	TestTrue(TEXT("undo rename clears pending migration"), Work.Moves.IsEmpty());
	return true;
}
#endif
