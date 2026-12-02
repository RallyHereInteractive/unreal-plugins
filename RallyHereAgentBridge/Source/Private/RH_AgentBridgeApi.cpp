// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_AgentBridgeApi.h"
#include "RH_AgentBridgeLog.h"
#include "RallyHereAPIHelpers.h"
#include "RallyHereAPIHttpRequester.h"
#include "RallyHereIntegrationModule.h"

FRH_AgentBridgeApiRequest::FRH_AgentBridgeApiRequest()
	: FRequest()
	, ContentType(TEXT("application/json"))
{
}

FName FRH_AgentBridgeApiRequest::GetSimplifiedPath() const
{
	FString PathOnly = Path;
	int32 QueryIndex = INDEX_NONE;
	if (PathOnly.FindChar(TEXT('?'), QueryIndex))
	{
		PathOnly.LeftInline(QueryIndex);
	}
	return FName(*PathOnly);
}

FName FRH_AgentBridgeApiRequest::GetSimplifiedPathWithVerb() const
{
	return FName(*FString::Printf(TEXT("%s %s"), *Verb, *GetSimplifiedPath().ToString()));
}

bool FRH_AgentBridgeApiRequest::SetupHttpRequest(const FHttpRequestRef& HttpRequest) const
{
	HttpRequest->SetVerb(Verb);

	for (const TPair<FString, FString>& Header : Headers)
	{
		HttpRequest->SetHeader(Header.Key, Header.Value);
	}

	if (AuthContext.IsValid() && !AuthContext->AddBearerToken(HttpRequest) && !PendingMetadataFlags.bDisableAuthRequirement)
	{
		UE_LOG(LogRallyHereAgentBridge, Error, TEXT("FRH_AgentBridgeApiRequest - failed to add bearer token"));
		return false;
	}

	if (Body.IsSet())
	{
		HttpRequest->SetHeader(TEXT("Content-Type"), ContentType);
		HttpRequest->SetContentAsString(Body.GetValue());
	}

	if (TimeoutSeconds > 0.0f)
	{
		HttpRequest->SetTimeout(TimeoutSeconds);
	}

	return true;
}

FRH_AgentBridgeApi::FRH_AgentBridgeApi()
	: FAPI()
{
	Name = FName(TEXT("AgentBridge"));
}

FHttpRequestPtr FRH_AgentBridgeApi::Send(const FRH_AgentBridgeApiRequest& Request, const FRH_AgentBridgeApiDelegate& Delegate)
{
	// Follow the integration so base URL changes (rh.setbaseurl / rh.setenvid) apply here too.
	FRH_Integration& Integration = FRallyHereIntegrationModule::Get();
	FString BaseUrl = Integration.GetBaseURL();
	while (BaseUrl.EndsWith(TEXT("/")))
	{
		BaseUrl.LeftChopInline(1);
	}
	SetURL(BaseUrl);

	if (Integration.GetRetryManager().IsValid())
	{
		SetHttpRetryManager(Integration.GetRetryManager().ToSharedRef());
	}

	if (!IsValid())
	{
		return nullptr;
	}

	const int32 Priority = DefaultRallyHereAPIPriority;

	// This mirrors the body of the generated API calls (see ConfigAPI.cpp).
	TSharedPtr<RallyHereAPI::FRallyHereAPIHttpRequestData> RequestData = MakeShared<RallyHereAPI::FRallyHereAPIHttpRequestData>(CreateHttpRequest(Request), AsShared(), Priority);
	RequestData->HttpRequest->SetURL(*(Url + Request.ComputePath()));

	for (const auto& It : AdditionalHeaderParams)
	{
		RequestData->HttpRequest->SetHeader(It.Key, It.Value);
	}

	if (!Request.SetupHttpRequest(RequestData->HttpRequest))
	{
		return nullptr;
	}

	Request.OnModifyRequest().Broadcast(Request, RequestData->HttpRequest);

	RallyHereAPI::FRequestMetadata Metadata = Request.GetRequestMetadata();
	Metadata.SimplifiedPath = Request.GetSimplifiedPath();
	Metadata.SimplifiedPathWithVerb = Request.GetSimplifiedPathWithVerb();
	Request.SetMetadataFlags(Metadata);
	RequestData->SetMetadata(Metadata);

	FHttpRequestCompleteDelegate ResponseDelegate;
	ResponseDelegate.BindSP(this, &FRH_AgentBridgeApi::OnSendResponse, Delegate, RequestData->Metadata, Request.GetAuthContext(), Priority);
	RequestData->SetDelegate(ResponseDelegate);

	RallyHereAPI::FRallyHereAPIHttpRequester* HttpRequester = RallyHereAPI::FRallyHereAPIHttpRequester::Get();
	if (HttpRequester == nullptr)
	{
		UE_LOG(LogRallyHereAgentBridge, Error, TEXT("Rally Here HTTP requester is not initialized"));
		return nullptr;
	}

	HttpRequester->EnqueueHttpRequest(RequestData);
	return RequestData->HttpRequest;
}

void FRH_AgentBridgeApi::OnSendResponse(FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bSucceeded, FRH_AgentBridgeApiDelegate Delegate,
	RallyHereAPI::FRequestMetadata RequestMetadata, TSharedPtr<RallyHereAPI::FAuthContext> AuthContextForRetry, int32 Priority)
{
	FHttpRequestCompleteDelegate ResponseDelegate;

	if (AuthContextForRetry)
	{
		// An included auth context means this request may be retried once after a token refresh. The retry
		// is bound with a null context so that it can not loop.
		ResponseDelegate.BindSP(this, &FRH_AgentBridgeApi::OnSendResponse, Delegate, RequestMetadata, TSharedPtr<RallyHereAPI::FAuthContext>(), Priority);
	}

	TSharedRef<FRH_AgentBridgeApiResponse> Response = MakeShared<FRH_AgentBridgeApiResponse>(RequestMetadata);

	auto CompletionDelegate = FSimpleDelegate::CreateLambda([Delegate, Response]()
	{
		Delegate.ExecuteIfBound(Response.Get());
	});

	HandleResponse(HttpRequest, HttpResponse, bSucceeded, AuthContextForRetry, Response, ResponseDelegate, CompletionDelegate, RequestMetadata, Priority);
}
