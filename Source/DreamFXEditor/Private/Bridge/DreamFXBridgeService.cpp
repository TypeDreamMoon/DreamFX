#include "Bridge/DreamFXBridgeService.h"

#include "Adapter/DreamFXCompileValidation.h"
#include "Database/DreamFXDatabase.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "DreamFXDiagnostics.h"
#include "DreamFXModule.h"
#include "DreamFXParser.h"
#include "Generation/DreamFXGenerator.h"
#include "Native/DreamFXNativeService.h"
#include "Schema/DreamFXIndexExport.h"
#include "SourceFiles/DreamFXPaths.h"
#include "UI/DreamFXAssetCommands.h"
#include "UI/DreamFXEditorGeneration.h"
#include "Workspace/DreamFXSourceWatcher.h"
#include "WriteBack/DreamFXPull.h"

#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/App.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "NiagaraEmitter.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Editor.h"

namespace UE::DreamFX::Editor
{
	namespace
	{
		/** Bumped only when a change would make an older client misread a newer editor, or vice versa. */
		constexpr int32 BridgeProtocolVersion = 1;

		/**
		 * Poll interval. Also the worst-case latency a client sees on an idle editor.
		 *
		 * A quarter second is imperceptible next to the work every request triggers, and the poll
		 * itself is a directory listing of a folder that is empty almost always.
		 */
		constexpr float PollSeconds = 0.25f;

		/** How often the heartbeat is rewritten while idle. */
		constexpr double HeartbeatSeconds = 2.0;

		FTSTicker::FDelegateHandle GTickerHandle;
		/** When this service started listening. Anything written before it had no listener. */
		FDateTime GListeningSince = FDateTime::MinValue();
		double GLastHeartbeat = 0.0;
		bool GBusy = false;
		FString GBusyAction;
		FString GLastResult;

		FString BridgeDir()      { return FPaths::Combine(FDreamFXPaths::GetFXIntermediateDirectory(), TEXT("Bridge")); }
		FString RequestsDir()    { return FPaths::Combine(BridgeDir(), TEXT("Requests")); }
		FString ResponsesDir()   { return FPaths::Combine(BridgeDir(), TEXT("Responses")); }
		FString StatusPath()     { return FPaths::Combine(BridgeDir(), TEXT("status.json")); }

		/**
		 * Writes a file the way a reader that is polling for it needs it written.
		 *
		 * The client watches for `Responses/<id>.json` to exist and then reads it. A plain write makes
		 * the file exist while it is still half a file, so the client sees truncated JSON -- rarely,
		 * and only under load, which is the worst way for a bug to behave. Writing beside the target
		 * and renaming makes appearing and being complete the same event.
		 */
		bool WriteFileAtomically(const FString& Path, const FString& Text)
		{
			const FString Temporary = Path + TEXT(".tmp");
			if (!FFileHelper::SaveStringToFile(Text, *Temporary, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				return false;
			}
			// Move rather than Copy: a rename within one volume is atomic, a copy is not.
			if (!IFileManager::Get().Move(*Path, *Temporary, /*bReplace=*/true))
			{
				IFileManager::Get().Delete(*Temporary);
				return false;
			}
			return true;
		}

		template <typename PrintPolicy>
		void WriteDiagnosticObject(const TSharedRef<TJsonWriter<TCHAR, PrintPolicy>>& Writer, const FDiagnostic& Diagnostic)
		{
			Writer->WriteObjectStart();
			// Each diagnostic keeps its own file: a .dfs that pulls in a broken .dfe fails at the
			// .dfe's position, and attributing it to the .dfs would send the author to the wrong
			// file. The CLI has always got this right; so must the bridge.
			Writer->WriteValue(TEXT("file"), Diagnostic.File);
			Writer->WriteValue(TEXT("line"), FMath::Max(1, Diagnostic.Location.Line));
			Writer->WriteValue(TEXT("column"), FMath::Max(1, Diagnostic.Location.Column));
			Writer->WriteValue(TEXT("severity"),
				Diagnostic.Severity == EDiagnosticSeverity::Error   ? TEXT("error")
				: Diagnostic.Severity == EDiagnosticSeverity::Warning ? TEXT("warning")
				: TEXT("info"));
			Writer->WriteValue(TEXT("code"), Diagnostic.Code);
			Writer->WriteValue(TEXT("message"), Diagnostic.Message);
			Writer->WriteObjectEnd();
		}

		template <typename PrintPolicy>
		void WriteDiagnosticsArray(const TSharedRef<TJsonWriter<TCHAR, PrintPolicy>>& Writer, const FDiagnosticSink& Diagnostics)
		{
			Writer->WriteArrayStart(TEXT("diagnostics"));
			for (const FDiagnostic& Diagnostic : Diagnostics.GetDiagnostics())
			{
				WriteDiagnosticObject(Writer, Diagnostic);
			}
			Writer->WriteArrayEnd();
		}

		void PublishStatus()
		{
			FString Text;
			const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Text);
			Writer->WriteObjectStart();
			Writer->WriteValue(TEXT("protocol"), BridgeProtocolVersion);
			Writer->WriteValue(TEXT("pid"), static_cast<int32>(FPlatformProcess::GetCurrentProcessId()));
			Writer->WriteValue(TEXT("project"), FApp::GetProjectName());
			Writer->WriteValue(TEXT("projectDir"), FPaths::ConvertRelativePathToFull(FPaths::ProjectDir()));
			Writer->WriteValue(TEXT("engineDir"), FPaths::ConvertRelativePathToFull(FPaths::EngineDir()));

			const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("DreamFX"));
			Writer->WriteValue(TEXT("pluginVersion"),
				Plugin.IsValid() ? Plugin->GetDescriptor().VersionName : TEXT("unknown"));

