// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

// Automation specs that exercise a live Rally Here environment through the SDK. They need a running game
// instance with a local player (a -game client, not a dedicated server) and network access to the
// environment the instance is configured for. Nothing about the environment is hard-coded here.
//
// The anonymous login id is taken from -RHAutomationLiveLogin=<id>, or from -AUTH_LOGIN=<id> when that is
// not given. Run them with the console command "Automation RunTests RHAutomation.Live", or through the
// agent bridge /test endpoint (Tools/rh-agent.ps1 test RHAutomation.Live).

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/LocalPlayer.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "OnlineSubsystemTypes.h"

#include "Common/RH_Future.h"
#include "ConfigAPI.h"
#include "RH_ConfigSubsystem.h"
#include "RH_GameInstanceSubsystem.h"
#include "RH_LocalPlayerLoginSubsystem.h"
#include "RH_LocalPlayerSessionSubsystem.h"
#include "RH_LocalPlayerSubsystem.h"
#include "RH_PlayerInfoSubsystem.h"
#include "RH_SessionData.h"
#include "RallyHereIntegrationModule.h"

namespace RH_AgentBridgeLiveTests
{
	static UGameInstance* FindGameInstance()
	{
		if (GEngine != nullptr)
		{
			for (const FWorldContext& Context : GEngine->GetWorldContexts())
			{
				if ((Context.WorldType == EWorldType::Game || Context.WorldType == EWorldType::PIE) && Context.OwningGameInstance != nullptr)
				{
					return Context.OwningGameInstance;
				}
			}
		}
		return nullptr;
	}

	static URH_GameInstanceSubsystem* GetGameInstanceSubsystem()
	{
		UGameInstance* GameInstance = FindGameInstance();
		return GameInstance != nullptr ? GameInstance->GetSubsystem<URH_GameInstanceSubsystem>() : nullptr;
	}

	static URH_LocalPlayerSubsystem* GetLocalPlayerSubsystem()
	{
		UGameInstance* GameInstance = FindGameInstance();
		ULocalPlayer* LocalPlayer = GameInstance != nullptr ? GameInstance->GetFirstGamePlayer() : nullptr;
		return LocalPlayer != nullptr ? LocalPlayer->GetSubsystem<URH_LocalPlayerSubsystem>() : nullptr;
	}

	/** Anonymous login id from the command line, empty when none was given. */
	static FString GetLoginId()
	{
		FString LoginId;
		if (!FParse::Value(FCommandLine::Get(), TEXT("RHAutomationLiveLogin="), LoginId))
		{
			FParse::Value(FCommandLine::Get(), TEXT("AUTH_LOGIN="), LoginId);
		}
		return LoginId;
	}

	static FString DescribeError(const FRH_ErrorInfo& ErrorInfo)
	{
		FString Description = FString::Printf(TEXT("HTTP %d"), ErrorInfo.ResponseCode);
		if (ErrorInfo.bIsRHCommonError)
		{
			Description += FString::Printf(TEXT(" %s: %s"), *ErrorInfo.RHCommonError.GetErrorCode(), *ErrorInfo.RHCommonError.GetDesc());
		}
		else if (!ErrorInfo.ResponseContent.IsEmpty())
		{
			Description += TEXT(" ") + ErrorInfo.ResponseContent.Left(300);
		}
		return Description;
	}

	/** Runs Condition every 0.25s until it returns true or the timeout passes, then calls Then(bConditionMet). */
	static void WaitUntil(TFunction<bool()> Condition, float TimeoutSeconds, TFunction<void(bool)> Then)
	{
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Condition = MoveTemp(Condition), Then = MoveTemp(Then), Deadline](float)
		{
			const bool bMet = Condition();
			if (bMet || FPlatformTime::Seconds() >= Deadline)
			{
				Then(bMet);
				return false;
			}
			return true;
		}), 0.25f);
	}
}

