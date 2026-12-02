// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

// The /api pass-through and the reflection endpoints (/subsystems, /object, /call) of FRH_AgentBridgeServer.

#include "RH_AgentBridgeServer.h"
#include "RH_AgentBridgeApi.h"
#include "RH_AgentBridgeCallbackReceiver.h"
#include "RH_AgentBridgeLog.h"
#include "RH_AgentBridgeReflection.h"

#include "Async/Async.h"
#include "Engine/GameInstance.h"
#include "Engine/LocalPlayer.h"
#include "GenericPlatform/GenericPlatformHttp.h"
#include "Interfaces/IHttpResponse.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"

#include "RH_GameInstanceSubsystem.h"
#include "RH_LocalPlayerSubsystem.h"

namespace
{
	/** Appends key=value for a scalar, or one pair per element for an array. */
	void AppendQueryParam(TArray<FString>& OutParams, const FString& Key, const TSharedPtr<FJsonValue>& Value)
	{
		if (!Value.IsValid() || Value->Type == EJson::Null)
		{
			return;
		}

		if (Value->Type == EJson::Array)
		{
			for (const TSharedPtr<FJsonValue>& Element : Value->AsArray())
			{
				AppendQueryParam(OutParams, Key, Element);
			}
			return;
		}

		FString Text;
		if (Value->Type == EJson::Boolean)
		{
			Text = Value->AsBool() ? TEXT("true") : TEXT("false");
		}
		else if (!Value->TryGetString(Text))
		{
			return;
		}

		OutParams.Add(FGenericPlatformHttp::UrlEncode(Key) + TEXT("=") + FGenericPlatformHttp::UrlEncode(Text));
	}

	/** Shared between a /call request and the delegate receivers it created. */
	struct FRH_AgentBridgeCallState
	{
		TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
		TArray<TStrongObjectPtr<URH_AgentBridgeCallbackReceiver>> Receivers;
		bool bInvokeReturned = false;
		bool bCallbackFired = false;
		bool bFinished = false;
		bool bRedact = true;
	};
}