			// A long build blocks the game thread, so the heartbeat stops during it. Saying *what* is
			// running lets a client tell "busy for 40 seconds" from "died 40 seconds ago" -- without
			// this the only safe read of a stale heartbeat is "dead", and every real build would look
			// like a crash.
			Writer->WriteValue(TEXT("busy"), GBusy);
			if (GBusy)
			{
				Writer->WriteValue(TEXT("busyAction"), GBusyAction);
			}
			if (!GLastResult.IsEmpty())
			{
				Writer->WriteValue(TEXT("lastResult"), GLastResult);
			}
			Writer->WriteValue(TEXT("heartbeatUtc"), FDateTime::UtcNow().ToIso8601());
			Writer->WriteObjectEnd();
			Writer->Close();

			WriteFileAtomically(StatusPath(), Text);
			GLastHeartbeat = FPlatformTime::Seconds();
		}

		UObject* LoadAsset(const FString& AssetPath)
		{
			if (AssetPath.IsEmpty())
			{
				return nullptr;
			}
			return FSoftObjectPath(AssetPath).TryLoad();
		}

		/** One request's outcome, before it is serialised. */
		struct FActionResult
		{
			bool bOk = false;
			FString Message;
			FString OutputPath;
			FDiagnosticSink Diagnostics;

			/**
			 * An action's own result object, written under `PayloadField` beside the common fields.
			 *
			 * The common envelope (ok, message, outputPath, diagnostics) is what every client reads; an
			 * action that has more to say than that puts it in one nested object, so the envelope stays
			 * the same shape for every action and a client that does not know the action ignores it.
			 */
			FString PayloadField;
			TSharedPtr<FJsonObject> Payload;
			int32 OutlineBudget = 0;
		};

		FActionResult Fail(const FString& Message)
		{
			FActionResult Result;
			Result.bOk = false;
			Result.Message = Message;
			return Result;
		}

		FActionResult Succeed(const FString& Message)
		{
			FActionResult Result;
			Result.bOk = true;
			Result.Message = Message;
			return Result;
		}

		FActionResult RunGenerate(const FString& SourceFile, bool bVerifyOnly, bool bStrictGpu)
		{
			if (SourceFile.IsEmpty() || !FPaths::FileExists(SourceFile))
			{
				return Fail(FString::Printf(TEXT("No such source file: '%s'."), *SourceFile));
			}

			FGenerateOptions Options;
			Options.bSave = !bVerifyOnly;
			Options.bVerifyOnly = bVerifyOnly;
			// An explicit request, unlike a save: the caller asked for this specific file to be built
			// now, and "nothing happened, it was already current" is not a useful answer to that.
			Options.bForce = !bVerifyOnly;

			FActionResult Result;

			// A .dfe generates nothing of its own -- it is merged into its host by copy (R3) -- so
			// building one would report a failure for a file that is not broken. Parsing it still
			// catches a syntax error here rather than in whatever .dfs pulls it in.
			EDocumentKind Kind = EDocumentKind::System;
			FParser::DocumentKindFromExtension(FPaths::GetExtension(SourceFile), Kind);

			if (Kind == EDocumentKind::Emitter)
			{
				FDocument Document;
				Result.bOk = FParser::ParseFile(SourceFile, Document, Result.Diagnostics);
				Result.Message = Result.bOk
					? TEXT("Parsed. A .dfe generates no asset of its own; build the system that references it.")
					: TEXT("Parse failed.");
				return Result;
			}

			if (Kind == EDocumentKind::System && !bVerifyOnly)
			{
				Options.bStrictGpu = bStrictGpu;
				Options.CompileReport = MakeShared<FCompileValidationReport>();
				Options.CompileReport->bStrictGpu = bStrictGpu;
			}
			const FGenerateResult Generated = FEditorGeneration::GenerateFromFile(SourceFile, Options, Result.Diagnostics);
			if (Options.CompileReport)
			{
				Result.PayloadField = TEXT("compile");
				Result.Payload = Options.CompileReport->ToJson();
			}
			Result.bOk = Generated.bSucceeded;
			Result.Message = Generated.bSkipped ? TEXT("Already up to date.")
				: Generated.bDrifted ? TEXT("The asset has drifted from its source.")
				: Generated.bSucceeded ? (bVerifyOnly ? TEXT("Verified.") : TEXT("Built."))
				: TEXT("Failed.");
			return Result;
		}

