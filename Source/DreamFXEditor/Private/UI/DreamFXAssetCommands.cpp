#include "DreamFXAssetCommands.h"

#include "DreamFXDiagnostics.h"
#include "DreamFXModule.h"
#include "DreamFXParser.h"
#include "Decompiler/DreamFXDecompiler.h"
#include "Generation/DreamFXGenerator.h"
#include "Generation/DreamFXProvenance.h"
#include "Settings/DreamFXEditorSettings.h"
#include "SourceFiles/DreamFXPaths.h"
#include "Workspace/DreamFXSourceWatcher.h"
#include "Workspace/DreamFXWorkspaceService.h"

#include "Framework/Notifications/NotificationManager.h"
#include "HAL/FileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Editor.h"
#include "NiagaraEmitter.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Widgets/Notifications/SNotificationList.h"

#if PLATFORM_UNIX || PLATFORM_MAC
#include <unistd.h>
#endif

#define LOCTEXT_NAMESPACE "DreamFXAssetCommands"

namespace UE::DreamFX::Editor
{
	namespace
	{
		void Notify(const FText& Message, const bool bSuccess, const float ExpireDuration = 6.0f)
		{
			FNotificationInfo Info(Message);
			Info.ExpireDuration = ExpireDuration;
			Info.bFireAndForget = true;

			const TSharedPtr<SNotificationItem> Notification = FSlateNotificationManager::Get().AddNotification(Info);
			if (Notification.IsValid())
			{
				Notification->SetCompletionState(bSuccess ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
			}
		}

		/** A failure toast that puts the file one click away, same as the build queue's (E5). */
		void NotifyWithFile(const FText& Message, const bool bSuccess, const FString& FilePath,
			const int32 Line = 1, const int32 Column = 1)
		{
			FNotificationInfo Info(Message);
			Info.ExpireDuration = 10.0f;
			Info.bFireAndForget = true;

			if (!FilePath.IsEmpty())
			{
				const FString Path = FilePath;
				Info.HyperlinkText = LOCTEXT("OpenInVSCode", "Open in VSCode");
				Info.Hyperlink = FSimpleDelegate::CreateLambda([Path, Line, Column]()
				{
					FDreamFXLaunchUtils::LaunchTextFileInPreferredEditor(Path, Line, Column);
				});
			}

			const TSharedPtr<SNotificationItem> Notification = FSlateNotificationManager::Get().AddNotification(Info);
			if (Notification.IsValid())
			{
				Notification->SetCompletionState(bSuccess ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
			}
		}

		/** Where an asset's source would live, and how a `Root="..."` names it. */
		struct FAssetRoot
		{
			/** The token to stamp into the file, e.g. "Game" or "Plugin.MoonToon". */
			FString RootToken;
			/** The DFX directory that owns sources for this mount point. */
			FString SourceRootDirectory;
			/** "/Game", "/MoonToon". */
			FString MountPoint;
		};

		/**
		 * Derives the root from where the asset is mounted.
		 *
		 * Deliberately not "whichever root the user last used": an asset under `/MoonToon` adopted into
		 * the project's `DFX/` would build back into `/Game` and quietly leave the original behind.
		 */
		bool ResolveAssetRoot(const FString& PackagePath, FAssetRoot& OutRoot, FString& OutError)
		{
			if (!FDreamFXPaths::ResolveRootTokenForPackage(PackagePath, OutRoot.RootToken,
				OutRoot.MountPoint, OutError))
			{
				return false;
			}

			// Only Adopt needs the directory, and only because it writes a real source file there.
			if (OutRoot.RootToken == TEXT("Game"))
			{
				OutRoot.SourceRootDirectory = FPaths::ConvertRelativePathToFull(
					FPaths::Combine(FPaths::ProjectDir(), TEXT("DFX")));
				return true;
			}

			const FString PluginName = OutRoot.RootToken.RightChop(FCString::Strlen(TEXT("Plugin.")));
			const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(PluginName);
			if (!Plugin.IsValid())
			{
				OutError = FString::Printf(TEXT("Plugin '%s' went missing between mount lookup and use."),
					*PluginName);
				return false;
			}

			OutRoot.SourceRootDirectory = FPaths::ConvertRelativePathToFull(
				FPaths::Combine(Plugin->GetBaseDir(), TEXT("DFX")));
			return true;
		}

		/** "/Game/FX/NS_Spark" with mount point "/Game" -> "FX/NS_Spark". */
		FString PackagePathRelativeToMount(const FString& PackagePath, const FString& MountPoint)
		{
			FString Relative = PackagePath;
			Relative.RemoveFromStart(MountPoint, ESearchCase::IgnoreCase);
			Relative.RemoveFromStart(TEXT("/"));
			return Relative;
		}

		/** The first line that differs, so a failed comparison names a place instead of a size. */
		FString DiffFirstLine(const FString& Left, const FString& Right)
		{
			TArray<FString> LeftLines;
			TArray<FString> RightLines;
			Left.ParseIntoArrayLines(LeftLines, /*InCullEmpty=*/false);
			Right.ParseIntoArrayLines(RightLines, /*InCullEmpty=*/false);

			const int32 Count = FMath::Max(LeftLines.Num(), RightLines.Num());
			for (int32 Index = 0; Index < Count; ++Index)
			{
				const FString LeftLine = LeftLines.IsValidIndex(Index) ? LeftLines[Index] : FString(TEXT("<end of file>"));
				const FString RightLine = RightLines.IsValidIndex(Index) ? RightLines[Index] : FString(TEXT("<end of file>"));
				if (LeftLine != RightLine)
				{
					return FString::Printf(TEXT("line %d:\n  written : %s\n  re-read : %s"),
						Index + 1, *LeftLine, *RightLine);
				}
			}
			return TEXT("(the two exports differ only in line endings)");
		}

		/**
		 * Finds a .dfs that already claims this asset.
		 *
		 * Two sources generating one asset is not an error either of them can detect at build time --
		 * they just take turns overwriting each other, and whichever ran last wins. The only place to
		 * catch it is here, when a second source is about to be created.
		 */
		bool FindConflictingSource(const FString& TargetPackagePath, const FString& IgnoreFilePath,
			FString& OutConflictFile)
		{
			TArray<FString> SourceFiles;
			FDreamFXPaths::FindSourceFiles(SourceFiles);

			for (const FString& SourceFile : SourceFiles)
			{
				if (!FPaths::GetExtension(SourceFile).Equals(TEXT("dfs"), ESearchCase::IgnoreCase))
				{
					continue;
				}
				if (FPaths::IsSamePath(SourceFile, IgnoreFilePath))
				{
					continue;
				}

				FDiagnosticSink Ignored;
				FDocument Document;
				if (!FParser::ParseFile(SourceFile, Document, Ignored))
				{
					continue; // a broken source claims nothing
				}

				FString PackagePath;
				FString Error;
				if (!FDreamFXPaths::ResolveAssetPath(Document.Name, Document.Root, PackagePath, Error))
				{
					continue;
				}

				if (PackagePath.Equals(TargetPackagePath, ESearchCase::IgnoreCase))
				{
					OutConflictFile = SourceFile;
					return true;
				}
			}

			return false;
		}

		void PresentExport(const FAssetExportResult& Result)
		{
			LogDiagnostics(Result.Diagnostics);
			for (const FString& Feature : Result.UnsupportedFeatures)
			{
				UE_LOG(LogDreamFX, Warning, TEXT("Not represented in the export: %s"), *Feature);
			}
			NotifyWithFile(FText::FromString(Result.Message), Result.bSucceeded && Result.UnsupportedFeatures.IsEmpty(),
				Result.bSucceeded ? Result.OutputPath : Result.ExistingSourcePath);
			if (Result.bSucceeded) { FDreamFXLaunchUtils::LaunchTextFileInPreferredEditor(Result.OutputPath); }
		}
		/**
		 * The stamp and the source file it names, or the sentence saying why there is none.
		 *
		 * Split from the toast so a command that must not show one (the save hook, a test) resolves the
		 * source the same way the menu commands do.
		 */
		bool ResolveProvenance(const UObject* Asset, FProvenanceStamp& OutStamp, FString& OutSourceFile, FText& OutError)
		{
			if (Asset == nullptr)
			{
				OutError = LOCTEXT("NoAsset", "There is no asset to read a source from.");
				return false;
			}

			if (!FProvenance::Read(Asset, OutStamp) || !OutStamp.HasSourceLocation())
			{
				OutError = FText::Format(
					LOCTEXT("NoProvenance", "'{0}' was not generated by DreamFX -- it has no source file."),
					FText::FromString(Asset->GetName()));
				return false;
			}

			// The stamp holds a root and a path inside it, which name the same file in every checkout;
			// the file on this machine is found now, not when the asset was built.
			if (!FProvenance::ResolveSourceFile(OutStamp, OutSourceFile))
			{
				OutError = FText::Format(
					LOCTEXT("SourceMissing", "'{0}' names source '{1}', which is not on disk."),
					FText::FromString(Asset->GetName()),
					FText::FromString(FProvenance::DescribeSourceLocation(OutStamp)));
				return false;
			}

			return true;
		}

		/** The stamp, or nothing -- every per-asset command needs it and reports the same way when absent. */
		bool RequireProvenance(UObject* Asset, FProvenanceStamp& OutStamp, FString& OutSourceFile)
		{
			if (Asset == nullptr)
			{
				return false;
			}

			FText Error;
			if (!ResolveProvenance(Asset, OutStamp, OutSourceFile, Error))
			{
				Notify(Error, /*bSuccess=*/false);
				return false;
			}
			return true;
		}
	}

	// ------------------------------------------------------------------------------- project-wide

	void FDreamFXCommands::RebuildAll()
	{
		const int32 Queued = FSourceWatcher::QueueAllSources(/*bAnnounceSuccess=*/true);
		UE_LOG(LogDreamFX, Display, TEXT("Queued %d source file(s) for a full rebuild."), Queued);

		if (Queued == 0)
		{
			Notify(LOCTEXT("NothingToRebuild", "DreamFX found no .dfs/.dfe/.dfm sources to rebuild."),
				/*bSuccess=*/false);
		}
	}

	void FDreamFXCommands::VerifyAll()
	{
		const FVerifyBatchResult Result = VerifyAllSources();
		LogDiagnostics(Result.Diagnostics);
		UE_LOG(LogDreamFX, Display, TEXT("=== DreamFX verify: %d checked, %d drifted, %d failed ==="),
			Result.Checked, Result.Drifted, Result.Failed);

		if (Result.IsSuccessful())
		{
			Notify(FText::Format(
				LOCTEXT("VerifyClean", "DreamFX: {0} source(s) verified, all assets in step."),
				FText::AsNumber(Result.Checked)), /*bSuccess=*/true);
			return;
		}
		Notify(FText::Format(
			LOCTEXT("VerifyDrift", "DreamFX: {0} of {1} source(s) out of step ({2} failed). See the Output Log."),
			FText::AsNumber(Result.Drifted), FText::AsNumber(Result.Checked), FText::AsNumber(Result.Failed)), /*bSuccess=*/false);
	}

	FVerifyBatchResult FDreamFXCommands::VerifyAllSources()
	{
		FDreamFXPaths::InvalidateSourceRoots();
		TArray<FString> SourceFiles;
		FDreamFXPaths::FindSourceFiles(SourceFiles);
		return VerifySources(SourceFiles);
	}

	FVerifyBatchResult FDreamFXCommands::VerifySources(const TArray<FString>& SourceFiles)
	{
		FGenerateOptions Options;
		Options.bVerifyOnly = true;
		Options.bSave = false;
		Options.bForce = true;

		FVerifyBatchResult Batch;

		for (const FString& SourceFile : SourceFiles)
		{
			// A .dfe generates no asset of its own, so there is nothing to verify it against.
			EDocumentKind Kind = EDocumentKind::System;
			FParser::DocumentKindFromExtension(FPaths::GetExtension(SourceFile), Kind);
			if (Kind == EDocumentKind::Emitter)
			{
				continue;
			}

			++Batch.Checked;

			FDiagnosticSink Diagnostics;
			const FGenerateResult Result = FGenerator::GenerateFromFile(SourceFile, Options, Diagnostics);
			Batch.Diagnostics.Append(Diagnostics);

			if (Result.bDrifted)
			{
				++Batch.Drifted;
			}
			if (!Result.bSucceeded)
			{
				++Batch.Failed;
			}
		}

		return Batch;
	}

	void FDreamFXCommands::OpenWorkspace()
	{
		FString WorkspacePath;
		FString Error;
		if (!FDreamFXWorkspaceService::WriteWorkspaceFile(WorkspacePath, Error))
		{
			UE_LOG(LogDreamFX, Error, TEXT("%s"), *Error);
			Notify(FText::Format(LOCTEXT("WorkspaceWriteFailed", "DreamFX failed to create workspace: {0}"),
				FText::FromString(Error)), /*bSuccess=*/false);
			return;
		}

		if (FDreamFXLaunchUtils::LaunchVSCodeWorkspace(WorkspacePath))
		{
			Notify(FText::Format(LOCTEXT("WorkspaceOpenedVSCode", "Opened DreamFX workspace in VSCode: {0}"),
				FText::FromString(WorkspacePath)), /*bSuccess=*/true);
			return;
		}

		if (FPlatformProcess::LaunchFileInDefaultExternalApplication(*WorkspacePath, nullptr, ELaunchVerb::Edit, false))
		{
			Notify(FText::Format(LOCTEXT("WorkspaceOpened", "Opened DreamFX workspace: {0}"),
				FText::FromString(WorkspacePath)), /*bSuccess=*/true);
			return;
		}

		if (FDreamFXLaunchUtils::LaunchTextFileWithNotepad(WorkspacePath))
		{
			Notify(FText::Format(LOCTEXT("WorkspaceOpenedNotepad", "Opened DreamFX workspace in Notepad: {0}"),
				FText::FromString(WorkspacePath)), /*bSuccess=*/true);
			return;
		}

		Notify(FText::Format(LOCTEXT("WorkspaceOpenFailed", "DreamFX could not open workspace: {0}"),
			FText::FromString(WorkspacePath)), /*bSuccess=*/false);
	}

	// ------------------------------------------------------------------------------- per-asset

	bool FDreamFXCommands::HasProvenance(const UObject* Asset)
	{
		if (Asset == nullptr)
		{
			return false;
		}

		FProvenanceStamp Stamp;
		return FProvenance::Read(Asset, Stamp) && Stamp.HasSourceLocation();
	}

	FAssetExportResult FDreamFXCommands::ExportAsset(UObject* Asset)
	{
		FAssetExportResult Result;
		UNiagaraSystem* System = Cast<UNiagaraSystem>(Asset);
		UNiagaraEmitter* Emitter = Cast<UNiagaraEmitter>(Asset);
		if (!System && !Emitter) { Result.Message = TEXT("Only a Niagara system or emitter can be exported."); return Result; }
		const FString PackagePath = Asset->GetOutermost()->GetName();
		if (FDreamFXPaths::IsDecompiledNamespaceAsset(PackagePath))
		{
			Result.Message = TEXT("This asset is already a DreamFX mirror. Edit its existing source instead of exporting it again.");
			// The stamp, not a path guess: the mirror's source lives at the original asset's export
			// path, which cannot be recovered from the mirror's own path.
			FProvenanceStamp Stamp;
			if (FProvenance::Read(Asset, Stamp) && FProvenance::ResolveSourceFile(Stamp, Result.ExistingSourcePath))
			{
				Result.Message += FString::Printf(TEXT(" Its source is '%s'."), *Result.ExistingSourcePath);
			}
			return Result;
		}
		FAssetRoot Root;
		if (!ResolveAssetRoot(PackagePath, Root, Result.Message)) { return Result; }
		FDecompileOptions Options;
		Options.bDecompiledNamespace = true;
		const FDecompileResult Export = System
			? FDecompiler::Decompile(System, Root.RootToken, Result.Diagnostics, Options)
			: FDecompiler::DecompileEmitter(Emitter, Root.RootToken, Result.Diagnostics, Options);
		Result.UnsupportedFeatures = Export.UnsupportedFeatures;
		if (!Export.bSucceeded)
		{
			Result.Message = FString::Printf(TEXT("DreamFX could not export '%s'. See the diagnostics."), *Asset->GetName());
			return Result;
		}
		const FString OutputPath = FDreamFXPaths::DecompiledSourcePathFor(PackagePath, System ? TEXT(".dfs") : TEXT(".dfe"));
		if (!FFileHelper::SaveStringToFile(Export.Source, *OutputPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			Result.Message = FString::Printf(TEXT("DreamFX could not write '%s'."), *OutputPath);
			return Result;
		}
		Result.bSucceeded = true;
		Result.OutputPath = OutputPath;
		Result.Message = FString::Printf(TEXT("Exported '%s' to '%s'."), *Asset->GetName(), *OutputPath);
		if (!Result.UnsupportedFeatures.IsEmpty())
		{
			Result.Message += FString::Printf(TEXT(" %d feature(s) are not represented; see the source header."), Result.UnsupportedFeatures.Num());
		}
		return Result;
	}

	void FDreamFXCommands::ExportSystem(UNiagaraSystem* System) { PresentExport(ExportAsset(System)); }
	void FDreamFXCommands::ExportEmitter(UNiagaraEmitter* Emitter) { PresentExport(ExportAsset(Emitter)); }

	bool FDreamFXCommands::ValidateAdoptDestination(const FString& PackagePath, const FString& SourcePath,
		FDiagnosticSink& Diagnostics)
	{
		FString ConflictFile;
		if (FPaths::FileExists(SourcePath) || IFileManager::Get().DirectoryExists(*SourcePath)) { ConflictFile = SourcePath; }
		else if (!FindConflictingSource(PackagePath, FString(), ConflictFile)) { return true; }
		Diagnostics.SetFile(ConflictFile);
		Diagnostics.Error(TEXT("DFX8011"), FSourceLocation(), FString::Printf(
			TEXT("Cannot adopt '%s': source destination or another source already exists at '%s'. Edit that file instead; Adopt never replaces existing source."),
			*PackagePath, *ConflictFile));
		return false;
	}
	bool FDreamFXCommands::WriteNewAdoptSource(const FString& SourcePath, const FString& Source, FString& OutError)
	{
		if (FPaths::FileExists(SourcePath) || IFileManager::Get().DirectoryExists(*SourcePath))
		{
			OutError = FString::Printf(TEXT("Source already exists: '%s'. Adopt never replaces existing source."), *SourcePath);
			return false;
		}
		const FString Temporary = SourcePath + TEXT(".") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".tmp");
		if (FPaths::FileExists(Temporary)) { OutError = TEXT("Could not reserve an unused staging path."); return false; }
		ON_SCOPE_EXIT { IFileManager::Get().Delete(*Temporary, false, false, true); };
		if (!FFileHelper::SaveStringToFile(Source, *Temporary, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			OutError = FString::Printf(TEXT("Could not stage source for '%s'."), *SourcePath);
			return false;
		}
		// FILEWRITE_NoReplaceExisting is ignored by FileManagerGeneric. Publish using an operation
		// which refuses an existing target even if it appeared after the confirmation/check above.
		bool bPublished = false;
#if PLATFORM_WINDOWS
		bPublished = IFileManager::Get().Move(*SourcePath, *Temporary, false, false, false, true);
#elif PLATFORM_UNIX || PLATFORM_MAC
		bPublished = ::link(TCHAR_TO_UTF8(*Temporary), TCHAR_TO_UTF8(*SourcePath)) == 0;
#endif
		if (!bPublished) { OutError = FString::Printf(TEXT("Could not create '%s' without replacing existing source."), *SourcePath); }
		return bPublished;
	}

	void FDreamFXCommands::AdoptSystem(UNiagaraSystem* System, const bool bSkipConfirmation)
	{
		if (System == nullptr)
		{
			return;
		}

		const FString PackagePath = System->GetOutermost()->GetName();

		FAssetRoot Root;
		FString RootError;
		if (!ResolveAssetRoot(PackagePath, Root, RootError))
		{
			UE_LOG(LogDreamFX, Error, TEXT("%s"), *RootError);
			Notify(FText::FromString(RootError), /*bSuccess=*/false);
			return;
		}

		const FString RelativePath = PackagePathRelativeToMount(PackagePath, Root.MountPoint);
		const FString SourcePath = FPaths::ConvertRelativePathToFull(
			FPaths::Combine(Root.SourceRootDirectory, RelativePath + TEXT(".dfs")));
		FDiagnosticSink DestinationDiagnostics;
		if (!ValidateAdoptDestination(PackagePath, SourcePath, DestinationDiagnostics))
		{
			LogDiagnostics(DestinationDiagnostics);
			NotifyWithFile(FText::FromString(DestinationDiagnostics.FormatAll()), false, SourcePath);
			return;
		}

		// --- 1. decompile, and refuse anything lossy -------------------------------------------
		FDiagnosticSink ExportDiagnostics;
		const FDecompileResult Export = FDecompiler::Decompile(System, Root.RootToken, ExportDiagnostics);
		LogDiagnostics(ExportDiagnostics);

		if (!Export.bSucceeded)
		{
			Notify(FText::Format(LOCTEXT("AdoptDecompileFailed", "DreamFX could not decompile '{0}'. See the Output Log."),
				FText::FromString(System->GetName())), /*bSuccess=*/false);
			return;
		}

		if (Export.UnsupportedFeatures.Num() > 0)
		{
			TArray<FString> Sorted = Export.UnsupportedFeatures;
			Sorted.Sort();

			// The sink has to be spelled `Diagnostics`: gen-diagnostics.ps1 scans for that exact
			// receiver, and a code it cannot see is a code that never reaches Docs/diagnostics/.
			{
				FDiagnosticSink Diagnostics;
				for (const FString& Feature : Sorted)
				{
					Diagnostics.Error(TEXT("DFX8010"), FSourceLocation(), FString::Printf(
						TEXT("'%s' cannot be adopted: '%s' has no DreamFXLang form yet, so adopting would destroy it on the first rebuild. Export .dfs instead."),
						*PackagePath, *Feature));
				}
				LogDiagnostics(Diagnostics);
			}

			const FText Refusal = FText::Format(
				LOCTEXT("AdoptRefusedGaps",
					"DreamFX cannot adopt '{0}'.\n\n{1} feature(s) of this asset have no DreamFXLang form yet:\n\n{2}\n\n"
					"Adopting makes the text the only source of truth, so adopting now would destroy them on the first rebuild. "
					"Use Export .dfs instead -- it keeps the asset as it is and lists the gaps in the file."),
				FText::FromString(System->GetName()),
				FText::AsNumber(Sorted.Num()),
				FText::FromString(FString::Join(Sorted, TEXT("\n"))));

			// A modal is right for a human and wrong for a script -- it would block the calling thread
			// with no one to click it. The gate itself is unchanged either way.
			if (bSkipConfirmation)
			{
				Notify(Refusal, /*bSuccess=*/false, /*ExpireDuration=*/12.0f);
			}
			else
			{
				FMessageDialog::Open(EAppMsgType::Ok, Refusal);
			}
			return;
		}

		// --- 4. confirm ------------------------------------------------------------------------
		const FText Confirmation = FText::Format(
			LOCTEXT("AdoptConfirm",
				"Adopt '{0}' as a DreamFX source?\n\n"
				"Write source file:\n  {1}\n\n"
				"Rebuild asset from it:\n  {2}\n\n"
				"After this the text is the source of truth: hand edits to the asset are overwritten by the next build."),
			FText::FromString(System->GetName()),
			FText::FromString(SourcePath),
			FText::FromString(PackagePath));

		if (!bSkipConfirmation && FMessageDialog::Open(EAppMsgType::YesNo, Confirmation) != EAppReturnType::Yes)
		{
			return;
		}

		// --- 5. write ---------------------------------------------------------------------------
		// The author can leave the confirmation open while another process creates a source.
		DestinationDiagnostics.Reset();
		if (!ValidateAdoptDestination(PackagePath, SourcePath, DestinationDiagnostics))
		{
			LogDiagnostics(DestinationDiagnostics);
			NotifyWithFile(FText::FromString(DestinationDiagnostics.FormatAll()), false, SourcePath);
			return;
		}
		FString WriteError;
		if (!WriteNewAdoptSource(SourcePath, Export.Source, WriteError))
		{
			UE_LOG(LogDreamFX, Error, TEXT("%s"), *WriteError);
			Notify(FText::FromString(WriteError), /*bSuccess=*/false);
			return;
		}

		// A brand new root directory means the watcher is not watching it yet.
		FSourceWatcher::RefreshSourceRoots();

		// --- 6. rebuild the asset from the text it just wrote -----------------------------------
		FGenerateOptions Options;
		Options.bSave = true;
		Options.bForce = true;

		FDiagnosticSink BuildDiagnostics;
		const FGenerateResult Rebuild = FGenerator::GenerateFromFile(SourcePath, Options, BuildDiagnostics);
		LogDiagnostics(BuildDiagnostics);

		if (!Rebuild.bSucceeded || Rebuild.System == nullptr)
		{
			NotifyWithFile(FText::Format(
				LOCTEXT("AdoptRebuildFailed", "Adopt failed: '{0}' does not rebuild from its own export. See the Output Log."),
				FText::FromString(System->GetName())), /*bSuccess=*/false, SourcePath);
			return;
		}

		// --- 7. the fixed-point check -----------------------------------------------------------
		FDiagnosticSink SecondDiagnostics;
		const FDecompileResult SecondExport = FDecompiler::Decompile(Rebuild.System, Root.RootToken, SecondDiagnostics);
		LogDiagnostics(SecondDiagnostics);

		if (!SecondExport.bSucceeded || SecondExport.Source != Export.Source)
		{
			const FString Diff = SecondExport.bSucceeded
				? DiffFirstLine(Export.Source, SecondExport.Source)
				: FString(TEXT("the rebuilt asset could not be decompiled"));

			{
				FDiagnosticSink Diagnostics;
				Diagnostics.SetFile(SourcePath);
				Diagnostics.Error(TEXT("DFX8012"), FSourceLocation(), FString::Printf(
					TEXT("'%s' was adopted, but re-exporting the rebuilt asset does not reproduce this file. First difference at %s"),
					*PackagePath, *Diff));
				LogDiagnostics(Diagnostics);
			}

			NotifyWithFile(FText::Format(
				LOCTEXT("AdoptNotIdempotent",
					"Adopted '{0}', but the rebuilt asset does not re-export to the same text. The source file is now authoritative; see the Output Log for the first difference."),
				FText::FromString(System->GetName())), /*bSuccess=*/false, SourcePath);
			return;
		}

		UE_LOG(LogDreamFX, Display, TEXT("Adopted %s as %s."), *PackagePath, *SourcePath);
		NotifyWithFile(FText::Format(
			LOCTEXT("AdoptOk", "Adopted '{0}'. Its source is now {1}"),
			FText::FromString(System->GetName()), FText::FromString(SourcePath)), /*bSuccess=*/true, SourcePath);

		FDreamFXLaunchUtils::LaunchTextFileInPreferredEditor(SourcePath);
	}

	void FDreamFXCommands::OpenSource(UObject* Asset)
	{
		FProvenanceStamp Stamp;
		FString SourceFile;
		if (!RequireProvenance(Asset, Stamp, SourceFile))
		{
			return;
		}

		if (!FDreamFXLaunchUtils::LaunchTextFileInPreferredEditor(SourceFile))
		{
			Notify(FText::Format(LOCTEXT("OpenSourceFailed", "DreamFX could not open '{0}'."),
				FText::FromString(SourceFile)), /*bSuccess=*/false);
		}
	}

	void FDreamFXCommands::RebuildFromSource(UObject* Asset)
	{
		FProvenanceStamp Stamp;
		FString SourceFile;
		if (!RequireProvenance(Asset, Stamp, SourceFile))
		{
			return;
		}

		// The queue uses the same script-editor protection as file saves and bridge builds.
		FSourceWatcher::QueueFile(SourceFile, /*bAnnounceSuccess=*/true);
		FSourceWatcher::FlushPending();
	}

	void FDreamFXCommands::VerifyAsset(UObject* Asset)
	{
		FProvenanceStamp Stamp;
		FString SourceFile;
		if (!RequireProvenance(Asset, Stamp, SourceFile))
		{
			return;
		}

		FGenerateOptions Options;
		Options.bVerifyOnly = true;
		Options.bSave = false;
		Options.bForce = true;

		FDiagnosticSink Diagnostics;
		const FGenerateResult Result = FGenerator::GenerateFromFile(SourceFile, Options, Diagnostics);
		LogDiagnostics(Diagnostics);

		if (Result.bSucceeded && !Result.bDrifted)
		{
			Notify(FText::Format(LOCTEXT("VerifyAssetOk", "'{0}' is in step with {1}."),
				FText::FromString(Asset->GetName()),
				FText::FromString(FPaths::GetCleanFilename(SourceFile))), /*bSuccess=*/true);
			return;
		}

		NotifyWithFile(FText::Format(
			LOCTEXT("VerifyAssetDrift", "'{0}' has drifted from {1}. See the Output Log."),
			FText::FromString(Asset->GetName()),
			FText::FromString(FPaths::GetCleanFilename(SourceFile))),
			/*bSuccess=*/false, SourceFile);
	}

	FPullIntoSourceResult FDreamFXCommands::PullAssetIntoSource(UObject* Asset, const bool bStructure)
	{
		FPullIntoSourceResult Result;

		// Only a system has a .dfs: an emitter or a script is built from a .dfe / .dfm, and those hold no
		// per-asset tuned values for pull to read.
		if (Cast<UNiagaraSystem>(Asset) == nullptr)
		{
			Result.Message = TEXT("Only a Niagara system generated from a .dfs can be written back.");
			return Result;
		}

		FProvenanceStamp Stamp;
		FText Error;
		if (!ResolveProvenance(Asset, Stamp, Result.SourceFile, Error))
		{
			Result.Message = Error.ToString();
			return Result;
		}

		if (!FPaths::GetExtension(Result.SourceFile).Equals(TEXT("dfs"), ESearchCase::IgnoreCase))
		{
			Result.Message = FString::Printf(TEXT("'%s' is built from '%s', and only a .dfs has values to write back."),
				*Asset->GetName(), *Result.SourceFile);
			return Result;
		}

		FPullOptions Options;
		Options.bApply = true;
		Options.bStructure = bStructure;

		Result.bAttempted = true;
		Result.Pull = FPuller::PullFile(Result.SourceFile, Options, Result.Diagnostics);
		Result.bSucceeded = Result.Pull.bSucceeded && !Result.Diagnostics.HasErrors();

		// The watcher is about to see this write, and it cannot tell it from the author saving: it
		// would rebuild the asset the values just came from. Hash the file right here, before anything
		// else has a chance to touch it, so only these exact bytes are excused.
		if (Result.Pull.bWroteFile)
		{
			FSourceWatcher::IgnoreOwnWrite(Result.SourceFile);
		}

		return Result;
	}

	void FDreamFXCommands::PullIntoSource(UObject* Asset, const bool bQuietWhenUnchanged)
	{
		const UDreamFXEditorSettings* Settings = GetDefault<UDreamFXEditorSettings>();
		const FPullIntoSourceResult Result = PullAssetIntoSource(Asset,
			Settings != nullptr && Settings->bPullStructuralEdits);

		if (!Result.bAttempted)
		{
			UE_LOG(LogDreamFX, Log, TEXT("Write back skipped: %s"), *Result.Message);
			if (!bQuietWhenUnchanged)
			{
				Notify(FText::FromString(Result.Message), /*bSuccess=*/false);
			}
			return;
		}

		LogDiagnostics(Result.Diagnostics);

		const FPullResult& Pull = Result.Pull;
		const FString SourceName = FPaths::GetCleanFilename(Result.SourceFile);
		const FString AssetName = Asset != nullptr ? Asset->GetName() : FString();

		if (!Result.bSucceeded)
		{
			// The first error is the sentence worth a toast; the rest are in the log above.
			const FDiagnostic* FirstError = Result.Diagnostics.GetDiagnostics().FindByPredicate(
				[](const FDiagnostic& Candidate) { return Candidate.Severity == EDiagnosticSeverity::Error; });
			const FString Reason = FirstError != nullptr ? FirstError->Format() : FString(TEXT("see the Output Log."));

			UE_LOG(LogDreamFX, Warning, TEXT("Write back of '%s' into '%s' failed: %s"),
				*AssetName, *Result.SourceFile, *Reason);
			NotifyWithFile(FText::Format(
				LOCTEXT("PullFailed", "Could not write '{0}' back into {1}: {2}"),
				FText::FromString(AssetName), FText::FromString(SourceName), FText::FromString(Reason)),
				/*bSuccess=*/false, Result.SourceFile);
			return;
		}

		const int32 Refused = Pull.Unaddressable + Pull.StructureRefused;
		UE_LOG(LogDreamFX, Display,
			TEXT("Write back of '%s' into '%s': %d value(s) written, %d withheld (text is newer), %d not declared, ")
			TEXT("%d stack(s) refused, %d statement(s) added, %d removed. Report: %s"),
			*AssetName, *Result.SourceFile, Pull.Changed, Pull.Withheld, Pull.Undeclared, Refused,
			Pull.Added, Pull.Removed, Pull.ReportPath.IsEmpty() ? TEXT("(none)") : *Pull.ReportPath);

		// Nothing changed and nothing is stuck: that is every save of an asset nobody tuned. Withheld and
		// undeclared are standing facts about most assets and not worth a toast on their own.
		if (bQuietWhenUnchanged && !Pull.bWroteFile && Refused == 0)
		{
			return;
		}

		TArray<FText> Parts;
		Parts.Add(FText::Format(LOCTEXT("PullPartWritten", "{0} written"), FText::AsNumber(Pull.Changed)));
		if (Pull.Withheld > 0)
		{
			Parts.Add(FText::Format(LOCTEXT("PullPartWithheld", "{0} withheld (the text is newer)"),
				FText::AsNumber(Pull.Withheld)));
		}
		if (Pull.Undeclared > 0)
		{
			Parts.Add(FText::Format(LOCTEXT("PullPartUndeclared", "{0} not declared in the text"),
				FText::AsNumber(Pull.Undeclared)));
		}
		if (Refused > 0)
		{
			Parts.Add(FText::Format(LOCTEXT("PullPartRefused", "{0} stack(s) refused"), FText::AsNumber(Refused)));
		}
		if (Pull.Added > 0 || Pull.Removed > 0)
		{
			Parts.Add(FText::Format(LOCTEXT("PullPartStructure", "{0} statement(s) added, {1} removed"),
				FText::AsNumber(Pull.Added), FText::AsNumber(Pull.Removed)));
		}

		// The link goes to the report: it names every line and every refusal, which the toast cannot.
		NotifyWithFile(FText::Format(
			LOCTEXT("PullDone", "'{0}' written back into {1}: {2}."),
			FText::FromString(AssetName), FText::FromString(SourceName),
			FText::Join(FText::FromString(TEXT(", ")), Parts)),
			/*bSuccess=*/Refused == 0,
			Pull.ReportPath.IsEmpty() ? Result.SourceFile : Pull.ReportPath);
	}
}

#undef LOCTEXT_NAMESPACE