void FRH_AgentBridgeServer::HandleApi(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op)
{
	const TSharedPtr<FJsonObject> Body = ParseBody(Request, Op);
	if (!Body.IsValid())
	{
		return;
	}

	FRH_AgentBridgeApiRequest ApiRequest;
	ApiRequest.Verb = TEXT("GET");
	Body->TryGetStringField(TEXT("method"), ApiRequest.Verb);
	ApiRequest.Verb.ToUpperInline();

	if (!Body->TryGetStringField(TEXT("path"), ApiRequest.Path) || !ApiRequest.Path.StartsWith(TEXT("/")))
	{
		Op->Fail(400, TEXT("missing 'path' (relative to the environment base URL, starting with '/')"));
		return;
	}

	const TSharedPtr<FJsonObject>* QueryObject = nullptr;
	if (Body->TryGetObjectField(TEXT("query"), QueryObject))
	{
		TArray<FString> QueryParams;
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : (*QueryObject)->Values)
		{
			AppendQueryParam(QueryParams, Pair.Key, Pair.Value);
		}
		if (QueryParams.Num() > 0)
		{
			ApiRequest.Path += (ApiRequest.Path.Contains(TEXT("?")) ? TEXT("&") : TEXT("?")) + FString::Join(QueryParams, TEXT("&"));
		}
	}

	const TSharedPtr<FJsonObject>* HeadersObject = nullptr;
	if (Body->TryGetObjectField(TEXT("headers"), HeadersObject))
	{
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : (*HeadersObject)->Values)
		{
			FString HeaderValue;
			if (Pair.Value.IsValid() && Pair.Value->TryGetString(HeaderValue))
			{
				ApiRequest.Headers.Add(Pair.Key, HeaderValue);
			}
		}
	}

	const TSharedPtr<FJsonValue> RequestBody = Body->TryGetField(TEXT("body"));
	if (RequestBody.IsValid() && RequestBody->Type != EJson::Null)
	{
		if (RequestBody->Type == EJson::String && Body->HasField(TEXT("contentType")))
		{
			// A string together with an explicit content type is sent verbatim.
			ApiRequest.Body = RequestBody->AsString();
			Body->TryGetStringField(TEXT("contentType"), ApiRequest.ContentType);
		}
		else
		{
			FString BodyText;
			TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&BodyText);
			FJsonSerializer::Serialize(RequestBody, FString(), Writer);
			ApiRequest.Body = BodyText;
		}
	}

	int32 PlayerIndex = 0;
	double TimeoutSeconds = 30.0;
	bool bRedact = true;
	FString AuthMode = TEXT("auto");
	Body->TryGetNumberField(TEXT("player"), PlayerIndex);
	Body->TryGetNumberField(TEXT("timeout"), TimeoutSeconds);
	Body->TryGetBoolField(TEXT("redact"), bRedact);
	Body->TryGetStringField(TEXT("auth"), AuthMode);
	AuthMode.ToLowerInline();

	// Resolve the auth context exactly as SDK code would get it: from the local player, or from the game
	// instance (which is what a dedicated server logs in with).
	const UGameInstance* GameInstance = GetGameInstance();
	const URH_LocalPlayerSubsystem* PlayerSubsystem = GetLocalPlayerSubsystem(PlayerIndex);
	const URH_GameInstanceSubsystem* InstanceSubsystem = GameInstance != nullptr ? GameInstance->GetSubsystem<URH_GameInstanceSubsystem>() : nullptr;
	const FAuthContextPtr PlayerAuth = PlayerSubsystem != nullptr ? PlayerSubsystem->GetAuthContext() : nullptr;
	const FAuthContextPtr InstanceAuth = InstanceSubsystem != nullptr ? InstanceSubsystem->GetAuthContext() : nullptr;

	if (AuthMode == TEXT("auto"))
	{
		if (PlayerAuth.IsValid() && PlayerAuth->IsLoggedIn())
		{
			AuthMode = TEXT("player");
		}
		else if (InstanceAuth.IsValid() && InstanceAuth->IsLoggedIn())
		{
			AuthMode = TEXT("instance");
		}
		else
		{
			AuthMode = PlayerAuth.IsValid() ? TEXT("player") : TEXT("instance");
		}
	}

	if (AuthMode == TEXT("none"))
	{
		ApiRequest.SetDisableAuthRequirement(true);
	}
	else if (AuthMode == TEXT("player") || AuthMode == TEXT("instance"))
	{
		ApiRequest.AuthContext = AuthMode == TEXT("player") ? PlayerAuth : InstanceAuth;
		if (!ApiRequest.AuthContext.IsValid() || !ApiRequest.AuthContext->IsLoggedIn())
		{
			Op->Fail(409, FString::Printf(TEXT("the %s auth context is not logged in (POST /login first, or pass \"auth\":\"none\" for an unauthenticated request)"), *AuthMode));
			return;
		}
	}
	else
	{
		Op->Fail(400, TEXT("'auth' must be one of auto, player, instance, none"));
		return;
	}

	ApiRequest.TimeoutSeconds = (float)TimeoutSeconds;
	// Leave room for one refresh-and-retry round trip on top of the request timeout.
	Op->SetTimeout(TimeoutSeconds * 2.0 + 10.0);
	Op->Description = FString::Printf(TEXT("/api %s %s"), *ApiRequest.Verb, *ApiRequest.Path);

	const double StartSeconds = FPlatformTime::Seconds();
	const FString Verb = ApiRequest.Verb;
	const FString Path = ApiRequest.Path;

	const FHttpRequestPtr HttpRequest = Api->Send(ApiRequest, FRH_AgentBridgeApiDelegate::CreateLambda(
		[Op, bRedact, AuthMode, Verb, Path, StartSeconds](const FRH_AgentBridgeApiResponse& Response)
	{
		// Only the HTTP response outlives this callback, copy what is needed out of the response object.
		const FHttpResponsePtr HttpResponse = Response.GetHttpResponse();
		// Not Response.IsSuccessful(): that is false for every non 2xx status, which is still an answer.
		const bool bConnected = HttpResponse.IsValid() && HttpResponse->GetResponseCode() > 0;

		auto Finish = [Op, bRedact, AuthMode, Verb, Path, StartSeconds, HttpResponse, bConnected]()
		{
			TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
			Json->SetStringField(TEXT("method"), Verb);
			Json->SetStringField(TEXT("path"), Path);
			Json->SetStringField(TEXT("auth"), AuthMode);
			Json->SetNumberField(TEXT("elapsedMs"), FMath::RoundToInt((FPlatformTime::Seconds() - StartSeconds) * 1000.0));

			if (!bConnected)
			{
				Json->SetStringField(TEXT("error"), TEXT("the request did not get a response (connection failure or timeout)"));
				Op->Complete(502, Json);
				return;
			}

			const int32 Status = HttpResponse->GetResponseCode();
			Json->SetNumberField(TEXT("status"), Status);
			Json->SetBoolField(TEXT("ok"), Status >= 200 && Status < 300);
			Json->SetStringField(TEXT("url"), HttpResponse->GetURL());

			TSharedRef<FJsonObject> HeadersJson = MakeShared<FJsonObject>();
			for (const FString& Header : HttpResponse->GetAllHeaders())
			{
				FString Key;
				FString Value;
				if (Header.Split(TEXT(":"), &Key, &Value))
				{
					HeadersJson->SetStringField(Key.TrimStartAndEnd().ToLower(), Value.TrimStartAndEnd());
				}
			}
			Json->SetObjectField(TEXT("headers"), HeadersJson);

			const FString Content = HttpResponse->GetContentAsString();
			const TSharedPtr<FJsonValue> Parsed = RH_AgentBridgeJson::Parse(Content);
			if (Parsed.IsValid())
			{
				if (bRedact)
				{
					RH_AgentBridgeJson::Redact(Parsed);
				}
				Json->SetField(TEXT("body"), Parsed);
			}
			else
			{
				static const int32 MaxTextLength = 256 * 1024;
				Json->SetField(TEXT("body"), MakeShared<FJsonValueNull>());
				Json->SetStringField(TEXT("bodyText"), Content.Left(MaxTextLength));
				Json->SetBoolField(TEXT("bodyTextTruncated"), Content.Len() > MaxTextLength);
			}

			// 200 means the bridge reached the API, the API's own status is in "status".
			Op->Complete(200, Json);
		};

		if (IsInGameThread())
		{
			Finish();
		}
		else
		{
			AsyncTask(ENamedThreads::GameThread, MoveTemp(Finish));
		}
	}));

	if (!HttpRequest.IsValid() && !Op->bCompleted)
	{
		Op->Fail(500, TEXT("the request could not be created (see LogRallyHereAPI / LogRallyHereAgentBridge in /events)"));
	}
}

