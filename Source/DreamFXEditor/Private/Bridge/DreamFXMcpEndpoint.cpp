#include "Bridge/DreamFXMcpEndpoint.h"

#include "Bridge/DreamFXMcpDiscovery.h"
#include "Bridge/DreamFXMcpProtocol.h"
#include "Containers/Ticker.h"
#include "DreamFXModule.h"
#include "Native/DreamFXNativeService.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HttpServerModule.h"
#include "IHttpRouter.h"
#include "IPAddress.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace UE::DreamFX::Editor::Mcp
{
	static FString Encode(const FObject& Object)
	{
		FString Text;
		FJsonSerializer::Serialize(Object, TJsonWriterFactory<>::Create(&Text));
		return Text;
	}

	struct FEndpoint
	{
		FSession Session;
		FString Token;
		TSharedPtr<IHttpRouter> Router;
		FHttpRouteHandle Route;
		FTSTicker::FDelegateHandle Ticker;
		uint32 ParentPid = 0;
		double NextParentCheck = 0.0;
		double ExitTime = 0.0;

		FDiscovery Discovery{FPaths::ProjectSavedDir() / TEXT("DreamMCP/fx.json")};
		FDelegateHandle PreExit;

		void Withdraw()
		{
			if (!Discovery.Withdraw())
			{
				UE_LOG(LogDreamFX, Warning, TEXT("Unable to verify or withdraw the DreamFX discovery record."));
			}
		}

		FObject Handle(const FHttpServerRequest& Request, int32& Code)
		{
			using EVerb = EHttpServerRequestVerbs;
			const FString Peer = Request.PeerAddress ? Request.PeerAddress->ToString(false) : FString();
			Code = Authorize(Peer, Request.Headers, Token);
			if (Code != 200) { return Refuse(TEXT("denied"), TEXT("Local authenticated calls only.")); }
			if (!IsInGameThread() || ExitTime > 0)
			{
				Code = 503;
				return Refuse(TEXT("unavailable"), TEXT("The editor cannot service this request now."));
			}
			const FString& Path = Request.RelativePath.GetPath();
			if (Path == TEXT("/hello") && Request.Verb == EVerb::VERB_GET) { return Session.Hello(); }
			if (Path == TEXT("/call") && Request.Verb == EVerb::VERB_POST)
			{
				Code = 400;
				if (Request.Body.IsEmpty() || Request.Body.Num() > 4 * 1024 * 1024 || Request.Body.Contains(0))
				{
					return Refuse(TEXT("bad-args"), TEXT("Expected a JSON request of at most 4 MiB."));
				}
				const FUTF8ToTCHAR Decoded(reinterpret_cast<const ANSICHAR*>(Request.Body.GetData()), Request.Body.Num());
				const FString Text(Decoded.Length(), Decoded.Get());
				TSharedPtr<FJsonObject> Body;
				if (!ParseRequestObject(Text, Body))
				{
					return Refuse(TEXT("bad-args"), TEXT("Expected a JSON object."));
				}
				return Session.Call(Body.ToSharedRef(), Code);
			}
			TArray<FString> Parts;
			if (Path.ParseIntoArray(Parts, TEXT("/")) >= 2 && Parts[0] == TEXT("jobs"))
			{
				const bool bCancel = Parts.Num() == 3 && Parts[2] == TEXT("cancel") && Request.Verb == EVerb::VERB_POST;
				if (bCancel || (Parts.Num() == 2 && Request.Verb == EVerb::VERB_GET))
				{
					return Session.Poll(Parts[1], bCancel, Code);
				}
			}
			if (Path == TEXT("/shutdown") && Request.Verb == EVerb::VERB_POST)
			{
				if (!Session.bHost || Session.IsBusy())
				{
					Code = 409;
					return Refuse(TEXT("shutdown-refused"), TEXT("Only an idle host can shut down."));
				}
				ExitTime = FPlatformTime::Seconds() + 0.25;
				const auto Reply = MakeShared<FJsonObject>();
				Reply->SetBoolField(TEXT("ok"), true);
				return Reply;
			}
			Code = 404;
			return Refuse(TEXT("not-found"), TEXT("No such DreamFX route."));
		}

		bool Respond(const FHttpServerRequest& Request, const FHttpResultCallback& Complete)
		{
			int32 Code = 500;
			const FObject Body = Handle(Request, Code);
			auto Reply = FHttpServerResponse::Create(Encode(Body), TEXT("application/json; charset=utf-8"));
			Reply->Code = static_cast<EHttpServerResponseCodes>(Code);
			Complete(MoveTemp(Reply));
			return true;
		}

		bool Tick(float)
		{
			const double Now = FPlatformTime::Seconds();
			if (Session.bHost && ParentPid && Now >= NextParentCheck)
			{
				NextParentCheck = Now + 2.0;
				if (!FPlatformProcess::IsApplicationRunning(ParentPid)) { ExitTime = Now; }
			}
			if (Session.bHost && ExitTime > 0 && Now >= ExitTime)
			{
				// Tick returning false expires its weak handle before module shutdown.
				Withdraw();
				FPlatformMisc::RequestExit(false);
				return false;
			}
			if (Session.IsBusy())
			{
				IConsoleManager& Manager = IConsoleManager::Get();
				const TCHAR* Name = TEXT("DreamMCP.BusyEndpoints");
				IConsoleVariable* Busy = Manager.FindConsoleVariable(Name);
				if (!Busy) { Busy = Manager.RegisterConsoleVariable(Name, 0, TEXT("Active DreamMCP endpoints.")); }
				if (Busy) { Busy->Set(Busy->GetInt() + 1, ECVF_SetByCode); }
				Session.RunPending();
				if (Busy) { Busy->Set(FMath::Max(0, Busy->GetInt() - 1), ECVF_SetByCode); }
			}
			return true;
		}

		bool Start()
		{
			const TCHAR* Command = FCommandLine::Get();
			Session.bAllowWrites = !Session.bHost && FParse::Param(Command, TEXT("DreamFXMCPWrite"));
			Token = FPlatformMisc::GetEnvironmentVariable(TEXT("DREAM_MCP_TOKEN"));
			if (Token.IsEmpty()) { FParse::Value(Command, TEXT("DreamMCPToken="), Token); }
			if (Token.IsEmpty()) { Token = FGuid::NewGuid().ToString(EGuidFormats::Digits); }
			if (Session.bHost && !FParse::Value(Command, TEXT("DreamMCPParentPid="), ParentPid))
			{
				FPlatformProcess::FProcEnumerator Processes;
				while (Processes.MoveNext())
				{
					const auto Info = Processes.GetCurrent();
					if (Info.GetPID() == FPlatformProcess::GetCurrentProcessId()) { ParentPid = Info.GetParentPID(); break; }
				}
			}

			uint32 Port = 47800;
			FParse::Value(Command, TEXT("DreamMCPPort="), Port);
			if (!Port || Port > 65535 || !GConfig) { return false; }
			FString DefaultAddress = TEXT("localhost");
			TArray<FString> Overrides;
			GConfig->GetString(TEXT("HTTPServer.Listeners"), TEXT("DefaultBindAddress"), DefaultAddress, GEngineIni);
			GConfig->GetArray(TEXT("HTTPServer.Listeners"), TEXT("ListenerOverrides"), Overrides, GEngineIni);
			if (!IsLoopbackConfig(Port, DefaultAddress, Overrides)) { return false; }
			const auto Entry = Session.Hello();
			Entry->SetStringField(TEXT("token"), Token);
			Entry->SetStringField(TEXT("route"), TEXT("/dream/fx"));
			Entry->SetStringField(TEXT("startedAt"), FDateTime::UtcNow().ToIso8601());
			if (!Discovery.Publish(Entry, [&]()
			{
				// HTTPServer exposes a process-wide start only. Wait until we have
				// ownership and a route. Never stop another plugin's listeners.
				FHttpServerModule& Server = FHttpServerModule::Get();
				bool bStarted = false;
				const uint32 End = FMath::Min(65536u, Port + 16);
				for (; Port < End; ++Port)
				{
					if (!IsLoopbackConfig(Port, DefaultAddress, Overrides)) { continue; }
					Router = Server.GetHttpRouter(Port, /*bFailOnBindFailure=*/true);
					if (!Router) { continue; }
					Route = Router->BindRoute(FHttpPath(TEXT("/dream/fx")),
						EHttpServerRequestVerbs::VERB_GET | EHttpServerRequestVerbs::VERB_POST,
						FHttpRequestHandler::CreateRaw(this, &FEndpoint::Respond));
					if (!Route) { return false; }
					if (!bStarted)
					{
						Server.StartAllListeners();
						bStarted = true;
						// A disabled HTTPServer can hand out an unbound router. Once
						// started, it drops a failed listener and may replace its router.
						if (Server.GetHttpRouter(Port, true) != Router)
						{
							Router->UnbindRoute(Route);
							Route.Reset();
							continue;
						}
					}
					Entry->SetNumberField(TEXT("port"), Port);
					return true;
				}
				return false;
			})) { return false; }
			PreExit = FCoreDelegates::OnEnginePreExit.AddRaw(this, &FEndpoint::Withdraw);
			Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FEndpoint::Tick));
			return true;
		}

		void Stop()
		{
			if (PreExit.IsValid()) { FCoreDelegates::OnEnginePreExit.Remove(PreExit); }
			Withdraw();
			if (Ticker.IsValid()) { FTSTicker::GetCoreTicker().RemoveTicker(Ticker); }
			if (Route && Router) { Router->UnbindRoute(Route); }
		}
	};

	static TUniquePtr<FEndpoint> Endpoint;
}

namespace UE::DreamFX::Editor
{
	void FDreamFXMcpEndpoint::Register()
	{
		const TCHAR* Command = FCommandLine::Get();
		const bool bHost = FParse::Param(Command, TEXT("DreamMCPHost"));
		if (Mcp::Endpoint || FParse::Param(Command, TEXT("NoDreamMCP")) || FParse::Param(Command, TEXT("NoDreamFXEditor"))
			|| (!bHost && (IsRunningCommandlet() || !GIsEditor || !FParse::Param(Command, TEXT("DreamFXMCP"))))) { return; }
		Mcp::Endpoint = MakeUnique<Mcp::FEndpoint>();
		Mcp::Endpoint->Session.bHost = bHost;
		if (!Mcp::Endpoint->Start())
		{
			UE_LOG(LogDreamFX, Warning, TEXT("DreamMCP endpoint unavailable. Check discovery ownership and loopback listener settings."));
			Unregister();
		}
	}

	void FDreamFXMcpEndpoint::Unregister()
	{
		if (!Mcp::Endpoint) { return; }
		Mcp::Endpoint->Stop();
		Mcp::Endpoint.Reset();
	}
}
