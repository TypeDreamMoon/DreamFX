#include "Native/DreamFXNativeService.h"

#include "Dom/JsonObject.h"
#include "Native/DreamFXAssetBatch.h"
#include "Native/DreamFXCapabilities.h"
#include "Native/DreamFXChannel.h"
#include "Native/DreamFXGraphs.h"
#include "Native/DreamFXNativeScopes.h"
#include "Native/DreamFXReviewMirror.h"
#include "Native/DreamFXObservation.h"
#include "Native/DreamFXScopes.h"
#include "Native/DreamFXScopeSchema.h"
#include "Native/DreamFXStandalone.h"
#include "Native/DreamFXStateless.h"
#include "Native/DreamFXSupport.h"
#include "Misc/PackageName.h"
#include "Schema/DreamFXSettings.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/UObjectGlobals.h"

namespace UE::DreamFX::Editor
{
	namespace NativeDispatch
	{
		using FHandler = bool (*)(const TSharedRef<FJsonObject>&, const TSharedRef<FJsonObject>&, FString&);
		enum class EMode { Read, Write, Stateless, Capture };
		struct FEntry { const TCHAR* Name; FHandler Handler; EMode Mode = EMode::Read; };

		bool Scope(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error)
		{
			const bool bSource = Request->HasField(TEXT("source"));
			if (bSource == Request->HasField(TEXT("asset")))
			{
				Error = TEXT("Specify exactly one target: source or asset.");
				return false;
			}
			const FString Action = Request->GetStringField(TEXT("action"));
			const bool bAssetEdit = !bSource && (Action == TEXT("previewEdit") || Action == TEXT("applyEdit"));
			if (Request->HasField(TEXT("target")))
			{
				FString Target;
				if (!bAssetEdit || !Request->HasTypedField<EJson::String>(TEXT("target"))
					|| !Request->TryGetStringField(TEXT("target"), Target) || (Target != TEXT("native") && Target != TEXT("transient")))
				{
					Error = TEXT("target is reserved for native or transient asset edits.");
					return false;
				}
			}
			if (Request->HasField(TEXT("text")) || Request->HasField(TEXT("sourceFile"))
				|| Request->HasField(TEXT("apply")) || Request->HasField(TEXT("allowLossyRebuild")))
			{
				Error = TEXT("Legacy fields cannot be mixed with native scopes. Use source with buffer and bufferRevision for unsaved text.");
				return false;
			}
			if ((bSource && Action == TEXT("saveSelected")) || (!bSource && (Action == TEXT("undoEdit") || Action == TEXT("redoEdit"))))
			{
				Error = TEXT("saveSelected requires an asset. undoEdit and redoEdit require a source.");
				return false;
			}
			FString Path;
			const TCHAR* Field = bSource ? TEXT("source") : TEXT("asset");
			if (!Request->HasTypedField<EJson::String>(Field) || !Request->TryGetStringField(Field, Path) || Path.TrimStartAndEnd().IsEmpty())
			{
				Error = TEXT("The target must be a non-empty path.");
				return false;
			}
			if (!bSource && (Request->HasField(TEXT("buffer")) || Request->HasField(TEXT("bufferRevision"))))
			{
				Error = TEXT("A buffer belongs to a source, not an asset.");
				return false;
			}
			// The public transport also accepts package-only addresses for reads. An edit
			// and its selection must carry the full canonical object path returned by the read.
			if (!bSource && (Action == TEXT("outline") || Action == TEXT("readScope") || Action == TEXT("schema"))
				&& !Path.Contains(TEXT(".")) && FPackageName::IsValidLongPackageName(Path, true))
			{
				Request->SetStringField(Field, Path + TEXT(".") + FPackageName::GetShortName(Path));
			}
			if (Action == TEXT("schema")) { return RunScopeSchemaAction(Request, Result, Error); }
			return bSource ? RunSourceScope(Request, Result, Error) : RunNativeScope(Request, Result, Error);
		}