void FRH_AgentBridgeServer::HandleSubsystems(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op)
{
	UGameInstance* GameInstance = GetGameInstance();
	if (GameInstance == nullptr)
	{
		Op->Fail(503, TEXT("there is no game instance yet"));
		return;
	}

	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();

	if (const FString* TargetName = Request.QueryParams.Find(TEXT("target")))
	{
		FString Error;
		const UObject* Object = RH_AgentBridgeReflection::ResolveTarget(GameInstance, *TargetName, Error);
		if (Object == nullptr)
		{
			Op->Fail(404, Error);
			return;
		}

		TArray<TSharedPtr<FJsonValue>> Functions;
		RH_AgentBridgeReflection::ListFunctions(Object->GetClass(), Functions, true);
		Json->SetStringField(TEXT("target"), *TargetName);
		Json->SetStringField(TEXT("class"), Object->GetClass()->GetName());
		Json->SetStringField(TEXT("object"), Object->GetPathName());
		Json->SetArrayField(TEXT("functions"), Functions);
		Op->Complete(200, Json);
		return;
	}

	TArray<FRH_AgentBridgeTarget> Targets;
	RH_AgentBridgeReflection::GatherTargets(GameInstance, Targets);

	TArray<TSharedPtr<FJsonValue>> TargetsJson;
	for (const FRH_AgentBridgeTarget& Target : Targets)
	{
		TArray<TSharedPtr<FJsonValue>> Functions;
		RH_AgentBridgeReflection::ListFunctions(Target.Object->GetClass(), Functions, false);

		TSharedRef<FJsonObject> TargetJson = MakeShared<FJsonObject>();
		TargetJson->SetStringField(TEXT("target"), Target.Name);
		TargetJson->SetStringField(TEXT("class"), Target.Object->GetClass()->GetName());
		TargetJson->SetArrayField(TEXT("functions"), Functions);
		TargetsJson.Add(MakeShared<FJsonValueObject>(TargetJson));
	}

	Json->SetArrayField(TEXT("targets"), TargetsJson);
	Json->SetStringField(TEXT("hint"), TEXT("GET /subsystems?target=<target> lists parameters. Objects returned by calls can be targeted by their 'object' path."));
	Op->Complete(200, Json);
}

