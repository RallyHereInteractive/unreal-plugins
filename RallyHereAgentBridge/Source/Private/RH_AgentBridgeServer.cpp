// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_AgentBridgeServer.h"
#include "RH_AgentBridgeApi.h"
#include "RH_AgentBridgeCallbackReceiver.h"
#include "RH_AgentBridgeEvents.h"
#include "RH_AgentBridgeLog.h"
#include "RH_AgentBridgeReflection.h"

#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "HttpPath.h"
#include "HttpServerModule.h"
#include "HttpServerResponse.h"
#include "IHttpRouter.h"
#include "IPAddress.h"
#include "Misc/App.h"
#include "Misc/EngineVersion.h"
#include "Misc/OutputDeviceRedirector.h"
#include "OnlineSubsystemTypes.h"

#include "RH_GameInstanceSessionSubsystem.h"
#include "RH_GameInstanceSubsystem.h"
#include "RH_LocalPlayerLoginSubsystem.h"
#include "RH_LocalPlayerSessionSubsystem.h"
#include "RH_LocalPlayerSubsystem.h"
#include "RH_SessionData.h"
#include "RallyHereIntegrationModule.h"

#if RH_AGENTBRIDGE_WITH_AUTOMATION
#include "AutomationState.h"
#include "IAutomationControllerManager.h"
#include "IAutomationControllerModule.h"
#include "IAutomationReport.h"
#endif

namespace
{
	/** Captures everything logged on the game thread while a console command runs. */
	class FRH_AgentBridgeLogCapture : public FOutputDevice
	{
	public:
		virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
		{
			if (Lines.Num() < MaxLines)
			{
				Lines.Add(MakeShared<FJsonValueString>(FString::Printf(TEXT("%s: %s: %s"), *Category.ToString(), FRH_AgentBridgeEventBuffer::VerbosityToString(Verbosity), V)));
			}
		}

		TArray<TSharedPtr<FJsonValue>> Lines;
		int32 MaxLines = 500;
	};

	FString GuidToString(const FGuid& Guid)
	{
		return Guid.IsValid() ? Guid.ToString(EGuidFormats::DigitsWithHyphensLower) : FString();
	}

	const TCHAR* NetModeToString(ENetMode NetMode)
	{
		switch (NetMode)
		{
		case NM_Standalone: return TEXT("Standalone");
		case NM_DedicatedServer: return TEXT("DedicatedServer");
		case NM_ListenServer: return TEXT("ListenServer");
		case NM_Client: return TEXT("Client");
		default: return TEXT("Unknown");
		}
	}

	bool IsLoopbackHost(FString Host)
	{
		// Strip the port, taking care of bracketed IPv6 literals.
		if (Host.StartsWith(TEXT("[")))
		{
			int32 CloseIndex = INDEX_NONE;
			if (Host.FindChar(TEXT(']'), CloseIndex))
			{
				Host = Host.Mid(1, CloseIndex - 1);
			}
		}
		else
		{
			int32 ColonIndex = INDEX_NONE;
			if (Host.FindChar(TEXT(':'), ColonIndex))
			{
				Host.LeftInline(ColonIndex);
			}
		}
		return Host.Equals(TEXT("localhost"), ESearchCase::IgnoreCase) || Host.StartsWith(TEXT("127.")) || Host == TEXT("::1");
	}
}

void FRH_AgentBridgePendingOp::Complete(int32 Code, const TSharedRef<FJsonObject>& Body)
{
	if (bCompleted)
	{
		return;
	}
	bCompleted = true;

	TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(RH_AgentBridgeJson::ToString(Body), TEXT("application/json"));
	Response->Code = (EHttpServerResponseCodes)Code;
	OnComplete(MoveTemp(Response));
}

void FRH_AgentBridgePendingOp::Fail(int32 Code, const FString& Error)
{
	TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
	Body->SetStringField(TEXT("error"), Error);
	Complete(Code, Body);
}

void FRH_AgentBridgePendingOp::SetTimeout(double Seconds)
{
	DeadlineSeconds = FPlatformTime::Seconds() + FMath::Clamp(Seconds, 0.0, 3600.0);
}

FRH_AgentBridgeServer::FRH_AgentBridgeServer()
{
}

FRH_AgentBridgeServer::~FRH_AgentBridgeServer()
{
	Stop();
}