		/**
		 * `pull`: asset values back into a .dfs, from the running editor.
		 *
		 * Two modes, chosen by whether the request carries `text`:
		 *
		 *   * with `text` -- the client's buffer, possibly unsaved and newer than the file. The text is
		 *     pulled in memory and handed back as `newText`; the source file is NEVER written, because
		 *     the buffer is the client's and saving it is the client's decision (it may hold edits the
		 *     file does not, and writing the file under an editor that has it open would fight it).
		 *     `apply` here only records the baseline: it is the client promising to put `newText` into
		 *     its buffer.
		 *   * without -- the same thing the command line does: `apply` rewrites the file, with a backup.
		 *
		 * Either way the system is the one in this process (PullBuffer resolves it with no override, and
		 * loading an asset that is already open returns the object in memory), so a value tuned in the
		 * Niagara editor and not yet saved is the value read. The baseline is the file the command line
		 * uses, so the two entry points agree about which values the text has already settled.
		 */
		FActionResult RunPull(const TSharedPtr<FJsonObject>& Request, const FString& SourceFile, const FString& AssetPath)
		{
			if (SourceFile.IsEmpty())
			{
				return Fail(TEXT("pull needs 'sourceFile'."));
			}

			// Only a system document has values to pull: a .dfe is merged into its host by copy, so there
			// is no asset of its own to compare it against.
			EDocumentKind Kind = EDocumentKind::System;
			if (!FParser::DocumentKindFromExtension(FPaths::GetExtension(SourceFile), Kind) || Kind != EDocumentKind::System)
			{
				return Fail(FString::Printf(
					TEXT("pull reads a .dfs (a system) and the Niagara system it names; '%s' is not one."), *SourceFile));
			}

			FString Text;
			const bool bHasText = Request->TryGetStringField(TEXT("text"), Text);
			if (!bHasText && !FPaths::FileExists(SourceFile))
			{
				return Fail(FString::Printf(TEXT("No such source file: '%s'."), *SourceFile));
			}

			FPullOptions Options;
			Options.AssetOverride = AssetPath;
			Request->TryGetBoolField(TEXT("structure"), Options.bStructure);
			Request->TryGetBoolField(TEXT("apply"), Options.bApply);

			FActionResult Result;
			FPullResult Pulled;
			FString NewText;
			if (bHasText)
			{
				// A preview of a buffer has to show the text, whether or not the client applies it.
				Options.bPreviewText = true;
				Pulled = FPuller::PullBuffer(SourceFile, Text, Options, Result.Diagnostics, NewText);
			}
			else
			{
				Pulled = FPuller::PullFile(SourceFile, Options, Result.Diagnostics);
			}

			Result.bOk = Pulled.bSucceeded;
			const bool bChanged = bHasText ? (Pulled.bSucceeded && NewText != Text) : Pulled.bWroteFile;

			// One line for a status bar; the counts are in the `pull` object.
			if (!Pulled.bSucceeded)
			{
				Result.Message = TEXT("Pull failed; see the diagnostics.");
			}
			else
			{
				TArray<FString> Parts;
				Parts.Add(Pulled.Changed > 0
					? FString::Printf(TEXT("%d value(s) differ"), Pulled.Changed)
					: FString(TEXT("No value differs")));
				if (Pulled.Added > 0 || Pulled.Removed > 0)
				{
					Parts.Add(FString::Printf(TEXT("%d statement(s) added, %d removed"), Pulled.Added, Pulled.Removed));
				}
				if (Pulled.Withheld > 0)
				{
					Parts.Add(FString::Printf(TEXT("%d withheld (text is newer)"), Pulled.Withheld));
				}
				if (Pulled.StructureRefused > 0)
				{
					Parts.Add(FString::Printf(TEXT("%d structure difference(s) not written"), Pulled.StructureRefused));
				}
				if (Pulled.Unaddressable > 0)
				{
					Parts.Add(FString::Printf(TEXT("%d stack(s) not addressed"), Pulled.Unaddressable));
				}
				Result.Message = FString::Join(Parts, TEXT("; "));
				if (!Options.bApply)
				{
					Result.Message += TEXT(" (preview)");
				}
				else if (bHasText)
				{
					Result.Message += TEXT(" (baseline recorded)");
				}
				else
				{
					Result.Message += Pulled.bWroteFile ? TEXT(" (file written)") : TEXT(" (file unchanged)");
				}
			}

			const TSharedPtr<FJsonObject> Pull = MakeShared<FJsonObject>();
			Pull->SetBoolField(TEXT("changed"), bChanged);
			if (bHasText)
			{
				Pull->SetStringField(TEXT("newText"), NewText);
			}
			Pull->SetNumberField(TEXT("edits"), Pulled.Edits);
			Pull->SetNumberField(TEXT("compared"), Pulled.Compared);
			Pull->SetNumberField(TEXT("changedValues"), Pulled.Changed);
			Pull->SetNumberField(TEXT("undeclared"), Pulled.Undeclared);
			Pull->SetNumberField(TEXT("unwritable"), Pulled.Unwritable);
			Pull->SetNumberField(TEXT("unaddressable"), Pulled.Unaddressable);
			Pull->SetNumberField(TEXT("withheld"), Pulled.Withheld);
			Pull->SetNumberField(TEXT("added"), Pulled.Added);
			Pull->SetNumberField(TEXT("removed"), Pulled.Removed);
			Pull->SetNumberField(TEXT("structureRefused"), Pulled.StructureRefused);
			Pull->SetBoolField(TEXT("baselineUsed"), Pulled.bBaselineUsed);
			Pull->SetBoolField(TEXT("baselineWritten"), Pulled.bBaselineWritten);
			Pull->SetBoolField(TEXT("wroteFile"), Pulled.bWroteFile);
			Pull->SetStringField(TEXT("reportPath"), Pulled.ReportPath);
			TArray<TSharedPtr<FJsonValue>> Report;
			for (const FString& Line : Pulled.Report)
			{
				Report.Add(MakeShared<FJsonValueString>(Line));
			}
			Pull->SetArrayField(TEXT("report"), Report);

			Result.PayloadField = TEXT("pull");
			Result.Payload = Pull;
			return Result;
		}