void FRH_AgentBridgeServer::HandleObject(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op)
{
	UGameInstance* GameInstance = GetGameInstance();
	const FString* TargetName = Request.QueryParams.Find(TEXT("target"));
	if (GameInstance == nullptr || TargetName == nullptr)
	{
		Op->Fail(GameInstance == nullptr ? 503 : 400, GameInstance == nullptr ? TEXT("there is no game instance yet") : TEXT("missing ?target="));
		return;
	}

	FString Error;
	UObject* Object = RH_AgentBridgeReflection::ResolveTarget(GameInstance, *TargetName, Error);
	if (Object == nullptr)
	{
		Op->Fail(404, Error);
		return;
	}

	TSharedRef<FJsonObject> Json = RH_AgentBridgeJson::DescribeObject(Object);
	Json->SetStringField(TEXT("target"), *TargetName);

	const FString* Getters = Request.QueryParams.Find(TEXT("getters"));
	if (Getters != nullptr && Getters->ToBool())
	{
		Json->SetObjectField(TEXT("getters"), RH_AgentBridgeReflection::CallGetters(Object));
	}

	const FString* Redact = Request.QueryParams.Find(TEXT("redact"));
	if (Redact == nullptr || Redact->ToBool())
	{
		RH_AgentBridgeJson::Redact(Json);
	}
	Op->Complete(200, Json);
}