bool FRH_AgentBridgeServer::Start(uint32 InPort)
{
	Port = InPort;
	StartTimeSeconds = FPlatformTime::Seconds();

	Events = MakeShared<FRH_AgentBridgeEventBuffer>(5000);
	GLog->AddOutputDevice(Events.Get());
	Api = MakeShared<FRH_AgentBridgeApi>();

	// The HTTP server binds to "localhost" unless [HTTPServer.Listeners] in the engine ini says otherwise,
	// HandleRequest additionally rejects every peer that is not a loopback address.
	Router = FHttpServerModule::Get().GetHttpRouter(Port, /*bFailOnBindFailure=*/ true);
	if (!Router.IsValid())
	{
		UE_LOG(LogRallyHereAgentBridge, Error, TEXT("Could not bind an HTTP listener to port %u"), Port);
		Stop();
		return false;
	}

	const EHttpServerRequestVerbs Get = EHttpServerRequestVerbs::VERB_GET;
	const EHttpServerRequestVerbs Post = EHttpServerRequestVerbs::VERB_POST;

	BindRoute(TEXT("/help"), Get, &FRH_AgentBridgeServer::HandleIndex, TEXT("This endpoint list."));
	BindRoute(TEXT("/status"), Get, &FRH_AgentBridgeServer::HandleStatus, TEXT("Process role, world, Rally Here environment, local player login state and sessions."));
	BindRoute(TEXT("/exec"), Post, &FRH_AgentBridgeServer::HandleExec, TEXT("Body {command}. Runs a console command, returns its output device text and the log lines it produced."));
	BindRoute(TEXT("/login"), Post, &FRH_AgentBridgeServer::HandleLogin,
		TEXT("Body {player?:0, id?, type?, token?, refreshToken?, auto?:false, acceptEULA?, acceptTOS?, acceptPP?, timeout?:60}. Completes when the login finishes."));
	BindRoute(TEXT("/logout"), Post, &FRH_AgentBridgeServer::HandleLogout, TEXT("Body {player?:0, timeout?:15}. Completes when the player is logged out."));
	BindRoute(TEXT("/api"), Post, &FRH_AgentBridgeServer::HandleApi,
		TEXT("Body {method?:GET, path, query?:{}, body?, headers?:{}, auth?:auto|player|instance|none, player?:0, timeout?:30, redact?:true}. Authenticated pass-through to the Rally Here web API."));
	BindRoute(TEXT("/subsystems"), Get, &FRH_AgentBridgeServer::HandleSubsystems, TEXT("Lists callable Rally Here objects. ?target=<name> lists that object's functions with their parameters."));
	BindRoute(TEXT("/object"), Get, &FRH_AgentBridgeServer::HandleObject, TEXT("?target=<name>[&getters=1]. Reflected properties of an object, optionally with the results of its parameterless pure getters."));
	BindRoute(TEXT("/call"), Post, &FRH_AgentBridgeServer::HandleCall,
		TEXT("Body {target, function, args?:{}, timeout?:30, wait?:true, redact?:true}. Calls a BlueprintCallable function, waits for its delegate parameter to fire and returns the callback parameters."));
	BindRoute(TEXT("/events"), Get, &FRH_AgentBridgeServer::HandleEvents,
		TEXT("?since=<seq>&limit=200&category=&contains=&verbosity=Log&type=log|event&wait=<seconds>. Recent Rally Here log lines and notable events, pass the returned 'next' as since."));
	BindRoute(TEXT("/test"), Post, &FRH_AgentBridgeServer::HandleTest, TEXT("Body {filter, timeout?:600}. Runs automation tests matching the filter in this process, returns per test results."));
	BindRoute(TEXT("/quit"), Post, &FRH_AgentBridgeServer::HandleQuit, TEXT("Requests a clean engine exit."));

	FHttpServerModule::Get().StartAllListeners();

	TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSP(this, &FRH_AgentBridgeServer::Tick), 0.0f);

	// The launcher script waits for this exact line.
	UE_LOG(LogRallyHereAgentBridge, Display, TEXT("Agent bridge listening on http://127.0.0.1:%u"), Port);
	Events->AddEvent(TEXT("bridge_started"), FString::Printf(TEXT("Agent bridge listening on port %u"), Port));
	return true;
}

void FRH_AgentBridgeServer::Stop()
{
	if (TickHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
		TickHandle.Reset();
	}

	for (const FRH_AgentBridgeOpRef& Op : PendingOps)
	{
		Op->Fail(503, TEXT("bridge is shutting down"));
		Op->Poll = nullptr;
		Op->OnTimeout = nullptr;
	}
	PendingOps.Empty();

	for (TStrongObjectPtr<URH_AgentBridgeCallbackReceiver>& Receiver : RetiredReceivers)
	{
		if (Receiver.IsValid())
		{
			Receiver->Reset();
		}
	}
	RetiredReceivers.Empty();

	if (Router.IsValid())
	{
		for (const FHttpRouteHandle& Handle : RouteHandles)
		{
			Router->UnbindRoute(Handle);
		}
		Router.Reset();
	}
	RouteHandles.Empty();

	if (Events.IsValid() && GLog != nullptr)
	{
		GLog->RemoveOutputDevice(Events.Get());
	}
}

void FRH_AgentBridgeServer::BindRoute(const TCHAR* Path, EHttpServerRequestVerbs Verbs, FHandler Handler, const TCHAR* Help)
{
	FHttpRouteHandle Handle = Router->BindRoute(FHttpPath(Path), Verbs,
		FHttpRequestHandler::CreateSP(this, &FRH_AgentBridgeServer::HandleRequest, Handler, FString(Path)));
	if (!Handle.IsValid())
	{
		UE_LOG(LogRallyHereAgentBridge, Error, TEXT("Could not bind route %s"), Path);
		return;
	}
	RouteHandles.Add(Handle);

	TSharedRef<FJsonObject> HelpJson = MakeShared<FJsonObject>();
	HelpJson->SetStringField(TEXT("method"), Verbs == EHttpServerRequestVerbs::VERB_GET ? TEXT("GET") : TEXT("POST"));
	HelpJson->SetStringField(TEXT("path"), Path);
	HelpJson->SetStringField(TEXT("help"), Help);
	RouteHelp.Add(MakeShared<FJsonValueObject>(HelpJson));
}

bool FRH_AgentBridgeServer::HandleRequest(const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete, FHandler Handler, FString Path)
{
	FRH_AgentBridgeOpRef Op = MakeShared<FRH_AgentBridgePendingOp>();
	Op->OnComplete = OnComplete;
	Op->Description = Path;
	Op->SetTimeout(30.0);

	// Loopback only. The listener is bound to localhost, this also covers a misconfigured bind address.
	if (Request.PeerAddress.IsValid() && !IsLoopbackHost(Request.PeerAddress->ToString(false)))
	{
		Op->Fail(403, TEXT("the agent bridge only accepts loopback connections"));
		return true;
	}

	// Refuse anything that looks like it came from a web page (cross-site request or DNS rebinding).
	if (Request.Headers.Contains(TEXT("origin")))
	{
		Op->Fail(403, TEXT("requests with an Origin header are refused"));
		return true;
	}
	if (const TArray<FString>* HostHeader = Request.Headers.Find(TEXT("host")))
	{
		if (HostHeader->Num() > 0 && !IsLoopbackHost((*HostHeader)[0]))
		{
			Op->Fail(403, TEXT("the Host header must be a loopback address"));
			return true;
		}
	}

	UE_LOG(LogRallyHereAgentBridge, Verbose, TEXT("Request %s"), *Path);
	(this->*Handler)(Request, Op);

	if (Op->bCompleted)
	{
		Op->Poll = nullptr;
		Op->OnTimeout = nullptr;
	}
	else
	{
		PendingOps.Add(Op);
	}
	return true;
}

