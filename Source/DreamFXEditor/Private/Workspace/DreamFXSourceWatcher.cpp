#include "DreamFXSourceWatcher.h"

#include "DreamFXDiagnostics.h"
#include "DreamFXModule.h"
#include "DreamFXParser.h"
#include "Generation/DreamFXGenerator.h"
#include "Settings/DreamFXEditorSettings.h"
#include "SourceFiles/DreamFXPaths.h"
#include "UI/DreamFXEditorGeneration.h"
#include "Workspace/DreamFXOwnWriteLedger.h"
#include "Workspace/DreamFXSourceWatchSession.h"
#include "Workspace/DreamFXWorkspaceService.h"

#include "Algo/StableSort.h"
#include "DirectoryWatcherModule.h"
#include "Framework/Notifications/NotificationManager.h"
#include "IDirectoryWatcher.h"
#include "Modules/ModuleManager.h"
#include "Widgets/Notifications/SNotificationList.h"

#define LOCTEXT_NAMESPACE "DreamFXSourceWatcher"

namespace UE::DreamFX::Editor
{
	namespace
	{
		/**
		 * Editors write a file more than once per save -- a temp file, a rename, a metadata touch --
		 * and a rebuild per event would mean three compiles for one Ctrl-S. Collecting changes and
		 * building after a quiet interval is what makes save-to-rebuild usable.
		 */
		constexpr float DebounceSeconds = 0.75f;
		constexpr double RootRefreshSeconds = 2.0;

		TUniquePtr<FSourceWatchSession> GWatchSession;
		bool GRegistered = false;
		double GLastRootRefresh = 0.0;
		FTSTicker::FDelegateHandle GTickerHandle;
		TSet<FString> GPendingFiles;
		double GLastChangeTime = 0.0;

		/** A batch too large to build unasked. Held until the author says so. */
		TSet<FString> GDeferredBulkFiles;

		/** What write-back wrote into source files and wants no rebuild for. */
		FOwnWriteLedger GOwnWrites;

		/** Set by an explicit command; a plain save leaves it false and stays quiet when it worked. */
		bool GAnnounceSuccess = false;

		/** What one drained queue did, and where to send the author when it did not work. */
		struct FBatchResult
		{
			int32 Built = 0;
			int32 Skipped = 0;
			int32 Failed = 0;

			FString FirstErrorFile;
			int32 FirstErrorLine = 1;
			int32 FirstErrorColumn = 1;
			FString FirstErrorText;

			bool HasFirstError() const { return !FirstErrorFile.IsEmpty(); }
		};

		/**
		 * Modules before emitters before systems.
		 *
		 * The same ordering the commandlet uses: a .dfs resolves the modules it calls out of the asset
		 * library at build time, so a .dfm and its caller queued together only work if the module asset
		 * lands first. Irrelevant for a one-file save, load-bearing for *Rebuild DFX*.
		 */
		int32 BuildOrder(const FString& File)
		{
			EDocumentKind Kind = EDocumentKind::System;
			FParser::DocumentKindFromExtension(FPaths::GetExtension(File), Kind);
			switch (Kind)
			{
			case EDocumentKind::Module:
			case EDocumentKind::DynamicInput: return 0;
			case EDocumentKind::Emitter:      return 1;
			default:                          return 2;
			}
		}

		/** Remembers the first error's position so the toast can open the file on the offending token. */
		void RecordFirstError(FBatchResult& Batch, const FString& SourceFile, const FDiagnosticSink& Diagnostics)
		{
			if (Batch.HasFirstError())
			{
				return;
			}

			const FDiagnostic* FirstError = Diagnostics.GetDiagnostics().FindByPredicate(
				[](const FDiagnostic& Candidate) { return Candidate.Severity == EDiagnosticSeverity::Error; });

			// A diagnostic carries its own file: a .dfs that pulls in a broken .dfe fails at the .dfe's
			// position, and sending the author to the .dfs would be sending them to the wrong file.
			Batch.FirstErrorFile = (FirstError && !FirstError->File.IsEmpty()) ? FirstError->File : SourceFile;
			Batch.FirstErrorLine = FirstError ? FMath::Max(1, FirstError->Location.Line) : 1;
			Batch.FirstErrorColumn = FirstError ? FMath::Max(1, FirstError->Location.Column) : 1;
			Batch.FirstErrorText = FirstError ? FirstError->Format() : SourceFile;
		}