		FActionResult Dispatch(const TSharedPtr<FJsonObject>& Request)
		{
			if (!IsInGameThread())
			{
				return Fail(TEXT("Dispatch DreamFX requests on the editor game thread."));
			}
			static bool bDispatching = false;
			if (bDispatching)
			{
				return Fail(TEXT("Another DreamFX request is running. Read the current state before retrying."));
			}
			TGuardValue<bool> Guard(bDispatching, true);

			if (Request->HasField(TEXT("protocol")) && (!Request->HasTypedField<EJson::Number>(TEXT("protocol"))
				|| Request->GetNumberField(TEXT("protocol")) != BridgeProtocolVersion))
			{
				return Fail(TEXT("Unsupported Bridge protocol. Use protocol 1."));
			}
			if (Request->HasField(TEXT("requestId")) && !Request->HasTypedField<EJson::String>(TEXT("requestId")))
			{
				return Fail(TEXT("requestId must be a string."));
			}
			FString Action;
			if (!Request->HasTypedField<EJson::String>(TEXT("action")) || !Request->TryGetStringField(TEXT("action"), Action)
				|| Action.TrimStartAndEnd().IsEmpty())
			{
				return Fail(TEXT("The request has no valid 'action'."));
			}

			// Do not reinterpret a native scope as the legacy 'all' build switch. Pass the whole
			// request (including unsaved buffers and review identities) to the native service.
			if (IsNativeAction(Action))
			{
				if (Request->HasField(TEXT("strictGpu")))
				{
					return Fail(TEXT("strictGpu requires a single .dfs build with a rendering RHI."));
				}
				const TSharedRef<FJsonObject> NativeRequest = Request.ToSharedRef();
				if (Request->HasField(TEXT("nativeApply")) && !Request->HasTypedField<EJson::Boolean>(TEXT("nativeApply")))
				{
					return Fail(TEXT("nativeApply must be a JSON boolean."));
				}
				if (IsNativeWrite(NativeRequest) && (!Request->HasField(TEXT("nativeApply"))
					|| !Request->GetBoolField(TEXT("nativeApply"))))
				{
					return Fail(TEXT("Native writes require explicit nativeApply=true and the action's review checks."));
				}

				FActionResult Result;
				Result.PayloadField = TEXT("native");
				Result.Payload = MakeShared<FJsonObject>();
				FString Error;
				Result.bOk = RunNativeAction(NativeRequest, Result.Payload.ToSharedRef(), Error);
				if (Result.bOk && Action == TEXT("outline"))
				{
					Result.OutlineBudget = 16384;
					Request->TryGetNumberField(TEXT("budgetBytes"), Result.OutlineBudget);
				}
				Result.Message = Result.bOk ? Action + TEXT(" completed.")
					: Error.IsEmpty() ? Action + TEXT(" failed.") : Error;
				return Result;
			}
			if (Request->HasField(TEXT("nativeApply")))
			{
				return Fail(TEXT("nativeApply is restricted to recognized native actions."));
			}

			FString SourceFile, AssetPath, Scope;
			Request->TryGetStringField(TEXT("sourceFile"), SourceFile);
			Request->TryGetStringField(TEXT("assetPath"), AssetPath);
			Request->TryGetStringField(TEXT("scope"), Scope);

			bool bStrictGpu = false;
			if (Request->HasField(TEXT("strictGpu")))
			{
				if (!Request->HasTypedField<EJson::Boolean>(TEXT("strictGpu")))
				{
					return Fail(TEXT("strictGpu must be a JSON boolean."));
				}
				bStrictGpu = Request->GetBoolField(TEXT("strictGpu"));
				if (bStrictGpu && (Action != TEXT("build") || Scope == TEXT("all")
					|| !FPaths::GetExtension(SourceFile).Equals(TEXT("dfs"), ESearchCase::IgnoreCase)))
				{
					return Fail(TEXT("strictGpu requires a single .dfs build with a rendering RHI."));
				}
			}

			if (Action == TEXT("ping"))
			{
				return Succeed(TEXT("alive"));
			}

			if (Action == TEXT("build") || Action == TEXT("verify"))
			{
				const bool bVerifyOnly = Action == TEXT("verify");
				if (Scope == TEXT("all"))
				{
					if (bVerifyOnly)
					{
						const FVerifyBatchResult Verified = FDreamFXCommands::VerifyAllSources();
						FActionResult Result;
						Result.bOk = Verified.IsSuccessful();
						Result.Message = FString::Printf(TEXT("Verified %d source(s): %d drifted, %d failed."),
							Verified.Checked, Verified.Drifted, Verified.Failed);
						Result.Diagnostics.Append(Verified.Diagnostics);
						LogDiagnostics(Result.Diagnostics);
						return Result;
					}
					// Through the watcher's queue rather than a loop here. The queue is what carries
					// the module-before-emitter-before-system ordering and the bulk-batch gate, and it
					// runs across ticks so the editor stays responsive -- which also means the result
					// is not knowable yet, and saying so is better than blocking the caller for
					// minutes or inventing an answer.
					const int32 Queued = FSourceWatcher::QueueAllSources(/*bAnnounceSuccess=*/true);
					return Succeed(FString::Printf(
						TEXT("Queued %d source file(s); the editor reports the result when the batch drains."), Queued));
				}
				return RunGenerate(SourceFile, bVerifyOnly, bStrictGpu);
			}

			if (Action == TEXT("decompile"))
			{
				UObject* Asset = LoadAsset(AssetPath);
				if (Asset == nullptr)
				{
					return Fail(FString::Printf(TEXT("Could not load '%s'."), *AssetPath));
				}
				const FAssetExportResult Exported = FDreamFXCommands::ExportAsset(Asset);
				FActionResult Result;
				Result.bOk = Exported.bSucceeded;
				Result.Message = Exported.Message;
				Result.OutputPath = Exported.OutputPath;
				Result.Diagnostics.Append(Exported.Diagnostics);
				return Result;
			}

			if (Action == TEXT("adopt"))
			{
				UNiagaraSystem* System = Cast<UNiagaraSystem>(LoadAsset(AssetPath));
				if (System == nullptr)
				{
					return Fail(FString::Printf(TEXT("Could not load a Niagara system at '%s'."), *AssetPath));
				}
				// The confirmation dialog is skipped -- a request from another editor already is the
				// confirmation, and a modal nobody is looking at would hang the bridge. The refusals
				// behind it are not skipped: those are correctness gates, not prompts.
				FDreamFXCommands::AdoptSystem(System, /*bSkipConfirmation=*/true);
				return Succeed(TEXT("Adopt requested; the editor reports the outcome."));
			}

			if (Action == TEXT("openAsset"))
			{
				UObject* Asset = LoadAsset(AssetPath);
				if (Asset == nullptr)
				{
					return Fail(FString::Printf(TEXT("Could not load '%s'."), *AssetPath));
				}
				if (GEditor == nullptr)
				{
					return Fail(TEXT("No editor to open it in."));
				}
				GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->OpenEditorForAsset(Asset);
				return Succeed(FString::Printf(TEXT("Opened '%s'."), *AssetPath));
			}

			if (Action == TEXT("revealSource"))
			{
				UObject* Asset = LoadAsset(AssetPath);
				if (Asset == nullptr)
				{
					return Fail(FString::Printf(TEXT("Could not load '%s'."), *AssetPath));
				}
				FDreamFXCommands::OpenSource(Asset);
				return Succeed(TEXT("Opened the source recorded in the asset's provenance stamp."));
			}

			if (Action == TEXT("refreshIndex"))
			{
				FString Destination;
				FString Out;
				Request->TryGetStringField(TEXT("outputPath"), Out);

				// Never probes. Measured the hard way: probing walks the module graphs, and
				// `/Niagara/Modules/Masks/ConeMask` sends UNiagaraGraph::ReferencesStaticVariable
				// into unbounded recursion -- 81 frames deep and then EXCEPTION_STACK_OVERFLOW,
				// which is not catchable and takes the whole process with it. Serving that request
				// over the bridge killed this editor outright, along with whatever was unsaved in it.
				//
				// The resume machinery that makes `dfx index` survive this is not applicable here.
				// It works by recording the module about to be probed, dying, and being *restarted*
				// by dfx.ps1, which then quarantines it. There is no supervisor to restart an editor,
				// and a quarantine list from an earlier run is no guarantee either: a new engine or a
				// new content pack can add a landmine that no list knows about yet.
				//
				// So the split is by which process is allowed to die. The CLI's is expendable and
				// supervised; the author's editor is neither. The cheap half is served here and the
				// caller is told plainly where the other half lives.
				const int32 Code = FIndexExport::Run(Out, /*bSkipInputs=*/true,
					/*bRetryQuarantined=*/false, Destination);
				return Code == 0
					? Succeed(FString::Printf(
						TEXT("Module list written to '%s'. Input signatures were not probed: probing can crash this editor, so it is a `dfx index` job."),
						*Destination))
					: Fail(FString::Printf(TEXT("Index export failed (%d)."), Code));
			}

			if (Action == TEXT("pull"))
			{
				// A malformed buffer must not select file mode. UE accepts some strings and
				// numbers as booleans, so check the JSON type before interpreting 'apply'.
				if ((Request->HasField(TEXT("text")) && !Request->HasTypedField<EJson::String>(TEXT("text")))
					|| (Request->HasField(TEXT("apply")) && !Request->HasTypedField<EJson::Boolean>(TEXT("apply")))
					|| (Request->HasField(TEXT("structure")) && !Request->HasTypedField<EJson::Boolean>(TEXT("structure"))))
				{
					return Fail(TEXT("pull expects a string text buffer and JSON booleans for apply and structure."));
				}
				return RunPull(Request, SourceFile, AssetPath);
			}

			// Never silent. A client that asked for something this build does not have needs to be
			// told so, not left waiting for a response that is never coming.
			return Fail(FString::Printf(TEXT("Unknown action '%s' in this DreamFX build."), *Action));
		}

