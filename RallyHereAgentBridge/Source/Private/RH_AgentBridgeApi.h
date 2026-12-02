// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "RallyHereAPIBaseModel.h"
#include "RallyHereAPIAuthContext.h"

/**
 * An arbitrary request against the Rally Here web API. Path is relative to the environment base URL and
 * already includes the query string.
 */
struct FRH_AgentBridgeApiRequest : public RallyHereAPI::FRequest
{
	FRH_AgentBridgeApiRequest();

	virtual bool SetupHttpRequest(const FHttpRequestRef& HttpRequest) const override;
	virtual FString ComputePath() const override { return Path; }
	virtual FName GetSimplifiedPath() const override;
	virtual FName GetSimplifiedPathWithVerb() const override;
	virtual TSharedPtr<RallyHereAPI::FAuthContext> GetAuthContext() const override { return AuthContext; }

	FString Verb;
	FString Path;
	/** Raw request body, sent as ContentType when set. */
	TOptional<FString> Body;
	FString ContentType;
	TMap<FString, FString> Headers;
	float TimeoutSeconds = 0.0f;
	/** Auth context whose bearer token is attached, null sends the request without authorization. */
	TSharedPtr<RallyHereAPI::FAuthContext> AuthContext;
};

/** Response for FRH_AgentBridgeApiRequest, the payload is left untyped. */
struct FRH_AgentBridgeApiResponse : public RallyHereAPI::FResponse
{
	explicit FRH_AgentBridgeApiResponse(RallyHereAPI::FRequestMetadata InRequestMetadata)
		: FResponse(MoveTemp(InRequestMetadata))
	{
	}

	virtual bool FromJson(const TSharedPtr<FJsonValue>& JsonValue) override { return true; }
};

DECLARE_DELEGATE_OneParam(FRH_AgentBridgeApiDelegate, const FRH_AgentBridgeApiResponse&);

/**
 * Untyped pass-through API. It goes through the same request queue (FRallyHereAPIHttpRequester), retry
 * manager and auth context handling (including the refresh-and-retry on 401/403) as the generated APIs,
 * so a call made here behaves like one made by the game.
 */
class FRH_AgentBridgeApi : public RallyHereAPI::FAPI
{
public:
	FRH_AgentBridgeApi();

	FHttpRequestPtr Send(const FRH_AgentBridgeApiRequest& Request, const FRH_AgentBridgeApiDelegate& Delegate);

private:
	void OnSendResponse(FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded, FRH_AgentBridgeApiDelegate Delegate,
		RallyHereAPI::FRequestMetadata RequestMetadata, TSharedPtr<RallyHereAPI::FAuthContext> AuthContextForRetry, int32 Priority);
};