		const FEntry* Find(const FString& Action)
		{
			static const FEntry Routes[] = {
				{ TEXT("capabilities"), &RunCapabilityAction },
				{ TEXT("settingsSchema"), &RunSettingsAction },
				{ TEXT("outline"), &Scope },
				{ TEXT("readScope"), &Scope },
				{ TEXT("schema"), &Scope },
				{ TEXT("compile"), &RunObservationAction },
				{ TEXT("preview"), &RunObservationAction, EMode::Capture },
				{ TEXT("visualDiff"), &RunObservationAction, EMode::Capture },
				{ TEXT("previewEdit"), &Scope },
				{ TEXT("applyEdit"), &Scope, EMode::Write },
				{ TEXT("undoEdit"), &Scope, EMode::Write },
				{ TEXT("redoEdit"), &Scope, EMode::Write },
				{ TEXT("saveSelected"), &Scope, EMode::Write },
				{ TEXT("reviewMirror"), &RunMirrorAction, EMode::Write },
				{ TEXT("graphOutline"), &RunGraphAction },
				{ TEXT("readGraph"), &RunGraphAction },
				{ TEXT("restoreGraphs"), &RunGraphAction, EMode::Write },
				{ TEXT("stateless"), &RunStatelessAction, EMode::Stateless },
				{ TEXT("previewAssetBatch"), &RunAssetBatchAction },
				{ TEXT("createAssetBatch"), &RunAssetBatchAction, EMode::Write },
				{ TEXT("readSupport"), &RunSupportAction },
				{ TEXT("previewSupport"), &RunSupportAction },
				{ TEXT("createSupport"), &RunSupportAction, EMode::Write },
				{ TEXT("standaloneRead"), &RunStandaloneAction },
				{ TEXT("standaloneCreate"), &RunStandaloneAction, EMode::Write },
				{ TEXT("channelSchema"), &RunChannelAction },
				{ TEXT("channelRead"), &RunChannelAction },
				{ TEXT("channelPreview"), &RunChannelAction },
				{ TEXT("channelCreate"), &RunChannelAction, EMode::Write },
				{ TEXT("channelProbe"), &RunChannelAction },
				{ TEXT("channelPairPreview"), &RunChannelAction },
				{ TEXT("channelPairCreate"), &RunChannelAction, EMode::Write },
				{ TEXT("channelPairVerify"), &RunChannelAction }
			};
			for (const auto& Route : Routes)
			{
				if (Action.Equals(Route.Name, ESearchCase::CaseSensitive)) { return &Route; }
			}
			return nullptr;
		}
	}