		template <typename PrintPolicy>
		FString FormatResponse(const FString& RequestId, const FActionResult& Result, double DurationMs)
		{
			FString Text;
			const auto Writer = TJsonWriterFactory<TCHAR, PrintPolicy>::Create(&Text);
			Writer->WriteObjectStart();
			Writer->WriteValue(TEXT("protocol"), BridgeProtocolVersion);
			Writer->WriteValue(TEXT("requestId"), RequestId);
			Writer->WriteValue(TEXT("ok"), Result.bOk);
			Writer->WriteValue(TEXT("durationMs"), static_cast<int32>(DurationMs));
			Writer->WriteValue(TEXT("message"), Result.Message);
			if (!Result.OutputPath.IsEmpty()) { Writer->WriteValue(TEXT("outputPath"), Result.OutputPath); }
			WriteDiagnosticsArray(Writer, Result.Diagnostics);
			if (Result.Payload.IsValid() && !Result.PayloadField.IsEmpty())
			{
				FJsonSerializer::Serialize(MakeShared<FJsonValueObject>(Result.Payload), Result.PayloadField,
					Writer, /*bCloseWriter=*/false);
			}
			Writer->WriteObjectEnd();
			Writer->Close();

			return Text;
		}

		FString SerializeResponse(const FString& RequestId, const FActionResult& Result, double DurationMs)
		{
			if (!Result.OutlineBudget || !Result.Payload)
			{
				return FormatResponse<TPrettyJsonPrintPolicy<TCHAR>>(RequestId, Result, DurationMs);
			}
			using FCompact = TCondensedJsonPrintPolicy<TCHAR>;
			auto Encode = [&]() { return FormatResponse<FCompact>(RequestId, Result, DurationMs); };
			if (!FitOutlinePage(Result.Payload.ToSharedRef(), [&]()
			{
				const FString Encoded = Encode();
				return !Encoded.IsEmpty() && FTCHARToUTF8(*Encoded).Length() <= Result.OutlineBudget;
			}))
			{
				return FormatResponse<FCompact>(RequestId,
					Fail(TEXT("Increase budgetBytes to fit one complete scope and the Bridge response.")), DurationMs);
			}
			return Encode();
		}

