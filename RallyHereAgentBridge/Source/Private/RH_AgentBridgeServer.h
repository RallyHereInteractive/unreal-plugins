// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "HttpResultCallback.h"
#include "HttpRouteHandle.h"
#include "HttpServerRequest.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtr.h"

class FRH_AgentBridgeApi;
class FRH_AgentBridgeEventBuffer;
class IHttpRouter;
class UGameInstance;
class ULocalPlayer;
class URH_AgentBridgeCallbackReceiver;
class URH_LocalPlayerSubsystem;
class URH_SessionView;
struct FRH_LoginResult;

/**
 * One HTTP request that has not been answered yet. Handlers either complete it immediately or keep it
 * and complete it from a later game thread callback, the game thread is never blocked waiting.
 */
struct FRH_AgentBridgePendingOp
{
	FHttpResultCallback OnComplete;
	FString Description;
	double DeadlineSeconds = 0.0;
	bool bCompleted = false;
	/** Optional, called every tick until the op completes. */
	TFunction<void()> Poll;
	/** Optional, called instead of the default 504 response when the deadline passes. Must complete the op. */
	TFunction<void()> OnTimeout;

	void Complete(int32 Code, const TSharedRef<FJsonObject>& Body);
	void Fail(int32 Code, const FString& Error);
	void SetTimeout(double Seconds);
};

typedef TSharedRef<FRH_AgentBridgePendingOp> FRH_AgentBridgeOpRef;

/**
 * JSON over HTTP server bound to the loopback interface, built on the engine HTTPServer module.
 * The HTTP server module dispatches requests from its game thread ticker, so every handler runs on the
 * game thread and may touch game state directly.
 */
class FRH_AgentBridgeServer : public TSharedFromThis<FRH_AgentBridgeServer>
{
public:
	FRH_AgentBridgeServer();
	~FRH_AgentBridgeServer();

	bool Start(uint32 InPort);
	void Stop();

private:
	typedef void (FRH_AgentBridgeServer::*FHandler)(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op);

	void BindRoute(const TCHAR* Path, EHttpServerRequestVerbs Verbs, FHandler Handler, const TCHAR* Help);
	bool HandleRequest(const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete, FHandler Handler, FString Path);
	bool Tick(float DeltaTime);

	// Endpoints
	void HandleIndex(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op);
	void HandleStatus(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op);
	void HandleExec(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op);
	void HandleLogin(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op);
	void HandleLogout(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op);
	void HandleApi(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op);
	void HandleSubsystems(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op);
	void HandleObject(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op);
	void HandleCall(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op);
	void HandleEvents(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op);
	void HandleTest(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op);
	void HandleQuit(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op);

	// Helpers
	UGameInstance* GetGameInstance(UWorld** OutWorld = nullptr) const;
	ULocalPlayer* GetLocalPlayer(int32 Index) const;
	URH_LocalPlayerSubsystem* GetLocalPlayerSubsystem(int32 Index) const;
	TSharedRef<FJsonObject> BuildStatus() const;
	TSharedRef<FJsonObject> BuildLocalPlayerStatus(int32 Index, const ULocalPlayer* LocalPlayer) const;
	static TSharedRef<FJsonObject> BuildSessionSummary(const URH_SessionView* Session);
	static TSharedRef<FJsonObject> BuildLoginResult(const FRH_LoginResult& Result);
	/** Parses the request body as a JSON object. An empty body yields an empty object, invalid JSON fails the op. */
	static TSharedPtr<FJsonObject> ParseBody(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op);

	// Event sources
	void HookLocalPlayers();
	void OnLoginCompleteEvent(const FRH_LoginResult& Result, int32 PlayerIndex);
	void OnSessionEvent(URH_SessionView* Session, FString EventName, int32 PlayerIndex);

#if RH_AGENTBRIDGE_WITH_AUTOMATION
	void OnAutomationTestsComplete();
	TSharedRef<FJsonObject> BuildTestReport(bool& bOutAllPassed) const;
#endif

	uint32 Port = 0;
	double StartTimeSeconds = 0.0;
	TSharedPtr<IHttpRouter> Router;
	TArray<FHttpRouteHandle> RouteHandles;
	TArray<TSharedPtr<FJsonValue>> RouteHelp;
	FTSTicker::FDelegateHandle TickHandle;

	TSharedPtr<FRH_AgentBridgeEventBuffer> Events;
	TSharedPtr<FRH_AgentBridgeApi> Api;
	TArray<FRH_AgentBridgeOpRef> PendingOps;
	TSet<TWeakObjectPtr<ULocalPlayer>> HookedLocalPlayers;

	/** Receivers of finished /call requests, released on the next tick (never from inside their own callback). */
	TArray<TStrongObjectPtr<URH_AgentBridgeCallbackReceiver>> RetiredReceivers;

	bool bQuitRequested = false;
	double QuitAtSeconds = 0.0;

	bool bTestRunActive = false;
	bool bTestRunComplete = false;
	FDelegateHandle TestsCompleteHandle;
};