		/**
		 * One notification for the whole batch.
		 *
		 * plan-v3 E5: a failure toast carries the jump. The diagnostic has had a line and column all
		 * along -- it only ever reached a log line, so the author read the position and then navigated
		 * by hand.
		 */
		void ReportBatch(const FBatchResult& Batch, bool bAnnounceSuccess)
		{
			if (Batch.Failed == 0 && !bAnnounceSuccess)
			{
				return;
			}

			FNotificationInfo Info(FText::GetEmpty());
			Info.ExpireDuration = Batch.Failed > 0 ? 10.0f : 5.0f;
			Info.bFireAndForget = true;

			if (Batch.Failed > 0)
			{
				Info.Text = FText::Format(
					LOCTEXT("DreamFXBuildFailed", "DreamFX build failed: {0}"),
					FText::FromString(Batch.FirstErrorText));

				if (Batch.HasFirstError())
				{
					const FString File = Batch.FirstErrorFile;
					const int32 Line = Batch.FirstErrorLine;
					const int32 Column = Batch.FirstErrorColumn;
					Info.Hyperlink = FSimpleDelegate::CreateLambda([File, Line, Column]()
					{
						FDreamFXLaunchUtils::LaunchTextFileInPreferredEditor(File, Line, Column);
					});
					Info.HyperlinkText = LOCTEXT("DreamFXOpenFirstError", "Open in VSCode");
				}
			}
			else
			{
				Info.Text = FText::Format(
					LOCTEXT("DreamFXBuildSucceeded", "DreamFX: {0} built, {1} up to date."),
					FText::AsNumber(Batch.Built), FText::AsNumber(Batch.Skipped));
			}

			const TSharedPtr<SNotificationItem> Notification = FSlateNotificationManager::Get().AddNotification(Info);
			if (Notification.IsValid())
			{
				Notification->SetCompletionState(
					Batch.Failed > 0 ? SNotificationItem::CS_Fail : SNotificationItem::CS_Success);
			}
		}

		void DrainQueue()
		{
			TArray<FString> Files = GPendingFiles.Array();
			GPendingFiles.Reset();

			const bool bAnnounceSuccess = GAnnounceSuccess;
			GAnnounceSuccess = false;

			Files.Sort();
			Algo::StableSortBy(Files, [](const FString& File) { return BuildOrder(File); });

			FGenerateOptions Options;
			Options.bSave = true;
			// 自动监听沿用生成器的时效检查，显式重建仍可绕过缓存。
			Options.bForce = bAnnounceSuccess;

			// A save is the iteration loop, so it patches what changed. A batch somebody asked for by
			// name -- Rebuild DFX, Rebuild from Source, the bulk-backlog link -- is the escape hatch
			// and rebuilds in full.
			const UDreamFXEditorSettings* Settings = GetDefault<UDreamFXEditorSettings>();
			Options.bIncremental = !bAnnounceSuccess && Settings != nullptr && Settings->bIncrementalBuildOnSave;

			FBatchResult Batch;

			for (const FString& File : Files)
			{
				if (!FPaths::FileExists(File))
				{
					continue; // deleted or renamed between the event and now
				}

				// A .dfe generates nothing of its own -- it is merged into its host by copy (R3) -- so
				// building it would report a failure for a file that is not broken. Parsing it still
				// catches a syntax error at save time rather than in whatever .dfs pulls it in.
				EDocumentKind Kind = EDocumentKind::System;
				FParser::DocumentKindFromExtension(FPaths::GetExtension(File), Kind);
				const bool bGenerates = Kind != EDocumentKind::Emitter;

				UE_LOG(LogDreamFX, Display, TEXT("Rebuilding '%s' after save."), *File);

				FDiagnosticSink Diagnostics;
				bool bSucceeded;
				if (bGenerates)
				{
					const double StartSeconds = FPlatformTime::Seconds();
					const FGenerateResult Result = FEditorGeneration::GenerateFromFile(File, Options, Diagnostics);
					bSucceeded = Result.bSucceeded;
					UE_LOG(LogDreamFX, Display, TEXT("'%s' %s in %.2f s: %s"), *FPaths::GetCleanFilename(File),
						Result.bSkipped ? TEXT("skipped") : (bSucceeded ? TEXT("built") : TEXT("failed")), FPlatformTime::Seconds() - StartSeconds,
						Result.bSkipped ? TEXT("up to date") : *Result.Incremental.ToString());
					if (Result.bSkipped)
					{
						++Batch.Skipped;
					}
					else if (Result.bSucceeded)
					{
						++Batch.Built;
					}
				}
				else
				{
					FDocument Document;
					bSucceeded = FParser::ParseFile(File, Document, Diagnostics);
					if (bSucceeded)
					{
						++Batch.Skipped;
					}
				}

				LogDiagnostics(Diagnostics);

				if (!bSucceeded)
				{
					++Batch.Failed;
					RecordFirstError(Batch, File, Diagnostics);
				}
			}

			ReportBatch(Batch, bAnnounceSuccess);
		}