bool FRH_AgentBridgeServer::Tick(float DeltaTime)
{
	HookLocalPlayers();

	for (TStrongObjectPtr<URH_AgentBridgeCallbackReceiver>& Receiver : RetiredReceivers)
	{
		if (Receiver.IsValid())
		{
			Receiver->Reset();
		}
	}
	RetiredReceivers.Reset();

	if (PendingOps.Num() > 0)
	{
		const double Now = FPlatformTime::Seconds();

		// Iterate a copy, completing an op can start new requests.
		TArray<FRH_AgentBridgeOpRef> Ops = PendingOps;
		for (const FRH_AgentBridgeOpRef& Op : Ops)
		{
			if (!Op->bCompleted && Op->Poll)
			{
				Op->Poll();
			}

			if (!Op->bCompleted && Now >= Op->DeadlineSeconds)
			{
				if (Op->OnTimeout)
				{
					Op->OnTimeout();
				}
				if (!Op->bCompleted)
				{
					Op->Fail(504, FString::Printf(TEXT("%s timed out waiting for completion"), *Op->Description));
				}
			}

			if (Op->bCompleted)
			{
				// The closures usually hold the op, release them outside of their own execution.
				Op->Poll = nullptr;
				Op->OnTimeout = nullptr;
				PendingOps.Remove(Op);
			}
		}
	}

	if (bQuitRequested && FPlatformTime::Seconds() >= QuitAtSeconds)
	{
		bQuitRequested = false;
		RequestEngineExit(TEXT("RallyHereAgentBridge /quit"));
	}

	return true;
}

UGameInstance* FRH_AgentBridgeServer::GetGameInstance(UWorld** OutWorld) const
{
	if (GEngine != nullptr)
	{
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			if ((Context.WorldType == EWorldType::Game || Context.WorldType == EWorldType::PIE) && Context.OwningGameInstance != nullptr)
			{
				if (OutWorld != nullptr)
				{
					*OutWorld = Context.World();
				}
				return Context.OwningGameInstance;
			}
		}
	}

	if (OutWorld != nullptr)
	{
		*OutWorld = nullptr;
	}
	return nullptr;
}

ULocalPlayer* FRH_AgentBridgeServer::GetLocalPlayer(int32 Index) const
{
	const UGameInstance* GameInstance = GetGameInstance();
	if (GameInstance != nullptr && GameInstance->GetLocalPlayers().IsValidIndex(Index))
	{
		return GameInstance->GetLocalPlayers()[Index];
	}
	return nullptr;
}

URH_LocalPlayerSubsystem* FRH_AgentBridgeServer::GetLocalPlayerSubsystem(int32 Index) const
{
	const ULocalPlayer* LocalPlayer = GetLocalPlayer(Index);
	return LocalPlayer != nullptr ? LocalPlayer->GetSubsystem<URH_LocalPlayerSubsystem>() : nullptr;
}

TSharedPtr<FJsonObject> FRH_AgentBridgeServer::ParseBody(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op)
{
	if (Request.Body.Num() == 0)
	{
		return MakeShared<FJsonObject>();
	}

	const FUTF8ToTCHAR Converted((const ANSICHAR*)Request.Body.GetData(), Request.Body.Num());
	const FString Text(Converted.Length(), Converted.Get());

	const TSharedPtr<FJsonValue> Value = RH_AgentBridgeJson::Parse(Text);
	if (!Value.IsValid() || Value->Type != EJson::Object)
	{
		if (Text.TrimStartAndEnd().IsEmpty())
		{
			return MakeShared<FJsonObject>();
		}
		Op->Fail(400, TEXT("request body must be a JSON object"));
		return nullptr;
	}
	return Value->AsObject();
}

void FRH_AgentBridgeServer::HandleIndex(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op)
{
	TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
	Body->SetStringField(TEXT("name"), TEXT("RallyHereAgentBridge"));
	Body->SetArrayField(TEXT("endpoints"), RouteHelp);
	Op->Complete(200, Body);
}

TSharedRef<FJsonObject> FRH_AgentBridgeServer::BuildSessionSummary(const URH_SessionView* Session)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(TEXT("sessionId"), Session->GetSessionId());
	Json->SetStringField(TEXT("type"), Session->GetSessionType());
	Json->SetStringField(TEXT("class"), Session->GetClass()->GetName());
	Json->SetStringField(TEXT("object"), Session->GetPathName());
	Json->SetNumberField(TEXT("playerCount"), Session->GetSessionPlayerCount());
	Json->SetBoolField(TEXT("inQueue"), Session->IsInQueue());
	Json->SetBoolField(TEXT("hasInstance"), Session->GetInstanceData() != nullptr);
	Json->SetBoolField(TEXT("online"), Session->IsOnline());
	return Json;
}

TSharedRef<FJsonObject> FRH_AgentBridgeServer::BuildLocalPlayerStatus(int32 Index, const ULocalPlayer* LocalPlayer) const
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetNumberField(TEXT("index"), Index);
	Json->SetNumberField(TEXT("controllerId"), LocalPlayer->GetControllerId());
	Json->SetStringField(TEXT("target"), FString::Printf(TEXT("LocalPlayer%d"), Index));

	const URH_LocalPlayerSubsystem* Subsystem = LocalPlayer->GetSubsystem<URH_LocalPlayerSubsystem>();
	Json->SetBoolField(TEXT("hasRallyHereSubsystem"), Subsystem != nullptr);
	if (Subsystem == nullptr)
	{
		Json->SetBoolField(TEXT("loggedIn"), false);
		return Json;
	}

	const bool bLoggedIn = Subsystem->IsLoggedIn();
	Json->SetBoolField(TEXT("loggedIn"), bLoggedIn);
	Json->SetStringField(TEXT("playerUuid"), GuidToString(Subsystem->GetPlayerUuid()));

	const FRH_PlayerPlatformId PlatformId = Subsystem->GetPlayerPlatformId();
	Json->SetStringField(TEXT("platform"), EnumToString(PlatformId.PlatformType));
	Json->SetStringField(TEXT("platformUserId"), PlatformId.UserId);

	if (const URH_LocalPlayerLoginSubsystem* LoginSubsystem = Subsystem->GetLoginSubsystem())
	{
		const IOnlineSubsystem* LoginOSS = LoginSubsystem->GetLoginOSS();
		Json->SetStringField(TEXT("loginOSS"), LoginOSS != nullptr ? LoginOSS->GetSubsystemName().ToString() : FString());
	}

	TArray<TSharedPtr<FJsonValue>> Sessions;
	if (const URH_LocalPlayerSessionSubsystem* SessionSubsystem = Subsystem->GetSessionSubsystem())
	{
		for (const URH_SessionView* Session : SessionSubsystem->GetSessions())
		{
			if (Session != nullptr)
			{
				Sessions.Add(MakeShared<FJsonValueObject>(BuildSessionSummary(Session)));
			}
		}
	}
	Json->SetArrayField(TEXT("sessions"), Sessions);
	return Json;
}

