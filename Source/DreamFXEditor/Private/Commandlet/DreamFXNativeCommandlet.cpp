#include "Commandlet/DreamFXNativeCommandlet.h"

#include "DreamFXModule.h"
#include "Commandlet/DreamFXCapturePass.h"
#include "Misc/FeedbackContext.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Native/DreamFXNativeService.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

UDreamFXNativeCommandlet::UDreamFXNativeCommandlet()
{
	// Rendering still requires an explicit graphics RHI and -AllowCommandletRendering.
	IsClient = true;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
	ShowErrorCount = false;
}

int32 UDreamFXNativeCommandlet::Main(const FString& Params)
{
	using namespace UE::DreamFX::Editor;
	const int32 StartupErrors = GWarn->GetNumErrors(), StartupWarnings = GWarn->GetNumWarnings();
	FString Token, Input, Output;
	int32 InputCount = 0, OutputCount = 0, ApplyCount = 0;
	const TCHAR* Cursor = *Params;
	while (*Cursor)
	{
		FParse::Token(Cursor, Token, false);
		if (!Token.RemoveFromStart(TEXT("-"))) { continue; }
		if (Token.RemoveFromStart(TEXT("RequestFile="))) { ++InputCount; Input = Token.TrimQuotes(); }
		else if (Token.RemoveFromStart(TEXT("ResultFile="))) { ++OutputCount; Output = Token.TrimQuotes(); }
		else if (Token.Equals(TEXT("NativeApply"), ESearchCase::IgnoreCase)) { ++ApplyCount; }
		else if (Token.StartsWith(TEXT("NativeApply"))) { return 1; }
	}
	if (InputCount != 1 || OutputCount != 1 || ApplyCount > 1 || Input.IsEmpty() || Output.IsEmpty()
		|| FPaths::IsRelative(Input) || FPaths::IsRelative(Output) || FPaths::IsSamePath(Input, Output)
		|| !Input.EndsWith(TEXT(".json")) || !Output.EndsWith(TEXT(".json"))
		|| !IFileManager::Get().DirectoryExists(*FPaths::GetPath(Output)))
	{
		UE_LOG(LogDreamFX, Error, TEXT("Expected absolute -RequestFile and a new -ResultFile JSON path."));
		return 1;
	}

	// Reserve the response before invoking a handler. A pre-existing file must never
	// turn a failed invocation into a successful one or allow an unreported write.
	TUniquePtr<FArchive> Sink(IFileManager::Get().CreateFileWriter(*Output, FILEWRITE_NoReplaceExisting));
	if (!Sink)
	{
		UE_LOG(LogDreamFX, Error, TEXT("Cannot reserve the response. Choose a new, writable filename."));
		return 1;
	}
	const TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	FString Text, Error, Action;
	TSharedPtr<FJsonObject> Request;
	bool bOk = false;
	if (!FFileHelper::LoadFileToString(Text, *Input)
		|| !ParseRequestObject(Text, Request))
	{
		Error = TEXT("Expected a readable JSON request with unique keys.");
	}
	else if (!Request->HasTypedField<EJson::String>(TEXT("action")) || !Request->TryGetStringField(TEXT("action"), Action)
		|| !IsNativeAction(Action))
	{
		Error = TEXT("The native action is missing or unknown.");
	}
	else if (Request->HasField(TEXT("nativeApply")))
	{
		Error = TEXT("Use the driver's -Apply switch. A file cannot authorize its own write.");
	}
	else if (IsNativeWrite(Request.ToSharedRef()) && ApplyCount != 1)
	{
		Error = TEXT("The requested operation requires explicit -NativeApply.");
	}
	else
	{
		bOk = RunNativeAction(Request.ToSharedRef(), Result, Error);
		if (Action == TEXT("preview") || Action == TEXT("visualDiff") || Action == TEXT("compile"))
		{
			UseCommandletResultAsExitCode = UE::DreamFX::Capture::CheckCaptureDiagnostics(StartupErrors, StartupWarnings, *Result, Error);
			if (bOk && !Error.IsEmpty())
			{
				bOk = false;
				Result->SetStringField(TEXT("verdict"), TEXT("inconclusive"));
			}
		}
	}
	Reply->SetBoolField(TEXT("ok"), bOk);
	Reply->SetStringField(TEXT("error"), Error);
	Reply->SetObjectField(TEXT("result"), Result);
	FString Response;
	auto Encode = [&]()
	{
		Response.Reset();
		const auto Json = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Response);
		return FJsonSerializer::Serialize(Reply, Json);
	};
	if (bOk && Action == TEXT("outline"))
	{
		int32 Budget = 16384;
		Request->TryGetNumberField(TEXT("budgetBytes"), Budget);
		if (!FitOutlinePage(Result, [&]() { return Encode() && FTCHARToUTF8(*Response).Length() <= Budget; }))
		{
			bOk = false;
			Error = TEXT("Increase budgetBytes to fit one complete scope and the commandlet response.");
			Reply->SetBoolField(TEXT("ok"), false);
			Reply->SetStringField(TEXT("error"), Error);
			Reply->SetObjectField(TEXT("result"), MakeShared<FJsonObject>());
		}
	}
	if (!Encode()) { return 1; }
	FTCHARToUTF8 Bytes(*Response);
	Sink->Serialize(const_cast<void*>(static_cast<const void*>(Bytes.Get())), Bytes.Length());
	if (!Sink->Close() || Sink->IsError())
	{
		UE_LOG(LogDreamFX, Error, TEXT("The result could not be persisted. Check the target state before retrying."));
		return 1;
	}
	if (!bOk)
	{
		UE_LOG(LogDreamFX, Error, TEXT("Native request rejected: %s"), *Error);
		return 1;
	}
	UE_LOG(LogDreamFX, Display, TEXT("Native %s completed (%d UTF-8 bytes)."), *Action, Bytes.Length());
	return 0;
}