void FRH_AgentBridgeServer::HandleCall(const FHttpServerRequest& Request, const FRH_AgentBridgeOpRef& Op)
{
	const TSharedPtr<FJsonObject> Body = ParseBody(Request, Op);
	if (!Body.IsValid())
	{
		return;
	}

	UGameInstance* GameInstance = GetGameInstance();
	if (GameInstance == nullptr)
	{
		Op->Fail(503, TEXT("there is no game instance yet"));
		return;
	}

	FString TargetName;
	FString FunctionName;
	if (!Body->TryGetStringField(TEXT("target"), TargetName) || !Body->TryGetStringField(TEXT("function"), FunctionName))
	{
		Op->Fail(400, TEXT("missing 'target' or 'function'"));
		return;
	}

	FString Error;
	UObject* Target = RH_AgentBridgeReflection::ResolveTarget(GameInstance, TargetName, Error);
	if (Target == nullptr)
	{
		Op->Fail(404, Error);
		return;
	}

	UFunction* Function = RH_AgentBridgeReflection::FindCallableFunction(Target, FunctionName);
	if (Function == nullptr)
	{
		Op->Fail(404, FString::Printf(TEXT("%s has no BlueprintCallable function '%s' (see GET /subsystems?target=%s)"), *Target->GetClass()->GetName(), *FunctionName, *TargetName));
		return;
	}

	double TimeoutSeconds = 30.0;
	bool bWait = true;
	Body->TryGetNumberField(TEXT("timeout"), TimeoutSeconds);
	Body->TryGetBoolField(TEXT("wait"), bWait);

	const TSharedPtr<FJsonObject>* ArgsPtr = nullptr;
	const TSharedPtr<FJsonObject> Args = Body->TryGetObjectField(TEXT("args"), ArgsPtr) ? *ArgsPtr : TSharedPtr<FJsonObject>(MakeShared<FJsonObject>());

	// Arguments are matched to parameters by name, ignoring case.
	TMap<FString, TSharedPtr<FJsonValue>> ArgsByName;
	for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Args->Values)
	{
		ArgsByName.Add(Pair.Key.ToLower(), Pair.Value);
	}

	const TSharedRef<FRH_AgentBridgeCallState> State = MakeShared<FRH_AgentBridgeCallState>();
	Body->TryGetBoolField(TEXT("redact"), State->bRedact);
	State->Result->SetStringField(TEXT("target"), TargetName);
	State->Result->SetStringField(TEXT("object"), Target->GetPathName());
	State->Result->SetStringField(TEXT("function"), Function->GetName());

	TWeakPtr<FRH_AgentBridgeServer> WeakServer = AsShared();

	// Completes the request once the function returned and, if it takes a delegate, the delegate fired.
	auto Finish = [WeakServer, State, Op](int32 Code, const FString& FinishError)
	{
		if (State->bFinished)
		{
			return;
		}
		State->bFinished = true;

		if (!FinishError.IsEmpty())
		{
			State->Result->SetStringField(TEXT("error"), FinishError);
		}
		if (State->bRedact)
		{
			RH_AgentBridgeJson::Redact(State->Result);
		}

		// The receivers may be executing right now, hand them to the server to release on its next tick.
		if (const TSharedPtr<FRH_AgentBridgeServer> This = WeakServer.Pin())
		{
			This->RetiredReceivers.Append(MoveTemp(State->Receivers));
		}
		State->Receivers.Reset();

		Op->Complete(Code, State->Result);
	};

	FStructOnScope Params(Function);
	uint8* ParamsMemory = Params.GetStructMemory();
	TArray<FString> UnusedArgs;
	ArgsByName.GetKeys(UnusedArgs);

	for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
	{
		FProperty* Param = *It;
		const FString ParamKey = Param->GetName().ToLower();
		const TSharedPtr<FJsonValue>* Arg = ArgsByName.Find(ParamKey);
		UnusedArgs.Remove(ParamKey);

		if (Param->HasAnyPropertyFlags(CPF_ReturnParm))
		{
			continue;
		}

		if (const FDelegateProperty* DelegateParam = CastField<FDelegateProperty>(Param))
		{
			// "DelegateName": false leaves the delegate unbound, the call then returns without waiting for it.
			const bool bSkip = Arg != nullptr && Arg->IsValid() && ((*Arg)->Type == EJson::Null || ((*Arg)->Type == EJson::Boolean && !(*Arg)->AsBool()));
			if (bSkip)
			{
				continue;
			}

			URH_AgentBridgeCallbackReceiver* Receiver = NewObject<URH_AgentBridgeCallbackReceiver>(GetTransientPackage());
			Receiver->Setup(DelegateParam->SignatureFunction, DelegateParam->GetName(), [State, Finish](URH_AgentBridgeCallbackReceiver* FiredReceiver, void* CallbackParams)
			{
				if (State->bFinished || State->bCallbackFired)
				{
					return;
				}
				State->bCallbackFired = true;

				TSharedRef<FJsonObject> CallbackJson = MakeShared<FJsonObject>();
				TSharedRef<FJsonObject> CallbackParamsJson = MakeShared<FJsonObject>();
				for (TFieldIterator<FProperty> SigIt(FiredReceiver->GetSignatureFunction()); SigIt && SigIt->HasAnyPropertyFlags(CPF_Parm); ++SigIt)
				{
					CallbackParamsJson->SetField(SigIt->GetName(), RH_AgentBridgeJson::PropertyToJsonExpanded(*SigIt, SigIt->ContainerPtrToValuePtr<void>(CallbackParams)));
				}
				CallbackJson->SetStringField(TEXT("delegate"), FiredReceiver->GetParamName());
				CallbackJson->SetObjectField(TEXT("params"), CallbackParamsJson);
				State->Result->SetObjectField(TEXT("callback"), CallbackJson);

				// If the delegate fired from inside the call itself, the caller finishes after collecting the outputs.
				if (State->bInvokeReturned)
				{
					Finish(200, FString());
				}
			});
			State->Receivers.Emplace(Receiver);

			FScriptDelegate* Delegate = DelegateParam->GetPropertyValuePtr_InContainer(ParamsMemory);
			Delegate->BindUFunction(Receiver, GET_FUNCTION_NAME_CHECKED(URH_AgentBridgeCallbackReceiver, HandleCallback));
			continue;
		}

		void* ValuePtr = Param->ContainerPtrToValuePtr<void>(ParamsMemory);

		if (Arg != nullptr)
		{
			FString ConvertError;
			if (!RH_AgentBridgeJson::JsonToProperty(*Arg, Param, ValuePtr, GameInstance, ConvertError))
			{
				Finish(400, FString::Printf(TEXT("argument '%s' (%s): %s"), *Param->GetName(), *Param->GetCPPType(), *ConvertError));
				return;
			}
		}
#if WITH_METADATA
		else if (RH_AgentBridgeReflection::IsInputParam(Param))
		{
			// Apply the C++ default argument, which UHT records as metadata.
			if (const FString* DefaultValue = Function->FindMetaData(*FString::Printf(TEXT("CPP_Default_%s"), *Param->GetName())))
			{
				Param->ImportText_Direct(**DefaultValue, ValuePtr, nullptr, PPF_None);
			}
		}
#endif
	}

	if (UnusedArgs.Num() > 0)
	{
		Finish(400, FString::Printf(TEXT("unknown argument(s): %s (see GET /subsystems?target=%s)"), *FString::Join(UnusedArgs, TEXT(", ")), *TargetName));
		return;
	}

	Op->SetTimeout(TimeoutSeconds);
	Op->Description = FString::Printf(TEXT("/call %s.%s"), *TargetName, *Function->GetName());

	Target->ProcessEvent(Function, ParamsMemory);

	// Collect the return value and the output parameters.
	TSharedRef<FJsonObject> OutJson = MakeShared<FJsonObject>();
	for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
	{
		FProperty* Param = *It;
		const void* ValuePtr = Param->ContainerPtrToValuePtr<void>(ParamsMemory);
		if (Param->HasAnyPropertyFlags(CPF_ReturnParm))
		{
			State->Result->SetField(TEXT("return"), RH_AgentBridgeJson::PropertyToJsonExpanded(Param, ValuePtr));
		}
		else if (!RH_AgentBridgeReflection::IsInputParam(Param))
		{
			OutJson->SetField(Param->GetName(), RH_AgentBridgeJson::PropertyToJsonExpanded(Param, ValuePtr));
		}
	}
	if (OutJson->Values.Num() > 0)
	{
		State->Result->SetObjectField(TEXT("out"), OutJson);
	}

	State->bInvokeReturned = true;

	const bool bHasCallback = State->Receivers.Num() > 0;
	State->Result->SetBoolField(TEXT("async"), bHasCallback);

	if (!bHasCallback || State->bCallbackFired)
	{
		Finish(200, FString());
	}
	else if (!bWait)
	{
		State->Result->SetBoolField(TEXT("callbackPending"), true);
		Finish(200, FString());
	}
	else
	{
		Op->OnTimeout = [Finish]()
		{
			Finish(504, TEXT("the function returned but its delegate did not fire before the timeout"));
		};
	}
}