TSharedRef<FJsonObject> FRH_AgentBridgeServer::BuildStatus() const
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();

	TSharedRef<FJsonObject> BridgeJson = MakeShared<FJsonObject>();
	BridgeJson->SetNumberField(TEXT("port"), Port);
	BridgeJson->SetNumberField(TEXT("uptimeSeconds"), FMath::RoundToInt(FPlatformTime::Seconds() - StartTimeSeconds));
	BridgeJson->SetNumberField(TEXT("pendingRequests"), PendingOps.Num());
	BridgeJson->SetNumberField(TEXT("latestEventSeq"), (double)Events->GetLatestSeq());
	BridgeJson->SetBoolField(TEXT("testRunActive"), bTestRunActive);
	Json->SetObjectField(TEXT("bridge"), BridgeJson);

	TSharedRef<FJsonObject> ProcessJson = MakeShared<FJsonObject>();
	ProcessJson->SetNumberField(TEXT("pid"), (double)FPlatformProcess::GetCurrentProcessId());
	ProcessJson->SetStringField(TEXT("role"), IsRunningDedicatedServer() ? TEXT("dedicated_server") : (GIsEditor && !IsRunningGame() ? TEXT("editor") : TEXT("client")));
	ProcessJson->SetStringField(TEXT("project"), FApp::GetProjectName());
	ProcessJson->SetStringField(TEXT("engineVersion"), FEngineVersion::Current().ToString());
	ProcessJson->SetStringField(TEXT("buildConfiguration"), LexToString(FApp::GetBuildConfiguration()));
	Json->SetObjectField(TEXT("process"), ProcessJson);

	UWorld* World = nullptr;
	UGameInstance* GameInstance = GetGameInstance(&World);

	if (World != nullptr)
	{
		TSharedRef<FJsonObject> WorldJson = MakeShared<FJsonObject>();
		WorldJson->SetStringField(TEXT("name"), World->GetName());
		WorldJson->SetStringField(TEXT("map"), World->GetOutermost()->GetName());
		WorldJson->SetStringField(TEXT("netMode"), NetModeToString(World->GetNetMode()));
		WorldJson->SetBoolField(TEXT("hasBegunPlay"), World->HasBegunPlay());
		Json->SetObjectField(TEXT("world"), WorldJson);
	}
	else
	{
		Json->SetField(TEXT("world"), MakeShared<FJsonValueNull>());
	}

	TSharedRef<FJsonObject> RallyHereJson = MakeShared<FJsonObject>();
	FRH_Integration& Integration = FRallyHereIntegrationModule::Get();
	RallyHereJson->SetStringField(TEXT("environmentId"), Integration.GetEnvironmentId());
	RallyHereJson->SetStringField(TEXT("baseUrl"), Integration.GetBaseURL());
	RallyHereJson->SetStringField(TEXT("clientId"), Integration.GetClientId());

	const URH_GameInstanceSubsystem* GameInstanceSubsystem = GameInstance != nullptr ? GameInstance->GetSubsystem<URH_GameInstanceSubsystem>() : nullptr;
	RallyHereJson->SetBoolField(TEXT("hasGameInstanceSubsystem"), GameInstanceSubsystem != nullptr);
	if (GameInstanceSubsystem != nullptr)
	{
		const FAuthContextPtr InstanceAuth = GameInstanceSubsystem->GetAuthContext();
		RallyHereJson->SetBoolField(TEXT("instanceAuthLoggedIn"), InstanceAuth.IsValid() && InstanceAuth->IsLoggedIn());

		if (const URH_GameInstanceSessionSubsystem* SessionSubsystem = GameInstanceSubsystem->GetSessionSubsystem())
		{
			TSharedRef<FJsonObject> InstanceSessionJson = MakeShared<FJsonObject>();
			const URH_JoinedSession* ActiveSession = SessionSubsystem->GetActiveSession();
			const URH_JoinedSession* DesiredSession = SessionSubsystem->GetDesiredSession();
			InstanceSessionJson->SetField(TEXT("active"), ActiveSession != nullptr ? TSharedPtr<FJsonValue>(MakeShared<FJsonValueObject>(BuildSessionSummary(ActiveSession))) : TSharedPtr<FJsonValue>(MakeShared<FJsonValueNull>()));
			InstanceSessionJson->SetField(TEXT("desired"), DesiredSession != nullptr ? TSharedPtr<FJsonValue>(MakeShared<FJsonValueObject>(BuildSessionSummary(DesiredSession))) : TSharedPtr<FJsonValue>(MakeShared<FJsonValueNull>()));
			RallyHereJson->SetObjectField(TEXT("instanceSession"), InstanceSessionJson);
		}
	}
	Json->SetObjectField(TEXT("rallyHere"), RallyHereJson);

	TArray<TSharedPtr<FJsonValue>> LocalPlayers;
	if (GameInstance != nullptr)
	{
		const TArray<ULocalPlayer*>& Players = GameInstance->GetLocalPlayers();
		for (int32 Index = 0; Index < Players.Num(); ++Index)
		{
			if (Players[Index] != nullptr)
			{
				LocalPlayers.Add(MakeShared<FJsonValueObject>(BuildLocalPlayerStatus(Index, Players[Index])));
			}
		}
	}
	Json->SetArrayField(TEXT("localPlayers"), LocalPlayers);

	return Json;
}