		/**
		 * Offers a bulk batch instead of building it.
		 *
		 * The files are kept rather than dropped: dropping them would leave the assets stale with no
		 * way to notice, which is the failure this is meant to prevent, just quieter.
		 */
		void OfferDeferredBulkBatch()
		{
			FNotificationInfo Info(FText::Format(
				LOCTEXT("DreamFXBulkBacklog",
					"DreamFX: {0} source files changed at once. Rebuilding them all now would queue "
					"hundreds of Niagara compiles."),
				FText::AsNumber(GDeferredBulkFiles.Num())));
			Info.ExpireDuration = 30.0f;
			Info.bFireAndForget = true;

			Info.Hyperlink = FSimpleDelegate::CreateLambda([]()
			{
				GPendingFiles.Append(GDeferredBulkFiles);
				GDeferredBulkFiles.Reset();

				// Say so when it finishes, and skip the debounce: the author just asked for this, so
				// waiting another three quarters of a second only makes the click feel broken.
				GAnnounceSuccess = true;
				GLastChangeTime = 0.0;
			});
			Info.HyperlinkText = LOCTEXT("DreamFXRebuildBacklog", "Rebuild them now");

			const TSharedPtr<SNotificationItem> Notification = FSlateNotificationManager::Get().AddNotification(Info);
			if (Notification.IsValid())
			{
				Notification->SetCompletionState(SNotificationItem::CS_None);
			}

			UE_LOG(LogDreamFX, Display,
				TEXT("%d source file(s) changed at once. Not building automatically -- use the ")
				TEXT("notification, or Tools > DreamFX > Rebuild DFX."),
				GDeferredBulkFiles.Num());
		}

		bool Tick(float /*DeltaTime*/)
		{
			if (GWatchSession) { GWatchSession->ProcessPendingChanges(); }
			if (FPlatformTime::Seconds() - GLastRootRefresh >= RootRefreshSeconds)
			{
				FSourceWatcher::RefreshSourceRoots();
			}
			if (GPendingFiles.Num() == 0)
			{
				// An explicit command with no sources must not leak its success toast or force flag
				// into the next ordinary save.
				GAnnounceSuccess = false;
				return true;
			}

			if (FPlatformTime::Seconds() - GLastChangeTime < DebounceSeconds)
			{
				return true;
			}

			// plan-v6 P2, corrected by measurement. The batch is gated on its size alone, whenever it
			// arrives. plan-v6 assumed the danger was a startup replay of everything that changed while
			// the editor was shut down; testing showed this watcher gets no such replay --
			// RegisterDirectoryChangedCallback_Handle starts watching at registration, and twelve files
			// changed with the editor closed produced nothing at all on reopen. The batch that actually
			// hurts is a bulk change while the editor is *open*: re-exporting a content pack, switching
			// branch, or a scripted rewrite. Measured with twelve files, that queued 54 Niagara system
			// compiles and saturated the compile pool eight times; the crash plan-v6 describes was the
			// same thing at 24 systems.
			//
			// An explicit command (GAnnounceSuccess) is exempt: it was asked for.
			const UDreamFXEditorSettings* Settings = GetDefault<UDreamFXEditorSettings>();
			const int32 Threshold = Settings ? Settings->BulkRebuildThreshold : 8;

			if (!GAnnounceSuccess && GPendingFiles.Num() > Threshold)
			{
				GDeferredBulkFiles.Append(GPendingFiles);
				GPendingFiles.Reset();
				OfferDeferredBulkBatch();
				return true;
			}

			DrainQueue();
			return true;
		}


	}