		void RespondTo(const FString& RequestId, const FActionResult& Result, double DurationMs)
		{
			const FString Text = SerializeResponse(RequestId, Result, DurationMs);
			WriteFileAtomically(FPaths::Combine(ResponsesDir(), RequestId + TEXT(".json")), Text);

			// A native result carries its own details. Browsing an outline must not erase
			// outstanding source diagnostics or create the build diagnostics database.
			if (Result.PayloadField == TEXT("native")) { return; }

			// Also published standalone, so a client that was not the one who asked -- or one that
			// reconnected after the response was consumed -- can still show what the last run found.
			// One row per diagnostic in fx.db (Plan/DreamSource 13.3), replacing the old diagnostics.json.
			TArray<FDreamFXDatabase::FDiagnosticRow> Rows;
			for (const FDiagnostic& Diagnostic : Result.Diagnostics.GetDiagnostics())
			{
				FDreamFXDatabase::FDiagnosticRow& Row = Rows.AddDefaulted_GetRef();
				Row.File = Diagnostic.File;
				const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> RowWriter =
					TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Row.Json);
				WriteDiagnosticObject(RowWriter, Diagnostic);
				RowWriter->Close();
			}
			FDreamFXDatabase::WriteDiagnostics(FDreamFXPaths::GetFXDatabasePath(), Rows, FDateTime::UtcNow().ToIso8601());
		}

		/**
		 * Discards a request that was written while nobody was listening.
		 *
		 * A request waits on disk when the editor is closed -- that is the point of using files. What
		 * must not happen is executing it later: by then the client has long since timed out, fallen
		 * back to the CLI and moved on, so the work is nobody's. Measured: three requests sent to an
		 * editor that had already exited sat in the queue, and the next editor to start would have
		 * served all three. For `openAsset` that is three surprise windows. For `build` it is package
		 * writes at startup that no one asked for.
		 *
		 * The cutoff is this service's own start time rather than an age limit, because age is the
		 * wrong question: a request queued behind a five-minute build is old and still wanted. "Was
		 * anyone listening when it was written" is the actual condition, and it needs no constant.
		 */
		bool IsAbandoned(const FString& RequestPath)
		{
			const FDateTime Written = IFileManager::Get().GetTimeStamp(*RequestPath);
			return Written != FDateTime::MinValue() && Written < GListeningSince;
		}

		void ServeOneRequest(const FString& RequestPath)
		{
			FString Text;
			if (!FFileHelper::LoadFileToString(Text, *RequestPath))
			{
				// Most likely still being written. Left alone; the next poll picks it up.
				return;
			}

			TSharedPtr<FJsonObject> Request;
			const bool bParsed = ParseRequestObject(Text, Request);

			FString RequestId;
			if (bParsed)
			{
				Request->TryGetStringField(TEXT("requestId"), RequestId);
			}
			// Only a single filename component may select the response in this mailbox.
			const bool bInvalidId = (!RequestId.IsEmpty() && !FPaths::ValidatePath(RequestId))
				|| RequestId.Contains(TEXT("/")) || RequestId.Contains(TEXT("\\")) || RequestId.Contains(TEXT(":"))
				|| RequestId == TEXT("..") || RequestId == TEXT(".");
			if (RequestId.IsEmpty() || bInvalidId)
			{
				// Fall back to the file name so even a malformed request gets an answer somewhere the
				// client can find it.
				RequestId = FPaths::GetBaseFilename(RequestPath);
			}

			// Deleted before it is served, never after. A request that crashes the editor would
			// otherwise be replayed on every start -- the same shape as the DirectoryWatcher rebuild
			// storm this project has already been bitten by once.
			if (!IFileManager::Get().Delete(*RequestPath, /*RequireExists=*/true))
			{
				// A read-only request would otherwise replay on every poll.
				return;
			}

			const double StartedAt = FPlatformTime::Seconds();
			FActionResult Result;

			if (bInvalidId)
			{
				Result = Fail(TEXT("Invalid Bridge requestId. Use a single filename component."));
			}
			else if (!bParsed)
			{
				Result = Fail(TEXT("The request is not valid JSON."));
			}
			else
			{
				int32 Protocol = 0;
				Request->TryGetNumberField(TEXT("protocol"), Protocol);
				if (Protocol != BridgeProtocolVersion)
				{
					Result = Fail(FString::Printf(
						TEXT("Protocol %d is not understood; this editor speaks %d. Update the DreamFXLang extension or the plugin so the two match."),
						Protocol, BridgeProtocolVersion));
				}
				else
				{
					FString Action;
					Request->TryGetStringField(TEXT("action"), Action);

					GBusy = true;
					GBusyAction = Action;
					PublishStatus();

					Result = Dispatch(Request);

					GBusy = false;
					GBusyAction.Reset();
				}
			}

			const double DurationMs = (FPlatformTime::Seconds() - StartedAt) * 1000.0;
			GLastResult = FString::Printf(TEXT("%s (%s)"),
				Result.bOk ? TEXT("ok") : TEXT("failed"), *Result.Message);

			RespondTo(RequestId, Result, DurationMs);
			PublishStatus();

			UE_LOG(LogDreamFX, Display, TEXT("Bridge: %s -> %s in %.0f ms."),
				*RequestId, Result.bOk ? TEXT("ok") : TEXT("failed"), DurationMs);
		}

		bool Tick(float /*DeltaTime*/)
		{
			TArray<FString> Requests;
			IFileManager::Get().FindFiles(Requests, *(RequestsDir() / TEXT("*.json")), /*Files=*/true, /*Directories=*/false);

			if (Requests.Num() > 0)
			{
				// Oldest first, so a client that fired two requests gets them in the order it sent
				// them. The names carry a timestamp precisely so this is a sort and not a guess.
				Requests.Sort();
				for (const FString& Name : Requests)
				{
					const FString RequestPath = FPaths::Combine(RequestsDir(), Name);
					if (IsAbandoned(RequestPath))
					{
						IFileManager::Get().Delete(*RequestPath);
						UE_LOG(LogDreamFX, Display,
							TEXT("Bridge: discarded '%s' -- written before this editor started listening, so whoever sent it has already given up."),
							*Name);
						continue;
					}
					ServeOneRequest(RequestPath);
				}
			}
			else if (FPlatformTime::Seconds() - GLastHeartbeat > HeartbeatSeconds)
			{
				PublishStatus();
			}

			return true;
		}
	}

	FString FBridgeService::GetBridgeDirectory()
	{
		return BridgeDir();
	}

	FString FBridgeService::ExecuteRequest(const TSharedPtr<FJsonObject>& Request)
	{
		FString RequestId;
		if (Request.IsValid()) { Request->TryGetStringField(TEXT("requestId"), RequestId); }
		const double Start = FPlatformTime::Seconds();
		const FActionResult Result = Request.IsValid() ? Dispatch(Request) : Fail(TEXT("The request is not valid JSON."));
		return SerializeResponse(RequestId, Result, (FPlatformTime::Seconds() - Start) * 1000.0);
	}
	void FBridgeService::Register()
	{
		IFileManager& Files = IFileManager::Get();
		Files.MakeDirectory(*RequestsDir(), /*Tree=*/true);
		Files.MakeDirectory(*ResponsesDir(), /*Tree=*/true);

		// Responses left by a previous session are answers nobody is waiting for any more, and a
		// client that reconnects and finds one would act on a stale result.
		TArray<FString> Stale;
		Files.FindFiles(Stale, *(ResponsesDir() / TEXT("*.json")), true, false);
		for (const FString& Name : Stale)
		{
			Files.Delete(*FPaths::Combine(ResponsesDir(), Name));
		}

		GBusy = false;
		GLastResult.Reset();
		// Stamped before the first poll, so anything already in the queue is recognised as having been
		// written to a room with nobody in it.
		GListeningSince = FDateTime::UtcNow();
		PublishStatus();

		GTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateStatic(&Tick), PollSeconds);

		UE_LOG(LogDreamFX, Display, TEXT("Bridge listening in '%s'."), *BridgeDir());
	}

	void FBridgeService::Unregister()
	{
		if (GTickerHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(GTickerHandle);
			GTickerHandle.Reset();
		}

		// The heartbeat is how a client tells a running editor from a closed one, and a file that
		// simply stops being updated is indistinguishable from one whose editor hung. Deleting it says
		// "gone" in a way a timeout cannot: the client falls back to the CLI immediately instead of
		// waiting out its liveness window first.
		IFileManager::Get().Delete(*StatusPath());
	}
}