void FRH_AgentBridgeServer::HandleStatus(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op)
{
	Op->Complete(200, BuildStatus());
}

void FRH_AgentBridgeServer::HandleExec(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op)
{
	const TSharedPtr<FJsonObject> Body = ParseBody(Request, Op);
	if (!Body.IsValid())
	{
		return;
	}

	FString Command;
	if (!Body->TryGetStringField(TEXT("command"), Command) || Command.TrimStartAndEnd().IsEmpty())
	{
		Op->Fail(400, TEXT("missing 'command'"));
		return;
	}

	UWorld* World = nullptr;
	GetGameInstance(&World);

	FStringOutputDevice Output;
	Output.SetAutoEmitLineTerminator(true);

	FRH_AgentBridgeLogCapture LogCapture;
	GLog->AddOutputDevice(&LogCapture);
	const bool bHandled = GEngine->Exec(World, *Command, Output);
	GLog->RemoveOutputDevice(&LogCapture);

	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("command"), Command);
	Result->SetBoolField(TEXT("handled"), bHandled);
	Result->SetStringField(TEXT("output"), Output.TrimEnd());
	Result->SetArrayField(TEXT("log"), LogCapture.Lines);
	Op->Complete(200, Result);
}

TSharedRef<FJsonObject> FRH_AgentBridgeServer::BuildLoginResult(const FRH_LoginResult& Result)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetBoolField(TEXT("success"), Result.Result == ERHAPI_LoginResult::Success);
	Json->SetStringField(TEXT("result"), ToString(Result.Result));
	Json->SetStringField(TEXT("ossType"), ToString(Result.OSSType));
	Json->SetStringField(TEXT("ossErrorMessage"), Result.OSSErrorMessage);
	Json->SetStringField(TEXT("rallyHereErrorCode"), Result.RallyHereErrorCode);
	Json->SetNumberField(TEXT("privilegeResults"), Result.PrivilegeResults);
	Json->SetBoolField(TEXT("mustAcceptEULA"), Result.bMustAcceptEULA);
	Json->SetBoolField(TEXT("mustAcceptTOS"), Result.bMustAcceptTOS);
	Json->SetBoolField(TEXT("mustAcceptPP"), Result.bMustAcceptPP);

	TArray<TSharedPtr<FJsonValue>> Restrictions;
	for (const FRHAPI_Restriction& Restriction : Result.Restrictions)
	{
		Restrictions.Add(RH_AgentBridgeJson::ModelToJson(Restriction));
	}
	Json->SetArrayField(TEXT("restrictions"), Restrictions);
	return Json;
}

void FRH_AgentBridgeServer::HandleLogin(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op)
{
	const TSharedPtr<FJsonObject> Body = ParseBody(Request, Op);
	if (!Body.IsValid())
	{
		return;
	}

	int32 PlayerIndex = 0;
	Body->TryGetNumberField(TEXT("player"), PlayerIndex);

	ULocalPlayer* LocalPlayer = GetLocalPlayer(PlayerIndex);
	URH_LocalPlayerSubsystem* Subsystem = LocalPlayer != nullptr ? LocalPlayer->GetSubsystem<URH_LocalPlayerSubsystem>() : nullptr;
	URH_LocalPlayerLoginSubsystem* LoginSubsystem = Subsystem != nullptr ? Subsystem->GetLoginSubsystem() : nullptr;
	if (LoginSubsystem == nullptr)
	{
		Op->Fail(409, FString::Printf(TEXT("local player %d has no Rally Here login subsystem (a dedicated server has no local players, it authenticates through its bootstrapper)"), PlayerIndex));
		return;
	}

	bool bAuto = false;
	bool bAcceptEULA = true;
	bool bAcceptTOS = true;
	bool bAcceptPP = true;
	double TimeoutSeconds = 60.0;
	Body->TryGetBoolField(TEXT("auto"), bAuto);
	Body->TryGetBoolField(TEXT("acceptEULA"), bAcceptEULA);
	Body->TryGetBoolField(TEXT("acceptTOS"), bAcceptTOS);
	Body->TryGetBoolField(TEXT("acceptPP"), bAcceptPP);
	Body->TryGetNumberField(TEXT("timeout"), TimeoutSeconds);

	FOnlineAccountCredentials Credentials;
	FString RefreshToken;
	Body->TryGetStringField(TEXT("type"), Credentials.Type);
	Body->TryGetStringField(TEXT("id"), Credentials.Id);
	Body->TryGetStringField(TEXT("token"), Credentials.Token);
	Body->TryGetStringField(TEXT("refreshToken"), RefreshToken);

	Op->SetTimeout(TimeoutSeconds);
	Op->Description = FString::Printf(TEXT("/login (player %d)"), PlayerIndex);

	TWeakPtr<FRH_AgentBridgeServer> WeakServer = AsShared();
	TWeakObjectPtr<ULocalPlayer> WeakLocalPlayer = LocalPlayer;
	const double StartSeconds = FPlatformTime::Seconds();

	const FRH_OnLoginComplete OnComplete = FRH_OnLoginComplete::CreateLambda([WeakServer, WeakLocalPlayer, Op, PlayerIndex, StartSeconds](const FRH_LoginResult& Result)
	{
		TSharedRef<FJsonObject> Json = BuildLoginResult(Result);
		Json->SetNumberField(TEXT("elapsedMs"), FMath::RoundToInt((FPlatformTime::Seconds() - StartSeconds) * 1000.0));

		const TSharedPtr<FRH_AgentBridgeServer> This = WeakServer.Pin();
		if (This.IsValid() && WeakLocalPlayer.IsValid())
		{
			Json->SetObjectField(TEXT("player"), This->BuildLocalPlayerStatus(PlayerIndex, WeakLocalPlayer.Get()));
		}
		Op->Complete(200, Json);
	});

	if (bAuto)
	{
		// Uses AUTH_TYPE= / AUTH_LOGIN= / AUTH_PASSWORD= from the command line, like the game's own auto login.
		LoginSubsystem->SubmitAutoLogin(bAcceptEULA, bAcceptTOS, bAcceptPP, OnComplete);
	}
	else
	{
		LoginSubsystem->SubmitLogin(Credentials, RefreshToken, bAcceptEULA, bAcceptTOS, bAcceptPP, OnComplete);
	}
}