BEGIN_DEFINE_SPEC(FRH_AgentBridgeLiveSpec, "RHAutomation.Live", EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

	/** Submits the anonymous login and reports the result. */
	void SubmitLogin(TFunction<void(const FRH_LoginResult&)> Then);

	/** Logs in if needed, fails the test and returns false through Then if that is not possible. */
	void EnsureLoggedIn(TFunction<void(bool)> Then);

END_DEFINE_SPEC(FRH_AgentBridgeLiveSpec)

void FRH_AgentBridgeLiveSpec::SubmitLogin(TFunction<void(const FRH_LoginResult&)> Then)
{
	URH_LocalPlayerSubsystem* LocalPlayerSubsystem = RH_AgentBridgeLiveTests::GetLocalPlayerSubsystem();
	URH_LocalPlayerLoginSubsystem* LoginSubsystem = LocalPlayerSubsystem != nullptr ? LocalPlayerSubsystem->GetLoginSubsystem() : nullptr;
	if (LoginSubsystem == nullptr)
	{
		AddError(TEXT("No local player with a Rally Here login subsystem. These tests need a -game client instance, not a dedicated server or commandlet."));
		FRH_LoginResult Result;
		Result.Result = ERHAPI_LoginResult::Fail_LocalPlayerMissing;
		Then(Result);
		return;
	}

	FOnlineAccountCredentials Credentials;
	Credentials.Id = RH_AgentBridgeLiveTests::GetLoginId();
	if (Credentials.Id.IsEmpty())
	{
		AddError(TEXT("No login id. Pass -RHAutomationLiveLogin=<anonymous id> (or -AUTH_LOGIN=<id>) on the command line."));
		FRH_LoginResult Result;
		Result.Result = ERHAPI_LoginResult::Fail_OSSLogin;
		Then(Result);
		return;
	}

	LoginSubsystem->SubmitLogin(Credentials, FString(), true, true, true, FRH_OnLoginComplete::CreateLambda([Then = MoveTemp(Then)](const FRH_LoginResult& Result)
	{
		Then(Result);
	}));
}

void FRH_AgentBridgeLiveSpec::EnsureLoggedIn(TFunction<void(bool)> Then)
{
	const URH_LocalPlayerSubsystem* LocalPlayerSubsystem = RH_AgentBridgeLiveTests::GetLocalPlayerSubsystem();
	if (LocalPlayerSubsystem != nullptr && LocalPlayerSubsystem->IsLoggedIn())
	{
		Then(true);
		return;
	}

	SubmitLogin([this, Then = MoveTemp(Then)](const FRH_LoginResult& Result)
	{
		if (Result.Result != ERHAPI_LoginResult::Success)
		{
			AddError(FString::Printf(TEXT("Login precondition failed: %s (OSS error '%s', Rally Here error code '%s')"),
				*ToString(Result.Result), *Result.OSSErrorMessage, *Result.RallyHereErrorCode));
		}
		Then(Result.Result == ERHAPI_LoginResult::Success);
	});
}

void FRH_AgentBridgeLiveSpec::Define()
{
	const FTimespan Timeout = FTimespan::FromSeconds(60.0);

	Describe("Environment", [this]()
	{
		It("has a base URL and client id configured", [this]()
		{
			FRH_Integration& Integration = FRallyHereIntegrationModule::Get();
			AddInfo(FString::Printf(TEXT("Environment '%s' at %s"), *Integration.GetEnvironmentId(), *Integration.GetBaseURL()));
			TestFalse(TEXT("Base URL is empty"), Integration.GetBaseURL().IsEmpty());
			TestFalse(TEXT("Client id is empty"), Integration.GetClientId().IsEmpty());
			TestNotNull(TEXT("Game instance subsystem"), RH_AgentBridgeLiveTests::GetGameInstanceSubsystem());
		});
	});

	Describe("Login", [this, Timeout]()
	{
		LatentIt("logs in anonymously and receives a player uuid", Timeout, [this](const FDoneDelegate& Done)
		{
			SubmitLogin([this, Done](const FRH_LoginResult& Result)
			{
				TestEqual(TEXT("Login result"), ToString(Result.Result), ToString(ERHAPI_LoginResult::Success));
				if (Result.Result != ERHAPI_LoginResult::Success)
				{
					AddError(FString::Printf(TEXT("OSS error '%s', Rally Here error code '%s'"), *Result.OSSErrorMessage, *Result.RallyHereErrorCode));
				}

				const URH_LocalPlayerSubsystem* LocalPlayerSubsystem = RH_AgentBridgeLiveTests::GetLocalPlayerSubsystem();
				if (LocalPlayerSubsystem != nullptr)
				{
					TestTrue(TEXT("Local player is logged in"), LocalPlayerSubsystem->IsLoggedIn());
					TestTrue(TEXT("Player uuid is valid"), LocalPlayerSubsystem->GetPlayerUuid().IsValid());
					AddInfo(FString::Printf(TEXT("Logged in '%s' as player %s"), *RH_AgentBridgeLiveTests::GetLoginId(), *LocalPlayerSubsystem->GetPlayerUuid().ToString(EGuidFormats::DigitsWithHyphensLower)));
				}
				Done.Execute();
			});
		});
	});

	Describe("Config", [this, Timeout]()
	{
		LatentIt("fetches the environment KVs (app settings)", Timeout, [this](const FDoneDelegate& Done)
		{
			URH_GameInstanceSubsystem* GameInstanceSubsystem = RH_AgentBridgeLiveTests::GetGameInstanceSubsystem();
			URH_ConfigSubsystem* ConfigSubsystem = GameInstanceSubsystem != nullptr ? GameInstanceSubsystem->GetConfigSubsystem() : nullptr;
			if (!TestNotNull(TEXT("Config subsystem"), ConfigSubsystem))
			{
				Done.Execute();
				return;
			}

			TWeakObjectPtr<URH_ConfigSubsystem> WeakConfig = ConfigSubsystem;
			ConfigSubsystem->FetchKVs(FRH_GenericSuccessWithErrorDelegate::CreateLambda([this, Done, WeakConfig](bool bSuccess, const FRH_ErrorInfo& ErrorInfo)
			{
				if (!TestTrue(TEXT("FetchKVs succeeded"), bSuccess))
				{
					AddError(RH_AgentBridgeLiveTests::DescribeError(ErrorInfo));
				}
				if (WeakConfig.IsValid())
				{
					const int32 NumKVs = WeakConfig->GetKVs().Num();
					AddInfo(FString::Printf(TEXT("Environment returned %d KVs"), NumKVs));
					if (NumKVs == 0)
					{
						AddWarning(TEXT("The environment has no client visible KVs configured"));
					}
				}
				Done.Execute();
			}));
		});

		LatentIt("gets the server UTC time", Timeout, [this](const FDoneDelegate& Done)
		{
			URH_GameInstanceSubsystem* GameInstanceSubsystem = RH_AgentBridgeLiveTests::GetGameInstanceSubsystem();
			URH_ConfigSubsystem* ConfigSubsystem = GameInstanceSubsystem != nullptr ? GameInstanceSubsystem->GetConfigSubsystem() : nullptr;
			if (!TestNotNull(TEXT("Config subsystem"), ConfigSubsystem))
			{
				Done.Execute();
				return;
			}

			TWeakObjectPtr<URH_ConfigSubsystem> WeakConfig = ConfigSubsystem;
			ConfigSubsystem->RefreshServerTimeCache(FRH_GenericSuccessWithErrorDelegate::CreateLambda([this, Done, WeakConfig](bool bSuccess, const FRH_ErrorInfo& ErrorInfo)
			{
				if (!TestTrue(TEXT("RefreshServerTimeCache succeeded"), bSuccess))
				{
					AddError(RH_AgentBridgeLiveTests::DescribeError(ErrorInfo));
				}

				FDateTime ServerTime;
				if (WeakConfig.IsValid() && TestTrue(TEXT("Server time is available"), WeakConfig->GetServerTime(ServerTime)))
				{
					const double DriftSeconds = FMath::Abs((ServerTime - FDateTime::UtcNow()).GetTotalSeconds());
					AddInfo(FString::Printf(TEXT("Server time %s, %.1fs from the local clock"), *ServerTime.ToIso8601(), DriftSeconds));
					TestTrue(TEXT("Server time is within an hour of the local UTC clock"), DriftSeconds < 3600.0);
				}
				Done.Execute();
			}));
		});
	});

	Describe("Futures", [this, Timeout]()
	{
		LatentIt("makes several API calls at once with RH::CallAPI and RH::WhenAll", Timeout, [this](const FDoneDelegate& Done)
		{
			using FTraits = RallyHereAPI::Traits_GetUtcTime;
			using FResponse = RH::TAPIResponse<FTraits>;

			static constexpr int32 NumCalls = 3;
			TArray<TFuture<FResponse>> Calls;
			for (int32 Index = 0; Index < NumCalls; ++Index)
			{
				Calls.Add(RH::CallAPI<FTraits>(RH_APIs::GetConfigAPI(), FTraits::Request()));
			}

			RH::WhenAll(MoveTemp(Calls)).Next([this, Done](TArray<FResponse> Responses)
			{
				TestEqual(TEXT("Number of responses"), Responses.Num(), NumCalls);
				TestTrue(TEXT("Every call succeeded"), RH::AllSucceeded(Responses));
				for (const FResponse& Response : Responses)
				{
					if (!Response.IsValid())
					{
						AddError(TEXT("A call was dropped or could not be started"));
						continue;
					}

					FDateTime ServerTime;
					if (!Response->TryGetDefaultContent(ServerTime))
					{
						AddError(RH_AgentBridgeLiveTests::DescribeError(FRH_ErrorInfo(*Response)));
						continue;
					}
					AddInfo(FString::Printf(TEXT("Server time %s"), *ServerTime.ToIso8601()));
					TestTrue(TEXT("Server time is within an hour of the local UTC clock"), FMath::Abs((ServerTime - FDateTime::UtcNow()).GetTotalSeconds()) < 3600.0);
				}
				Done.Execute();
			});
		});
	});

	Describe("PlayerInfo", [this, Timeout]()
	{
		LatentIt("looks up the linked platforms of the logged in player", Timeout, [this](const FDoneDelegate& Done)
		{
			EnsureLoggedIn([this, Done](bool bLoggedIn)
			{
				URH_LocalPlayerSubsystem* LocalPlayerSubsystem = RH_AgentBridgeLiveTests::GetLocalPlayerSubsystem();
				URH_PlayerInfo* PlayerInfo = bLoggedIn && LocalPlayerSubsystem != nullptr ? LocalPlayerSubsystem->GetLocalPlayerInfo() : nullptr;
				if (!bLoggedIn || !TestNotNull(TEXT("Local player info"), PlayerInfo))
				{
					Done.Execute();
					return;
				}

				TestTrue(TEXT("Player info uuid matches the logged in player"), PlayerInfo->GetRHPlayerUuid() == LocalPlayerSubsystem->GetPlayerUuid());

				PlayerInfo->GetLinkedPlatformInfo(FTimespan(), true, FRH_PlayerInfoGetPlatformsBlock::FDelegate::CreateLambda([this, Done](bool bSuccess, const TArray<URH_PlayerPlatformInfo*>& Platforms, const FRH_ErrorInfo& ErrorInfo)
				{
					TestTrue(TEXT("GetLinkedPlatformInfo succeeded"), bSuccess);
					TestTrue(TEXT("At least one linked platform"), Platforms.Num() > 0);

					// Only checked when this run was given a login id, the player may have been logged in by other means.
					const FString LoginId = RH_AgentBridgeLiveTests::GetLoginId();
					bool bFoundLoginId = LoginId.IsEmpty();
					for (const URH_PlayerPlatformInfo* Platform : Platforms)
					{
						if (Platform != nullptr)
						{
							AddInfo(FString::Printf(TEXT("Linked platform %s user '%s'"), *EnumToString(Platform->GetPlatform()), *Platform->GetPlatformUserId()));
							bFoundLoginId |= Platform->GetPlatformUserId() == LoginId;
						}
					}
					TestTrue(TEXT("The login id is one of the linked platform users"), bFoundLoginId);
					Done.Execute();
				}));
			});
		});
	});

	Describe("Session", [this]()
	{
		LatentIt("creates and leaves a session of a player creatable type", FTimespan::FromSeconds(90.0), [this](const FDoneDelegate& Done)
		{
			EnsureLoggedIn([this, Done](bool bLoggedIn)
			{
				URH_LocalPlayerSubsystem* LocalPlayerSubsystem = RH_AgentBridgeLiveTests::GetLocalPlayerSubsystem();
				URH_LocalPlayerSessionSubsystem* SessionSubsystem = bLoggedIn && LocalPlayerSubsystem != nullptr ? LocalPlayerSubsystem->GetSessionSubsystem() : nullptr;
				if (!bLoggedIn || !TestNotNull(TEXT("Session subsystem"), SessionSubsystem))
				{
					Done.Execute();
					return;
				}

				// Templates and current sessions arrive through the polls that start at login.
				TWeakObjectPtr<URH_LocalPlayerSessionSubsystem> WeakSessions = SessionSubsystem;
				RH_AgentBridgeLiveTests::WaitUntil([WeakSessions]()
				{
					return !WeakSessions.IsValid() || (WeakSessions->HasInitialSessionData() && WeakSessions->GetTemplates().Num() > 0);
				}, 20.0f, [this, Done, WeakSessions](bool bReady)
				{
					if (!WeakSessions.IsValid())
					{
						AddError(TEXT("Session subsystem went away"));
						Done.Execute();
						return;
					}

					const TArray<FRHAPI_SessionTemplate> Templates = WeakSessions->GetTemplates();
					TArray<FString> TemplateNames;
					FString CreatableType;
					for (const FRHAPI_SessionTemplate& Template : Templates)
					{
						const bool bCreatable = Template.GetCanBeCreatedByPlayersDirectly(false);
						TemplateNames.Add(FString::Printf(TEXT("%s%s"), *Template.GetSessionType(), bCreatable ? TEXT(" (player creatable)") : TEXT("")));
						// Prefer a type the player is not already in, so leaving does not disturb an auto joined session.
						if (bCreatable && (CreatableType.IsEmpty() || WeakSessions->GetSessionsByType(CreatableType).Num() > 0))
						{
							CreatableType = Template.GetSessionType();
						}
					}
					AddInfo(FString::Printf(TEXT("Session templates: %s"), TemplateNames.Num() > 0 ? *FString::Join(TemplateNames, TEXT(", ")) : TEXT("none")));

					if (CreatableType.IsEmpty())
					{
						AddError(FString::Printf(TEXT("The environment has no session template with can_be_created_by_players_directly (templates received: %d, initial data received: %s). Session create/leave cannot be exercised."),
							Templates.Num(), bReady ? TEXT("yes") : TEXT("no")));
						Done.Execute();
						return;
					}

					FRHAPI_CreateOrJoinRequest CreateParams = {};
					CreateParams.SetSessionType(CreatableType);
					WeakSessions->CreateOrJoinSessionByType(CreateParams, FRH_OnSessionUpdatedDelegate::CreateLambda([this, Done, CreatableType](bool bSuccess, URH_SessionView* Session, const FRH_ErrorInfo& ErrorInfo)
					{
						if (!TestTrue(FString::Printf(TEXT("Create or join '%s' succeeded"), *CreatableType), bSuccess) || !TestNotNull(TEXT("Session"), Session))
						{
							AddError(RH_AgentBridgeLiveTests::DescribeError(ErrorInfo));
							Done.Execute();
							return;
						}

						const FString SessionId = Session->GetSessionId();
						AddInfo(FString::Printf(TEXT("Joined session %s of type %s with %d player(s)"), *SessionId, *Session->GetSessionType(), Session->GetSessionPlayerCount()));
						TestFalse(TEXT("Session id is empty"), SessionId.IsEmpty());
						TestEqual(TEXT("Session type"), Session->GetSessionType(), CreatableType);

						URH_JoinedSession* JoinedSession = Cast<URH_JoinedSession>(Session);
						if (!TestNotNull(TEXT("Session is a joined session"), JoinedSession))
						{
							Done.Execute();
							return;
						}

						JoinedSession->Leave(false, TEXT("RHAutomation.Live test"), FRH_OnSessionUpdatedDelegate::CreateLambda([this, Done, SessionId](bool bLeaveSuccess, URH_SessionView* LeftSession, const FRH_ErrorInfo& LeaveErrorInfo)
						{
							if (!TestTrue(TEXT("Leave succeeded"), bLeaveSuccess))
							{
								AddError(RH_AgentBridgeLiveTests::DescribeError(LeaveErrorInfo));
							}

							const URH_LocalPlayerSubsystem* LocalPlayer = RH_AgentBridgeLiveTests::GetLocalPlayerSubsystem();
							const URH_LocalPlayerSessionSubsystem* Sessions = LocalPlayer != nullptr ? LocalPlayer->GetSessionSubsystem() : nullptr;
							if (Sessions != nullptr)
							{
								TestNull(TEXT("The left session is no longer tracked by the session subsystem"), Sessions->GetSessionById(SessionId));
							}
							Done.Execute();
						}));
					}));
				});
			});
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