	void FSourceWatcher::Register()
	{
		if (GRegistered)
		{
			RefreshSourceRoots();
			return;
		}
		FDirectoryWatcherModule& Module = FModuleManager::LoadModuleChecked<FDirectoryWatcherModule>(
			TEXT("DirectoryWatcher"));
		IDirectoryWatcher* Watcher = Module.Get();
		if (Watcher == nullptr)
		{
			return;
		}

		GWatchSession = MakeUnique<FSourceWatchSession>(*Watcher, [](const TSet<FString>& Sources)
		{
			GPendingFiles.Append(Sources);
			GLastChangeTime = FPlatformTime::Seconds();
		});
		GWatchSession->SetOwnWriteFilter(&FSourceWatcher::IsOwnWrite);
		GRegistered = true;
		RefreshSourceRoots(/*bQueueNewSources=*/false);

		// The ticker is what drains the queue, so it has to exist even with nothing watched -- the
		// menu commands queue through the same path and a project with no DFX roots yet still has a
		// *Rebuild DFX* entry.
		GTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateStatic(&Tick), /*InDelay=*/0.25f);
	}

	void FSourceWatcher::Unregister()
	{
		GRegistered = false;
		if (GTickerHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(GTickerHandle);
			GTickerHandle.Reset();
		}

		if (GWatchSession)
		{
			FDirectoryWatcherModule* Module = FModuleManager::GetModulePtr<FDirectoryWatcherModule>(TEXT("DirectoryWatcher"));
			GWatchSession->Stop(Module != nullptr && Module->Get() != nullptr);
			GWatchSession.Reset();
		}
		GPendingFiles.Reset();
		GDeferredBulkFiles.Reset();
		GOwnWrites.Reset();
		GAnnounceSuccess = false;
	}

	void FSourceWatcher::RefreshSourceRoots(const bool bQueueNewSources)
	{
		FDreamFXPaths::InvalidateSourceRoots();
		GLastRootRefresh = FPlatformTime::Seconds();
		if (!GRegistered)
		{
			return; // Commandlets and -NoDreamFXEditor must not acquire directory watches.
		}
		TArray<FString> Directories;
		for (const FSourceRoot& Root : FDreamFXPaths::GetSourceRoots()) { Directories.Add(Root.Directory); }
		if (GWatchSession) { GWatchSession->Refresh(Directories, bQueueNewSources); }
	}

	void FSourceWatcher::FlushPending()
	{
		GLastChangeTime = 0.0;
		Tick(0.0f);
	}

	void FSourceWatcher::QueueFile(const FString& FilePath, const bool bAnnounceSuccess)
	{
		const FString FullPath = FPaths::ConvertRelativePathToFull(FilePath);
		GPendingFiles.Add(FullPath);
		if (GWatchSession) { GWatchSession->InvalidateFile(FullPath); }
		GLastChangeTime = FPlatformTime::Seconds();
		GAnnounceSuccess |= bAnnounceSuccess;
	}

	int32 FSourceWatcher::QueueAllSources(const bool bAnnounceSuccess)
	{
		// A plugin may have been enabled since the last scan, and *Rebuild DFX* is exactly when
		// someone would expect a newly added root to be picked up.
		RefreshSourceRoots();

		TArray<FString> Files;
		FDreamFXPaths::FindSourceFiles(Files);
		for (const FString& File : Files)
		{
			GPendingFiles.Add(File);
		}

		GLastChangeTime = FPlatformTime::Seconds();
		if (Files.Num() == 0)
		{
			GAnnounceSuccess = false;
		}
		else
		{
			GAnnounceSuccess |= bAnnounceSuccess;
		}
		return Files.Num();
	}

	void FSourceWatcher::IgnoreOwnWrite(const FString& File, const FString& ContentHash)
	{
		GOwnWrites.Expect(File, ContentHash, FPlatformTime::Seconds());
	}

	bool FSourceWatcher::IsOwnWrite(const FString& File)
	{
		return GOwnWrites.IsOwnWrite(File, FPlatformTime::Seconds(), [&File](FString& OutHash)
		{
			return FOwnWriteLedger::HashFile(File, OutHash);
		});
	}

	void FSourceWatcher::IgnoreOwnWrite(const FString& File)
	{
		FString Hash;
		if (FOwnWriteLedger::HashFile(File, Hash))
		{
			IgnoreOwnWrite(File, Hash);
		}
	}
}

#undef LOCTEXT_NAMESPACE