	bool ParseRequestObject(const FString& Text, TSharedPtr<FJsonObject>& Out)
	{
		Out.Reset();
		struct FScope
		{
			bool bObject = false;
			TSet<FString> Keys;
		};
		const auto Reader = TJsonReaderFactory<>::Create(Text);
		TArray<FScope> Stack;
		EJsonNotation Token;
		while (Reader->ReadNext(Token))
		{
			if (Token == EJsonNotation::Error) { return false; }
			if (Token == EJsonNotation::ObjectEnd || Token == EJsonNotation::ArrayEnd)
			{
				if (Stack.IsEmpty()) { return false; }
				Stack.Pop();
				continue;
			}
			if (!Stack.IsEmpty() && Stack.Last().bObject)
			{
				const FString& Key = Reader->GetIdentifier();
				if (Stack.Last().Keys.Contains(Key)) { return false; }
				Stack.Last().Keys.Add(Key);
			}
			if (Token == EJsonNotation::ObjectStart || Token == EJsonNotation::ArrayStart)
			{
				if (Stack.Num() >= 128) { return false; }
				Stack.AddDefaulted_GetRef().bObject = (Token == EJsonNotation::ObjectStart);
			}
		}
		return Stack.IsEmpty() && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Out) && Out.IsValid();
	}

	bool FitOutlinePage(const TSharedRef<FJsonObject>& Page, TFunctionRef<bool()> Fits)
	{
		const TArray<TSharedPtr<FJsonValue>>* Scopes = nullptr;
		int32 Offset = 0, Total = 0;
		if (!Page->TryGetArrayField(TEXT("scopes"), Scopes) || Scopes->IsEmpty()
			|| !Page->TryGetNumberField(TEXT("offset"), Offset) || Offset < 0
			|| !Page->TryGetNumberField(TEXT("total"), Total) || Total <= Offset
			|| Scopes->Num() > Total - Offset)
		{
			return false;
		}
		if (Fits()) { return true; }
		const auto Rows = *Scopes;
		auto SetCount = [&](int32 Count)
		{
			TArray<TSharedPtr<FJsonValue>> Kept;
			Kept.Append(Rows.GetData(), Count);
			Page->SetArrayField(TEXT("scopes"), MoveTemp(Kept));
			Page->SetNumberField(TEXT("nextOffset"), Offset + Count);
			if (Page->HasField(TEXT("truncated"))) { Page->SetBoolField(TEXT("truncated"), true); }
		};
		// All shorter prefixes require the same continuation fields. Trim whole
		// rows only. Never advance past a row that did not reach the client.
		int32 Best = 0, High = Rows.Num() - 1;
		while (Best < High)
		{
			const int32 Count = Best + (High - Best + 1) / 2;
			SetCount(Count);
			if (Fits()) { Best = Count; }
			else { High = Count - 1; }
		}
		if (Best == 0) { return false; }
		SetCount(Best);
		return true;
	}

	bool IsNativeAction(const FString& Action)
	{
		return NativeDispatch::Find(Action) != nullptr;
	}

	bool IsNativeWrite(const TSharedRef<FJsonObject>& Request)
	{
		FString Action;
		if (!Request->TryGetStringField(TEXT("action"), Action)) { return true; }
		const NativeDispatch::FEntry* Entry = NativeDispatch::Find(Action);
		if (!Entry) { return true; }
		if (Entry->Mode == NativeDispatch::EMode::Capture)
		{
			return Request->HasField(TEXT("saveFrames")) && (!Request->HasTypedField<EJson::Boolean>(TEXT("saveFrames"))
				|| Request->GetBoolField(TEXT("saveFrames")));
		}
		if (Entry->Mode == NativeDispatch::EMode::Stateless)
		{
			FString Op;
			if (!Request->TryGetStringField(TEXT("operation"), Op)) { return true; }
			return Op != TEXT("inspect") && Op != TEXT("validate") && Op != TEXT("schema") && Op != TEXT("previewCopy");
		}
		return Entry->Mode == NativeDispatch::EMode::Write;
	}

	bool RunNativeAction(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error)
	{
		Error.Reset();
		if (!IsInGameThread() || IsGarbageCollecting() || UE::IsSavingPackage())
		{
			Error = TEXT("Native actions require an idle game thread outside package saves and GC.");
			return false;
		}
		FString Name;
		Request->TryGetStringField(TEXT("action"), Name);
		const NativeDispatch::FEntry* Route = NativeDispatch::Find(Name);
		if (!Route)
		{
			Error = TEXT("Unknown native action. Use the exact action name.");
			return false;
		}
		static bool bRunning = false;
		if (bRunning) { Error = TEXT("Another native action is in progress."); return false; }
		TGuardValue<bool> Guard(bRunning, true);
		// Transport permission is checked by the driver/Bridge. Do not pass an authorization
		// flag from one transport through to an asset schema or nested action.
		TSharedRef<FJsonObject> Payload = MakeShared<FJsonObject>();
		Payload->Values = Request->Values;
		Payload->RemoveField(TEXT("nativeApply"));
		const bool bOk = Route->Handler(Payload, Result, Error);
		if (!bOk && Error.IsEmpty()) { Error = Name + TEXT(" failed."); }
		return bOk;
	}
}
