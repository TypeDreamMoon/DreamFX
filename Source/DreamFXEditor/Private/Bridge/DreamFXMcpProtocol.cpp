#include "Bridge/DreamFXMcpProtocol.h"

#include "Bridge/DreamFXBridgeService.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/App.h"
#include "Misc/EngineVersion.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Native/DreamFXNativeService.h"
#include "DynamicRHI.h"
#include "RHI.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "SourceFiles/DreamFXPaths.h"

namespace UE::DreamFX::Editor::Mcp
{
	// The HTTP surface is deliberately narrower than the local Bridge. Never dispatch
	// a verb or an output destination supplied inside args.
	struct FAction
	{
		const TCHAR* Name;
		const TCHAR* Native;
		bool bWrites;
		const TCHAR* Fields;
		const TCHAR* Required;
	};

	static const FAction Actions[] = {
		{ TEXT("capabilities"), TEXT("capabilities"), false, TEXT(""), TEXT("") },
		{ TEXT("outline"), TEXT("outline"), false, TEXT("asset source buffer bufferRevision scope offset budgetBytes"), TEXT("") },
		{ TEXT("read-scope"), TEXT("readScope"), false, TEXT("asset source buffer bufferRevision scope"), TEXT("scope") },
		{ TEXT("preview-edit"), TEXT("previewEdit"), false, TEXT("asset source buffer bufferRevision scope revision value target"), TEXT("scope revision value") },
		{ TEXT("apply-edit"), TEXT("applyEdit"), true, TEXT("asset source scope revision value target reviewId selected nativeApply"), TEXT("scope revision value reviewId selected nativeApply") },
		{ TEXT("undo-edit"), TEXT("undoEdit"), true, TEXT("source scope revision reviewId selected nativeApply"), TEXT("source scope revision reviewId selected nativeApply") },
		{ TEXT("redo-edit"), TEXT("redoEdit"), true, TEXT("source scope revision reviewId selected nativeApply"), TEXT("source scope revision reviewId selected nativeApply") },
		{ TEXT("save-selected"), TEXT("saveSelected"), true, TEXT("asset scope revision selected nativeApply"), TEXT("asset scope revision selected nativeApply") },
		{ TEXT("review-mirror"), TEXT("reviewMirror"), true, TEXT("asset nativeApply"), TEXT("asset nativeApply") },
	};

	int32 Authorize(const FString& Peer, const TMap<FString, TArray<FString>>& Headers, const FString& Token)
	{
		if (Peer != TEXT("127.0.0.1") && Peer != TEXT("::ffff:127.0.0.1")) { return 403; }
		const TArray<FString>* Values = nullptr;
		for (const auto& Pair : Headers)
		{
			if (Pair.Key.Equals(TEXT("Origin"), ESearchCase::IgnoreCase)) { return 403; }
			if (Pair.Key.Equals(TEXT("X-Dream-Token"), ESearchCase::IgnoreCase))
			{
				if (Values) { return 401; }
				Values = &Pair.Value;
			}
		}
		return !Token.IsEmpty() && Values && Values->Num() == 1
			&& (*Values)[0].Equals(Token, ESearchCase::CaseSensitive) ? 200 : 401;
	}

	// HTTPServer applies the first matching listener override. Check the effective
	// address before requesting a router, then independently check every peer.
	bool IsLoopbackConfig(uint32 Port, FString DefaultAddress, const TArray<FString>& Overrides)
	{
		for (FString Entry : Overrides)
		{
			Entry.ReplaceInline(TEXT("("), TEXT(""));
			Entry.ReplaceInline(TEXT(")"), TEXT(""));
			uint32 PortNumber = 0;
			if (FParse::Value(*Entry, TEXT("Port="), PortNumber) && Port == PortNumber)
			{
				FParse::Value(*Entry, TEXT("BindAddress="), DefaultAddress);
				break;
			}
		}
		return DefaultAddress == TEXT("127.0.0.1") || DefaultAddress.Equals(TEXT("localhost"), ESearchCase::IgnoreCase);
	}

	FString EncodeHttp(const FObject& Object)
	{
		FString Text;
		const auto Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
		return FJsonSerializer::Serialize(Object, Writer) ? Text : FString();
	}

	static bool Fits(const FObject& Object, int32 Budget)
	{
		const FString Text = EncodeHttp(Object);
		return !Text.IsEmpty() && FTCHARToUTF8(*Text).Length() <= Budget;
	}