void FRH_AgentBridgeServer::HandleLogout(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op)
{
	const TSharedPtr<FJsonObject> Body = ParseBody(Request, Op);
	if (!Body.IsValid())
	{
		return;
	}

	int32 PlayerIndex = 0;
	double TimeoutSeconds = 15.0;
	Body->TryGetNumberField(TEXT("player"), PlayerIndex);
	Body->TryGetNumberField(TEXT("timeout"), TimeoutSeconds);

	ULocalPlayer* LocalPlayer = GetLocalPlayer(PlayerIndex);
	URH_LocalPlayerSubsystem* Subsystem = LocalPlayer != nullptr ? LocalPlayer->GetSubsystem<URH_LocalPlayerSubsystem>() : nullptr;
	URH_LocalPlayerLoginSubsystem* LoginSubsystem = Subsystem != nullptr ? Subsystem->GetLoginSubsystem() : nullptr;
	if (LoginSubsystem == nullptr)
	{
		Op->Fail(409, FString::Printf(TEXT("local player %d has no Rally Here login subsystem"), PlayerIndex));
		return;
	}

	const bool bWasLoggedIn = Subsystem->IsLoggedIn();
	LoginSubsystem->Logout();

	TWeakPtr<FRH_AgentBridgeServer> WeakServer = AsShared();
	TWeakObjectPtr<ULocalPlayer> WeakLocalPlayer = LocalPlayer;

	auto Respond = [WeakServer, WeakLocalPlayer, Op, PlayerIndex, bWasLoggedIn](bool bForce)
	{
		const TSharedPtr<FRH_AgentBridgeServer> This = WeakServer.Pin();
		const ULocalPlayer* Player = WeakLocalPlayer.Get();
		const URH_LocalPlayerSubsystem* PlayerSubsystem = Player != nullptr ? Player->GetSubsystem<URH_LocalPlayerSubsystem>() : nullptr;
		const bool bLoggedIn = PlayerSubsystem != nullptr && PlayerSubsystem->IsLoggedIn();
		if (bLoggedIn && !bForce)
		{
			return;
		}

		TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetBoolField(TEXT("success"), !bLoggedIn);
		Json->SetBoolField(TEXT("wasLoggedIn"), bWasLoggedIn);
		if (This.IsValid() && Player != nullptr)
		{
			Json->SetObjectField(TEXT("player"), This->BuildLocalPlayerStatus(PlayerIndex, Player));
		}
		Op->Complete(bLoggedIn ? 504 : 200, Json);
	};

	Respond(false);
	if (!Op->bCompleted)
	{
		Op->SetTimeout(TimeoutSeconds);
		Op->Poll = [Respond]() { Respond(false); };
		Op->OnTimeout = [Respond]() { Respond(true); };
	}
}

void FRH_AgentBridgeServer::HandleEvents(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op)
{
	FRH_AgentBridgeEventQuery Query;
	double WaitSeconds = 0.0;

	if (const FString* Value = Request.QueryParams.Find(TEXT("since")))
	{
		Query.Since = FCString::Atoi64(**Value);
	}
	if (const FString* Value = Request.QueryParams.Find(TEXT("limit")))
	{
		Query.Limit = FMath::Clamp(FCString::Atoi(**Value), 1, 5000);
	}
	if (const FString* Value = Request.QueryParams.Find(TEXT("category")))
	{
		Query.Category = *Value;
	}
	if (const FString* Value = Request.QueryParams.Find(TEXT("contains")))
	{
		Query.Contains = *Value;
	}
	if (const FString* Value = Request.QueryParams.Find(TEXT("verbosity")))
	{
		Query.MaxVerbosity = FRH_AgentBridgeEventBuffer::VerbosityFromString(*Value, ELogVerbosity::All);
	}
	if (const FString* Value = Request.QueryParams.Find(TEXT("type")))
	{
		Query.TypeFilter = Value->Equals(TEXT("log"), ESearchCase::IgnoreCase) ? 1 : (Value->Equals(TEXT("event"), ESearchCase::IgnoreCase) ? 2 : 0);
	}
	if (const FString* Value = Request.QueryParams.Find(TEXT("wait")))
	{
		WaitSeconds = FMath::Clamp(FCString::Atod(**Value), 0.0, 300.0);
	}

	TSharedPtr<FRH_AgentBridgeEventBuffer> Buffer = Events;
	auto Respond = [Buffer, Query, Op](bool bForce)
	{
		TArray<TSharedPtr<FJsonValue>> Entries;
		int64 OldestSeq = 0;
		bool bTruncated = false;
		const int64 Next = Buffer->Query(Query, Entries, OldestSeq, bTruncated);
		if (Entries.Num() == 0 && !bForce)
		{
			return;
		}

		TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetNumberField(TEXT("next"), (double)Next);
		Json->SetNumberField(TEXT("latest"), (double)Buffer->GetLatestSeq());
		Json->SetNumberField(TEXT("oldest"), (double)OldestSeq);
		Json->SetBoolField(TEXT("truncated"), bTruncated);
		// Entries between since and oldest were overwritten before they could be read.
		Json->SetBoolField(TEXT("dropped"), OldestSeq > Query.Since + 1);
		Json->SetNumberField(TEXT("count"), Entries.Num());
		Json->SetArrayField(TEXT("events"), Entries);
		Op->Complete(200, Json);
	};

	Respond(WaitSeconds <= 0.0);
	if (!Op->bCompleted)
	{
		// Long poll, answer as soon as something matches or with an empty list at the deadline.
		Op->SetTimeout(WaitSeconds);
		Op->Poll = [Respond]() { Respond(false); };
		Op->OnTimeout = [Respond]() { Respond(true); };
	}
}