	bool FitOutline(const FObject& Envelope, int32 Budget)
	{
		// Measure the exact GET /jobs/... response, including the echoed request ID,
		// UTF-8, escaping, metadata and any new nextOffset on a formerly final page.
		const TSharedPtr<FJsonObject>* Result = nullptr;
		const TSharedPtr<FJsonObject>* Data = nullptr;
		const TSharedPtr<FJsonObject>* Native = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* Scopes = nullptr;
		int32 Offset = 0, Total = 0;
		if (!Envelope->TryGetObjectField(TEXT("result"), Result) || !Result->IsValid()
			|| !(*Result)->TryGetObjectField(TEXT("data"), Data) || !Data->IsValid()
			|| !(*Data)->TryGetObjectField(TEXT("native"), Native) || !Native->IsValid()
			|| !(*Native)->TryGetArrayField(TEXT("scopes"), Scopes) || Scopes->IsEmpty()
			|| !(*Native)->TryGetNumberField(TEXT("offset"), Offset) || Offset < 0
			|| !(*Native)->TryGetNumberField(TEXT("total"), Total) || Total <= Offset
			|| Scopes->Num() > Total - Offset)
		{
			return false;
		}
		if (Fits(Envelope, Budget)) { return true; }
		const auto Rows = *Scopes;
		const auto Page = *Native;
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
			if (Fits(Envelope, Budget)) { Best = Count; }
			else { High = Count - 1; }
		}
		if (Best == 0) { return false; }
		SetCount(Best);
		return true;
	}

	static FObject ResultBody(bool bOk, const FString& Reason, FString Summary)
	{
		const auto Result = MakeShared<FJsonObject>();
		Result->SetBoolField(TEXT("ok"), bOk);
		Result->SetStringField(TEXT("outcome"), bOk ? TEXT("ok") : TEXT("refused"));
		if (bOk) { Result->SetField(TEXT("reason"), MakeShared<FJsonValueNull>()); }
		else { Result->SetStringField(TEXT("reason"), Reason); }
		Summary.ReplaceInline(TEXT("\r"), TEXT(" "));
		Summary.ReplaceInline(TEXT("\n"), TEXT(" "));
		Result->SetStringField(TEXT("summary"), Summary.Left(512));
		for (const TCHAR* Field : {TEXT("diagnostics"), TEXT("writes"), TEXT("artifacts"), TEXT("next")})
		{
			Result->SetArrayField(Field, TArray<TSharedPtr<FJsonValue>>());
		}
		Result->SetObjectField(TEXT("data"), MakeShared<FJsonObject>());
		return Result;
	}

	FObject Refuse(const FString& Reason, const FString& Summary)
	{
		return ResultBody(false, Reason, Summary);
	}

	FObject FSession::Hello() const
	{
		const auto Plugin = IPluginManager::Get().FindPlugin(TEXT("DreamFX"));
		const auto Reply = MakeShared<FJsonObject>();
		Reply->SetNumberField(TEXT("protocol"), 1);
		Reply->SetStringField(TEXT("id"), TEXT("fx"));
		Reply->SetStringField(TEXT("engine"), FEngineVersion::Current().ToString());
		Reply->SetStringField(TEXT("plugin"), Plugin ? Plugin->GetDescriptor().VersionName : TEXT("unknown"));
		Reply->SetStringField(TEXT("mode"), bHost ? TEXT("host") : TEXT("editor"));
		Reply->SetBoolField(TEXT("render"), FApp::CanEverRender() && !GUsingNullRHI && GDynamicRHI != nullptr);
		Reply->SetBoolField(TEXT("busy"), IsBusy());
		Reply->SetBoolField(TEXT("writesEnabled"), bAllowWrites && !bHost);
		Reply->SetField(TEXT("ws"), MakeShared<FJsonValueNull>());
		TArray<TSharedPtr<FJsonValue>> Names;
		for (const FAction& Action : Actions)
		{
			if (IsNativeAction(Action.Native)) { Names.Add(MakeShared<FJsonValueString>(Action.Name)); }
		}
		Reply->SetArrayField(TEXT("actions"), Names);
		return Reply;
	}

	static FString Validate(const FAction& Action, const FObject& Args, FString& ResolvedSource)
	{
		TArray<FString> Fields, Required;
		FString(Action.Fields).ParseIntoArrayWS(Fields);
		FString(Action.Required).ParseIntoArrayWS(Required);
		for (const FString& Field : Required)
		{
			if (!Args->HasField(Field)) { return TEXT("Missing argument: ") + Field; }
		}
		for (const auto& Pair : Args->Values)
		{
			const FString Key(*Pair.Key);
			if (!Fields.ContainsByPredicate([&](const FString& Field) { return Field.Equals(Key, ESearchCase::CaseSensitive); }))
			{
				return TEXT("Unexpected argument: ") + Key;
			}
			if (Key == TEXT("nativeApply"))
			{
				if (!Args->HasTypedField<EJson::Boolean>(Key) || !Args->GetBoolField(Key))
				{
					return TEXT("Writes require nativeApply=true.");
				}
			}
			else if (Key == TEXT("selected"))
			{
				const TArray<TSharedPtr<FJsonValue>>* Selected = nullptr;
				if (!Args->TryGetArrayField(Key, Selected) || Selected->Num() != 1 || !(*Selected)[0]
					|| (*Selected)[0]->Type != EJson::String || (*Selected)[0]->AsString().IsEmpty())
				{
					return TEXT("Select exactly one scope or asset path.");
				}
			}
			else if (Key == TEXT("offset") || Key == TEXT("budgetBytes"))
			{
				if (!Args->HasTypedField<EJson::Number>(Key)) { return TEXT("Expected an integer: ") + Key; }
				const double Number = Args->GetNumberField(Key);
				if (!FMath::IsFinite(Number) || Number < (Key == TEXT("offset") ? 0 : 1)
					|| Number > MAX_int32 || Number != static_cast<int32>(Number))
				{
					return TEXT("Invalid page bounds: ") + Key;
				}
			}
			else if (!Args->HasTypedField<EJson::String>(Key)
				|| (Key != TEXT("buffer") && Pair.Value->AsString().TrimStartAndEnd().IsEmpty()))
			{
				return TEXT("Expected a nonempty string: ") + Key;
			}
		}
		const bool bSource = Args->HasField(TEXT("source"));
		if (FString(Action.Name) != TEXT("capabilities") && bSource == Args->HasField(TEXT("asset")))
		{
			return TEXT("Specify exactly one of source or asset.");
		}
		if (Args->HasField(TEXT("buffer")) != Args->HasField(TEXT("bufferRevision"))
			|| (!bSource && Args->HasField(TEXT("buffer"))))
		{
			return TEXT("A source buffer requires source, buffer and bufferRevision together.");
		}
		FString Target;
		if (Args->TryGetStringField(TEXT("target"), Target) && (bSource || (Target != TEXT("native") && Target != TEXT("transient"))))
		{
			return TEXT("target must be native or transient for an asset.");
		}
		FString Asset;
		if (Args->TryGetStringField(TEXT("asset"), Asset))
		{
			const FString Package = FPackageName::ObjectPathToPackageName(Asset);
			if (!FPackageName::IsValidLongPackageName(Package, true)
				|| (Asset != Package && Asset != Package + TEXT(".") + FPackageName::GetShortName(Package)))
			{
				return TEXT("Use a mounted system package or its matching object path.");
			}
		}
		if (bSource)
		{
			const FString Path = Args->GetStringField(TEXT("source"));
			const FString Project = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
			const FString File = FPaths::ConvertRelativePathToFull(Project, Path);
			FSourceRoot Root;
			if (!FPaths::IsRelative(Path) || Path.Contains(TEXT("..")) || Path.Contains(TEXT(":"))
				|| Path.Contains(TEXT("\\")) || !Path.EndsWith(TEXT(".dfs")) || !FPaths::IsUnderDirectory(File, Project)
				|| !FDreamFXPaths::FindOwningRoot(File, Root) || (Action.bWrites && !Root.RootToken.IsEmpty()))
			{
				return TEXT("Use a project-relative .dfs under an enabled source root. Plugin sources are read-only.");
			}
			// ProjectDir may itself be relative to the engine binaries. Queue the
			// exact absolute path checked here instead of applying that prefix again.
			ResolvedSource = File;
		}
		return FString();
	}

	FObject FSession::Call(const FObject& Body, int32& Code)
	{
		Code = 400;
		const TSharedPtr<FJsonObject>* Args = nullptr;
		if (!Body->HasTypedField<EJson::String>(TEXT("id")) || Body->GetStringField(TEXT("id")).TrimStartAndEnd().IsEmpty()
			|| !Body->HasTypedField<EJson::String>(TEXT("action")) || !Body->TryGetObjectField(TEXT("args"), Args)
			|| !Args->IsValid() || Body->Values.Num() != 3)
		{
			return Refuse(TEXT("bad-args"), TEXT("Expected id, action and an args object."));
		}
		const FString Name = Body->GetStringField(TEXT("action"));
		const FAction* Action = nullptr;
		for (const FAction& Candidate : Actions)
		{
			if (Name.Equals(Candidate.Name, ESearchCase::CaseSensitive)) { Action = &Candidate; break; }
		}
		if (!Action || !IsNativeAction(Action->Native))
		{
			Code = 404;
			return Refuse(TEXT("unknown-action"), TEXT("Unknown or unavailable dream_fx action."));
		}
		FString ResolvedSource;
		const FString Error = Validate(*Action, Args->ToSharedRef(), ResolvedSource);
		if (!Error.IsEmpty()) { return Refuse(TEXT("bad-args"), Error); }
		const auto Request = MakeShared<FJsonObject>();
		Request->Values = (*Args)->Values;
		Request->SetStringField(TEXT("action"), Action->Native);
		Request->SetStringField(TEXT("requestId"), Body->GetStringField(TEXT("id")));
		if (!ResolvedSource.IsEmpty()) { Request->SetStringField(TEXT("source"), ResolvedSource); }
		if (Action->bWrites != IsNativeWrite(Request) || (Action->bWrites && (!bAllowWrites || bHost)))
		{
			Code = 409;
			return Refuse(TEXT("writes-disabled"), TEXT("This action needs a write-enabled editor and explicit approval."));
		}
		if (IsBusy())
		{
			Code = 409;
			return Refuse(TEXT("busy"), TEXT("Another DreamFX operation is active."));
		}
		const auto Reply = MakeShared<FJsonObject>();
		const FString JobId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		Reply->SetStringField(TEXT("id"), Request->GetStringField(TEXT("requestId")));
		Reply->SetStringField(TEXT("job"), JobId);
		if (Name == TEXT("outline"))
		{
			int32 Budget = 16384;
			Request->TryGetNumberField(TEXT("budgetBytes"), Budget);
			if (Budget < 1024 || Budget > 1048576 || !Fits(Reply, Budget))
			{
				return Refuse(TEXT("bad-args"), TEXT("Use budgetBytes from 1024 to 1048576 and an id that fits the budget."));
			}
		}
		if (Jobs.Num() >= 8) { Jobs.RemoveAt(0); }
		FJob& Job = Jobs.AddDefaulted_GetRef();
		Job.Id = Pending = JobId;
		Job.State = TEXT("queued");
		Job.Request = Request;
		Code = 202;
		return Reply;
	}

	FObject FSession::Poll(const FString& JobId, bool bCancel, int32& Code)
	{
		for (FJob& Job : Jobs)
		{
			if (Job.Id != JobId) { continue; }
			Code = 200;
			const auto Reply = MakeShared<FJsonObject>();
			if (bCancel)
			{
				const bool bCancelled = Job.State == TEXT("queued");
				if (bCancelled)
				{
					Pending.Reset();
					Job.Request.Reset();
					Job.State = TEXT("cancelled");
					Job.Result = Refuse(TEXT("cancelled"), TEXT("Cancelled before execution."));
				}
				Reply->SetBoolField(TEXT("cancelled"), bCancelled);
			}
			else if (Job.Result) { Reply->SetObjectField(TEXT("result"), Job.Result); }
			Reply->SetStringField(TEXT("state"), Job.State);
			return Reply;
		}
		Code = 404;
		return Refuse(TEXT("unknown-job"), TEXT("Unknown or expired DreamFX job."));
	}

	static void Relativize(TSharedPtr<FJsonValue>& Item, const FString& Key, const FString& Project)
	{
		if (!Item) { return; }
		if (Item->Type == EJson::Object)
		{
			for (auto& Pair : Item->AsObject()->Values)
			{
				Relativize(Pair.Value, FString(*Pair.Key), Project);
			}
		}
		else if (Item->Type == EJson::Array)
		{
			auto Array = Item->AsArray();
			for (auto& Element : Array) { Relativize(Element, Key, Project); }
			Item = MakeShared<FJsonValueArray>(MoveTemp(Array));
		}
		else if (Item->Type == EJson::String && (Key == TEXT("source") || Key == TEXT("declaration")
			|| Key == TEXT("dependencies") || Key == TEXT("consumers") || Key == TEXT("path")
			|| Key == TEXT("file") || Key == TEXT("incoming") || Key == TEXT("backup") || Key == TEXT("recoveryBackup")))
		{
			FString Path = Item->AsString();
			FPaths::NormalizeFilename(Path);
			if (Path.StartsWith(Project)) { Path.RightChopInline(Project.Len()); }
			// Preserve object paths on all mounted content roots, including plugins.
			else if (!FPaths::IsRelative(Path)
				&& !FPackageName::IsValidLongPackageName(FPackageName::ObjectPathToPackageName(Path), true))
			{
				Path = TEXT("<external>/") + FPaths::GetCleanFilename(Path);
			}
			Item = MakeShared<FJsonValueString>(Path);
		}
		else if (Item->Type == EJson::String && Key == TEXT("message"))
		{
			Item = MakeShared<FJsonValueString>(Item->AsString().Replace(*Project, TEXT("")));
		}
	}

	static void DescribeWrites(const FObject& Result, const FObject& Response)
	{
		const TSharedPtr<FJsonObject>* Native = nullptr;
		if (!Response->TryGetObjectField(TEXT("native"), Native)) { return; }
		auto Flag = [&](const TCHAR* Field)
		{
			bool bFlag = false;
			return (*Native)->TryGetBoolField(Field, bFlag) && bFlag;
		};
		FString Path, Status;
		if ((Flag(TEXT("saved")) || Flag(TEXT("pendingSave"))) && (*Native)->TryGetStringField(TEXT("asset"), Path))
		{
			Status = Flag(TEXT("saved")) ? TEXT("saved") : TEXT("memory");
		}
		else if (Flag(TEXT("sourceWritten")) && (*Native)->TryGetStringField(TEXT("source"), Path))
		{
			Status = TEXT("saved");
		}
		else
		{
			FString Mirror;
			if ((*Native)->TryGetStringField(TEXT("status"), Mirror)
				&& ((Mirror == TEXT("written") && (*Native)->TryGetStringField(TEXT("path"), Path))
					|| (Mirror == TEXT("conflict") && (*Native)->TryGetStringField(TEXT("incoming"), Path))))
			{
				Status = TEXT("saved");
			}
		}
		if (Status.IsEmpty()) { return; }
		const auto Write = MakeShared<FJsonObject>();
		Write->SetStringField(TEXT("asset"), Path);
		Write->SetStringField(TEXT("state"), Status);
		TArray<TSharedPtr<FJsonValue>> Writes;
		Writes.Add(MakeShared<FJsonValueObject>(Write));
		Result->SetArrayField(TEXT("writes"), Writes);
	}

	void FSession::RunPending()
	{
		if (!IsBusy() || !IsInGameThread()) { return; }
		FJob& Job = Jobs.Last();
		if (Job.State != TEXT("queued")) { return; }
		Job.State = TEXT("running");
		const FString Json = FBridgeService::ExecuteRequest(Job.Request);
		// Native fields may contain resolved project files. Return project-relative paths
		// without changing the exact source text inside a buffer.
		TSharedPtr<FJsonObject> Response;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Response) || !Response)
		{
			Job.Result = Refuse(TEXT("invalid-response"), TEXT("The editor returned an invalid result."));
			Job.Result->SetStringField(TEXT("outcome"), TEXT("engine-error"));
			Job.State = TEXT("failed");
		}
		else
		{
			FString Project = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
			FPaths::NormalizeDirectoryName(Project);
			Project += TEXT("/");
			TSharedPtr<FJsonValue> Root = MakeShared<FJsonValueObject>(Response);
			Relativize(Root, FString(), Project);
			const bool bOk = Response->GetBoolField(TEXT("ok"));
			Job.Result = ResultBody(bOk, TEXT("native-refused"), Response->GetStringField(TEXT("message")));
			Job.Result->SetObjectField(TEXT("data"), Response);
			Job.Result->SetArrayField(TEXT("diagnostics"), Response->GetArrayField(TEXT("diagnostics")));
			DescribeWrites(Job.Result.ToSharedRef(), Response.ToSharedRef());
			Job.State = bOk ? TEXT("done") : TEXT("failed");
			if (bOk && Job.Request->GetStringField(TEXT("action")) == TEXT("outline"))
			{
				int32 Budget = 16384, Code = 0;
				Job.Request->TryGetNumberField(TEXT("budgetBytes"), Budget);
				if (!FitOutline(Poll(Job.Id, false, Code), Budget))
				{
					Job.State = TEXT("failed");
					Job.Result = Refuse(TEXT("outline-budget"),
						TEXT("Cannot fit a complete scope and HTTP envelope. Increase budgetBytes or shorten the call id."));
				}
			}
		}
		Job.Request.Reset();
		Pending.Reset();
	}
}