void FRH_AgentBridgeServer::HandleQuit(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetBoolField(TEXT("quitting"), true);
	Json->SetNumberField(TEXT("pid"), (double)FPlatformProcess::GetCurrentProcessId());
	Op->Complete(200, Json);

	// Give the HTTP connection a moment to flush the response before the engine starts shutting down.
	bQuitRequested = true;
	QuitAtSeconds = FPlatformTime::Seconds() + 0.25;
}

void FRH_AgentBridgeServer::HookLocalPlayers()
{
	const UGameInstance* GameInstance = GetGameInstance();
	if (GameInstance == nullptr)
	{
		return;
	}

	const TArray<ULocalPlayer*>& Players = GameInstance->GetLocalPlayers();
	for (int32 Index = 0; Index < Players.Num(); ++Index)
	{
		ULocalPlayer* LocalPlayer = Players[Index];
		if (LocalPlayer == nullptr || HookedLocalPlayers.Contains(LocalPlayer))
		{
			continue;
		}

		URH_LocalPlayerSubsystem* Subsystem = LocalPlayer->GetSubsystem<URH_LocalPlayerSubsystem>();
		if (Subsystem == nullptr)
		{
			continue;
		}
		HookedLocalPlayers.Add(LocalPlayer);

		if (URH_LocalPlayerLoginSubsystem* LoginSubsystem = Subsystem->GetLoginSubsystem())
		{
			LoginSubsystem->OnLoginComplete.AddSP(this, &FRH_AgentBridgeServer::OnLoginCompleteEvent, Index);
		}

		if (URH_LocalPlayerSessionSubsystem* SessionSubsystem = Subsystem->GetSessionSubsystem())
		{
			SessionSubsystem->OnSessionAddedDelegate.AddSP(this, &FRH_AgentBridgeServer::OnSessionEvent, FString(TEXT("session_added")), Index);
			SessionSubsystem->OnSessionUpdatedDelegate.AddSP(this, &FRH_AgentBridgeServer::OnSessionEvent, FString(TEXT("session_updated")), Index);
			SessionSubsystem->OnSessionRemovedDelegate.AddSP(this, &FRH_AgentBridgeServer::OnSessionEvent, FString(TEXT("session_removed")), Index);
		}

		if (const FAuthContextPtr AuthContext = Subsystem->GetAuthContext())
		{
			TWeakPtr<FRH_AgentBridgeEventBuffer> WeakEvents = Events;
			AuthContext->OnLogout().AddLambda([WeakEvents, Index](bool bRefreshTokenExpired)
			{
				if (const TSharedPtr<FRH_AgentBridgeEventBuffer> PinnedEvents = WeakEvents.Pin())
				{
					TSharedRef<FJsonObject> Data = MakeShared<FJsonObject>();
					Data->SetNumberField(TEXT("player"), Index);
					Data->SetBoolField(TEXT("refreshTokenExpired"), bRefreshTokenExpired);
					PinnedEvents->AddEvent(TEXT("logout"), FString::Printf(TEXT("Local player %d logged out"), Index), Data);
				}
			});
		}

		TSharedRef<FJsonObject> Data = MakeShared<FJsonObject>();
		Data->SetNumberField(TEXT("player"), Index);
		Events->AddEvent(TEXT("local_player_added"), FString::Printf(TEXT("Local player %d is available"), Index), Data);
	}
}

void FRH_AgentBridgeServer::OnLoginCompleteEvent(const FRH_LoginResult& Result, int32 PlayerIndex)
{
	TSharedRef<FJsonObject> Data = BuildLoginResult(Result);
	Data->SetNumberField(TEXT("player"), PlayerIndex);
	if (const URH_LocalPlayerSubsystem* Subsystem = GetLocalPlayerSubsystem(PlayerIndex))
	{
		Data->SetStringField(TEXT("playerUuid"), GuidToString(Subsystem->GetPlayerUuid()));
	}
	Events->AddEvent(TEXT("login_complete"), FString::Printf(TEXT("Local player %d login: %s"), PlayerIndex, *ToString(Result.Result)), Data);
}

void FRH_AgentBridgeServer::OnSessionEvent(URH_SessionView* Session, FString EventName, int32 PlayerIndex)
{
	if (Session == nullptr)
	{
		return;
	}

	TSharedRef<FJsonObject> Data = BuildSessionSummary(Session);
	Data->SetNumberField(TEXT("player"), PlayerIndex);
	Events->AddEvent(EventName, FString::Printf(TEXT("Local player %d %s %s (%s)"), PlayerIndex, *EventName, *Session->GetSessionId(), *Session->GetSessionType()), Data);
}

#if RH_AGENTBRIDGE_WITH_AUTOMATION

namespace
{
	void CollectTestReports(const TArray<TSharedPtr<IAutomationReport>>& Reports, TArray<TSharedPtr<FJsonValue>>& OutTests, int32& OutPassed, int32& OutFailed, int32& OutOther)
	{
		for (const TSharedPtr<IAutomationReport>& Report : Reports)
		{
			if (!Report.IsValid())
			{
				continue;
			}

			if (Report->IsParent())
			{
				CollectTestReports(Report->GetChildReports(), OutTests, OutPassed, OutFailed, OutOther);
				continue;
			}

			if (!Report->IsEnabled())
			{
				continue;
			}

			const EAutomationState State = Report->GetState(0, 0);
			if (State == EAutomationState::NotRun)
			{
				continue;
			}

			const FAutomationTestResults& Results = Report->GetResults(0, 0);

			TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
			Json->SetStringField(TEXT("name"), Report->GetDisplayName());
			Json->SetStringField(TEXT("path"), Report->GetFullTestPath());
			Json->SetStringField(TEXT("state"), AutomationStateToString(State));
			Json->SetNumberField(TEXT("durationSeconds"), Results.Duration);

			TArray<TSharedPtr<FJsonValue>> Errors;
			TArray<TSharedPtr<FJsonValue>> Warnings;
			TArray<TSharedPtr<FJsonValue>> Infos;
			for (const FAutomationExecutionEntry& Entry : Results.GetEntries())
			{
				TArray<TSharedPtr<FJsonValue>>& Target = Entry.Event.Type == EAutomationEventType::Error ? Errors : (Entry.Event.Type == EAutomationEventType::Warning ? Warnings : Infos);
				Target.Add(MakeShared<FJsonValueString>(Entry.Event.Message));
			}
			Json->SetArrayField(TEXT("errors"), Errors);
			Json->SetArrayField(TEXT("warnings"), Warnings);
			Json->SetArrayField(TEXT("info"), Infos);
			OutTests.Add(MakeShared<FJsonValueObject>(Json));

			if (State == EAutomationState::Success)
			{
				++OutPassed;
			}
			else if (State == EAutomationState::Fail)
			{
				++OutFailed;
			}
			else
			{
				++OutOther;
			}
		}
	}
}

void FRH_AgentBridgeServer::OnAutomationTestsComplete()
{
	bTestRunComplete = true;
}

TSharedRef<FJsonObject> FRH_AgentBridgeServer::BuildTestReport(bool& bOutAllPassed) const
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	TArray<TSharedPtr<FJsonValue>> Tests;
	int32 Passed = 0;
	int32 Failed = 0;
	int32 Other = 0;

	IAutomationControllerManagerRef Controller = IAutomationControllerModule::Get().GetAutomationController();
	if (Controller->GetNumDeviceClusters() > 0)
	{
		CollectTestReports(Controller->GetEnabledReports(), Tests, Passed, Failed, Other);
	}

	bOutAllPassed = Tests.Num() > 0 && Failed == 0 && Other == 0;
	Json->SetBoolField(TEXT("success"), bOutAllPassed);
	Json->SetNumberField(TEXT("total"), Tests.Num());
	Json->SetNumberField(TEXT("passed"), Passed);
	Json->SetNumberField(TEXT("failed"), Failed);
	Json->SetNumberField(TEXT("notFinished"), Other);
	Json->SetArrayField(TEXT("tests"), Tests);
	return Json;
}

#endif // RH_AGENTBRIDGE_WITH_AUTOMATION

void FRH_AgentBridgeServer::HandleTest(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op)
{
#if RH_AGENTBRIDGE_WITH_AUTOMATION
	const TSharedPtr<FJsonObject> Body = ParseBody(Request, Op);
	if (!Body.IsValid())
	{
		return;
	}

	FString Filter;
	double TimeoutSeconds = 600.0;
	Body->TryGetNumberField(TEXT("timeout"), TimeoutSeconds);
	if (!Body->TryGetStringField(TEXT("filter"), Filter) || Filter.TrimStartAndEnd().IsEmpty() || Filter.Contains(TEXT(";")))
	{
		Op->Fail(400, TEXT("missing 'filter' (a test name prefix such as RHAutomation.Live, without ';')"));
		return;
	}

	if (bTestRunActive)
	{
		Op->Fail(409, TEXT("a test run is already active"));
		return;
	}

	UWorld* World = nullptr;
	GetGameInstance(&World);

	IAutomationControllerManagerRef Controller = IAutomationControllerModule::Get().GetAutomationController();
	bTestRunActive = true;
	bTestRunComplete = false;
	TestsCompleteHandle = Controller->OnTestsComplete().AddSP(this, &FRH_AgentBridgeServer::OnAutomationTestsComplete);

	const int64 StartSeq = Events->GetLatestSeq();
	const double StartSeconds = FPlatformTime::Seconds();

	// Same path as -ExecCmds="Automation RunTests <filter>", "Now" skips the start delay.
	FStringOutputDevice Output;
	GEngine->Exec(World, *FString::Printf(TEXT("Automation RunTests %s;Now"), *Filter), Output);

	Op->SetTimeout(TimeoutSeconds);
	Op->Description = FString::Printf(TEXT("/test (%s)"), *Filter);

	auto Finish = [this, Op, Filter, StartSeconds](int32 Code, const FString& Error)
	{
		bool bAllPassed = false;
		TSharedRef<FJsonObject> Report = BuildTestReport(bAllPassed);
		Report->SetStringField(TEXT("filter"), Filter);
		Report->SetNumberField(TEXT("elapsedSeconds"), FPlatformTime::Seconds() - StartSeconds);
		if (!Error.IsEmpty())
		{
			Report->SetBoolField(TEXT("success"), false);
			Report->SetStringField(TEXT("error"), Error);
		}

		IAutomationControllerModule::Get().GetAutomationController()->OnTestsComplete().Remove(TestsCompleteHandle);
		TestsCompleteHandle.Reset();
		bTestRunActive = false;
		Op->Complete(Code, Report);
	};

	// The op is owned by this server and dropped in Stop(), so capturing this is safe.
	Op->Poll = [this, Finish, StartSeq]()
	{
		if (bTestRunComplete)
		{
			Finish(200, FString());
			return;
		}

		// The command line runner reports "no tests matched" and "no workers" as errors and then goes idle.
		FRH_AgentBridgeEventQuery Query;
		Query.Since = StartSeq;
		Query.Category = TEXT("LogAutomationCommandLine");
		Query.MaxVerbosity = ELogVerbosity::Error;
		Query.TypeFilter = 1;
		Query.Limit = 1;
		TArray<TSharedPtr<FJsonValue>> Entries;
		int64 OldestSeq = 0;
		bool bTruncated = false;
		Events->Query(Query, Entries, OldestSeq, bTruncated);
		if (Entries.Num() > 0)
		{
			Finish(404, Entries[0]->AsObject()->GetStringField(TEXT("message")));
		}
	};
	Op->OnTimeout = [Finish]()
	{
		Finish(504, TEXT("timed out waiting for the test run to complete"));
	};
#else
	Op->Fail(501, TEXT("this build has no automation controller"));
#endif
}
