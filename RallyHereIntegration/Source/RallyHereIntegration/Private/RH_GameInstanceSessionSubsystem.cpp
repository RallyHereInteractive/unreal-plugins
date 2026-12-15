// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_GameInstanceSessionSubsystem.h"
#include "RH_GameInstanceSubsystem.h"
#include "RH_LocalPlayerSubsystem.h"
#include "RH_MatchSubsystem.h"
#include "RallyHereIntegrationModule.h"
#include "RH_ConfigSubsystem.h"
#include "Engine/GameInstance.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/GameModeBase.h"
#include "Misc/CoreDelegates.h"
#include "DynamicRHI.h"
#include "SessionsAPI.h"
#include "RH_Beacons.h"
#include "RH_LocalPlayer.h"
#include "RH_Events.h"
#include "RH_GamesightHelper.h"

// used to validate state of local players before joining an instance
#include "Engine/LocalPlayer.h"
#include "GameFramework/GameMode.h"
#include "RH_LocalPlayerSessionSubsystem.h"
#include "RH_GameInstanceBootstrappers.h"

// used to look up local IP as a temporary method for determining join IP
#include <SocketSubsystem.h>
#include <IPAddress.h>

#include "GameFramework/GameSession.h"
#include "GameFramework/GameStateBase.h"
#include "Interfaces/IPv4/IPv4Address.h"


//==================================================================


void URH_GameInstanceSessionSubsystem::Initialize()
{
	UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));
	Super::Initialize();

	if (!InstanceHealthPoller.IsValid())
	{
		InstanceHealthPoller = FRH_PollControl::CreateAutoPoller();
	}

	if (!BackfillPoller.IsValid())
	{
		BackfillPoller = FRH_PollControl::CreateAutoPoller();
	}

	FCoreUObjectDelegates::PostLoadMapWithWorld.AddUObject(this, &URH_GameInstanceSessionSubsystem::OnMapLoadComplete);
	if (GEngine != nullptr)
	{
		GEngine->OnNetworkFailure().AddUObject(this, &URH_GameInstanceSessionSubsystem::OnNetworkFailure);
		GEngine->OnTravelFailure().AddUObject(this, &URH_GameInstanceSessionSubsystem::OnTravelFailure);
	}

	FGameModeEvents::GameModePreLoginEvent.AddUObject(this, &URH_GameInstanceSessionSubsystem::GameModePreloginEvent);
	FGameModeEvents::GameModePostLoginEvent.AddUObject(this, &URH_GameInstanceSessionSubsystem::GameModePostLoginEvent);
	FGameModeEvents::GameModeLogoutEvent.AddUObject(this, &URH_GameInstanceSessionSubsystem::GameModeLogoutEvent);
}

void URH_GameInstanceSessionSubsystem::Deinitialize()
{
	UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));
	Super::Deinitialize();

	// explicitly do not sync state to null, just clear pointers
	DesiredSession = nullptr;
	ActiveSessionState.ResetState();
	InstanceHealthPoller.Reset();
	BackfillPoller.Reset();

	FTSTicker::GetCoreTicker().RemoveTicker(JoinTokenKeyReloadHandle);
	FTSTicker::GetCoreTicker().RemoveTicker(MakeJoinableRetryHandle);
	JoinTokenKeyReloadHandle.Reset();
	MakeJoinableRetryHandle.Reset();
	JoinTokenKeyLoadWaiters.Empty();
	ClearPendingJoinToken();

	FWorldDelegates::OnPostWorldInitialization.RemoveAll(this);
	if (GEngine != nullptr)
	{
		GEngine->OnNetworkFailure().RemoveAll(this);
		GEngine->OnTravelFailure().RemoveAll(this);
	}

	FGameModeEvents::GameModePreLoginEvent.RemoveAll(this);
	FGameModeEvents::GameModePostLoginEvent.RemoveAll(this);
	FGameModeEvents::GameModeLogoutEvent.RemoveAll(this);
}

void URH_GameInstanceSessionSubsystem::OnMapLoadComplete(UWorld* pWorld)
{
	const UGameInstance* pGameInstance = GetGameInstanceSubsystem()->GetGameInstance();
	check(pGameInstance != nullptr);	// if this is somehow nullptr, this object should not exist, and we are in a very broken state

	const FWorldContext* pWorldContext = pGameInstance->GetWorldContext();
	if (pWorldContext == nullptr || pWorldContext->World() != pWorld)
	{
		// not for our world
		return;
	}

	UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));

	auto ActiveSession = GetActiveSession();
	if (ActiveSession != nullptr)
	{
		// this can happen if a map load fails to create the UWorld
		if (pWorld == nullptr)
		{
			// in this case, the engine should abort the load and load a new map with the ?closed or ?failed flags, handled below.  We will handle it in that case, as too many things depend on the UWorld reference (rather than the Context)
			return;
		}

		const FURL& URL = pWorld->URL;

		const bool bHasSessionId = URL.HasOption(RH_SESSION_PARAMETER_NAME);
		const FString SessionId = URL.GetOption(RH_SESSION_PARAMETER_NAME, TEXT(""));

		const bool bHasInstanceId = URL.HasOption(RH_INSTANCE_PARAMETER_NAME);
		const FString InstanceId = URL.GetOption(RH_INSTANCE_PARAMETER_NAME, TEXT(""));

		if (URL.HasOption(TEXT("closed")) || URL.HasOption(TEXT("failed")) 
			|| !bHasSessionId || SessionId != ActiveSession->GetSessionId()
			|| !bHasInstanceId || !ActiveSession->GetInstanceData() || InstanceId != ActiveSession->GetInstanceData()->GetInstanceId()
			)
		{
			StartLeaveInstanceFlow(true);
			return;
		}

		if (IsLocallyHostedSession(ActiveSession))
		{
			TrackPlayersInHostedWorld(pWorld);
		}

		if (IsLocallyHostedSession(ActiveSession) && GetDefault<URH_IntegrationSettings>()->bAutoMakeSessionsJoinableOnHostMapLoadComplete)
		{
			if (!MakeActiveSessionJoinable(pWorld))
			{
				UE_LOG(LogRallyHereIntegration, Error, TEXT("Failed to make session joinable, leaving instance"));
				StartLeaveInstanceFlow();
			}
		}
	}
}

// The game can keep the instance closed
void URH_GameInstanceSessionSubsystem::KeepActiveSessionClosed()
{
	if (GetActiveSession() != nullptr && !ActiveSessionState.bIsKeptClosed)
	{
		UE_LOG(LogRallyHereIntegration, Log, TEXT("Session %s is being ended by the game and will not be made joinable again"), *GetActiveSession()->GetSessionId());
		ActiveSessionState.bIsKeptClosed = true;
	}
}

bool URH_GameInstanceSessionSubsystem::MakeActiveSessionJoinable(UWorld* pWorld)
{
	UE_LOG(LogRallyHereIntegration, Log, TEXT("URH_GameInstanceSessionSubsystem::MakeActiveSessionJoinable"));
	auto ActiveSession = GetActiveSession();
	if (ActiveSession == nullptr || !IsLocallyHostedSession(ActiveSession))
	{
		return false;
	}

	// The game can keep the instance closed
	if (ActiveSessionState.bIsKeptClosed)
	{
		// Not a failure: the session stays active until the game has ended it
		UE_LOG(LogRallyHereIntegration, Log, TEXT("Session %s is not made joinable, the game is ending it"), *ActiveSession->GetSessionId());
		return true;
	}

	// A host that checks join tokens opens the instance only once it has the keys. Hosting does not wait: only other players do
	if (ShouldUseJoinTokensForJoining() && ShouldInstanceBeNetworked(ActiveSession))
	{
		StartJoinTokenKeyReloads();
		if (!JoinTokenKeys.HasLoaded())
		{
			UE_LOG(LogRallyHereIntegration, Log, TEXT("URH_GameInstanceSessionSubsystem::MakeActiveSessionJoinable waiting for join token keys"));
			LoadJoinTokenKeys([this, WeakThis = MakeWeakObjectPtr(this), WeakWorld = MakeWeakObjectPtr(pWorld), WeakSession = MakeWeakObjectPtr(ActiveSession)](bool bSuccess)
				{
					if (!WeakThis.IsValid() || !WeakWorld.IsValid() || GetActiveSession() != WeakSession.Get())
					{
						return;
					}
					if (bSuccess)
					{
						MakeActiveSessionJoinable(WeakWorld.Get());
					}
					else
					{
						UE_LOG(LogRallyHereIntegration, Warning, TEXT("Could not load join token keys, the instance stays closed to other players for now"));
						RetryMakeActiveSessionJoinable(WeakWorld.Get());
					}
				});
			return true;
		}
	}

	UE_LOG(LogRallyHereIntegration, Log, TEXT("URH_GameInstanceSessionSubsystem::MakeActiveSessionJoinable EnqueueUpdateInstanceInfo"));
	ActiveSession->EnqueueUpdateInstanceInfo(FRH_QueuedSessionInstanceInfoUpdateDelegateBlock::FDelegate::CreateWeakLambda(this, [this, WeakWorld = MakeWeakObjectPtr(pWorld)](bool bSuccess, URH_JoinedSession* Session, const FRH_ErrorInfo& ErrorInfo)
		{
			UE_LOG(LogRallyHereIntegration, Log, TEXT("URH_GameInstanceSessionSubsystem::MakeActiveSessionJoinable EnqueueUpdateInstanceInfo complete %i %i"), WeakWorld.IsValid(), GetActiveSession() == Session);
			if (WeakWorld.IsValid() && GetActiveSession() == Session)
			{
				const auto pWorld = WeakWorld.Get();
				auto ActiveSession = Session;

				// The game can keep the instance closed; it may have done so while this update was queued
				if (ActiveSessionState.bIsKeptClosed)
				{
					UE_LOG(LogRallyHereIntegration, Log, TEXT("Session %s is not made joinable, the game started to end it"), *ActiveSession->GetSessionId());
					return;
				}

				// instance info updates are not really properly using optional flags, so get a default object and pass it
				FRHAPI_InstanceInfoUpdate InstanceInfo = ActiveSession->GetInstanceUpdateInfoDefaults();
				// make sure we send version in case we are updating joinability.  Its possible the default object above will not have received it yet
				InstanceInfo.SetVersion(URH_JoinedSession::GetClientVersionForSession());

				FString PublicConnStr;
				FString PrivateConnStr;

				// if dedicated server, look up the server's join parameters, else inspect locally (TODO - find a better lookup for a public IP for P2P)
				if (GetGameInstanceSubsystem()->GetServerBootstrapper() != nullptr && GetGameInstanceSubsystem()->GetServerBootstrapper()->DetermineJoinParameters(PublicConnStr, PrivateConnStr))
				{
					UE_LOG(LogRallyHereIntegration, Log, TEXT("URH_GameInstanceSessionSubsystem::MakeActiveSessionJoinable GetServerBootstrapper %s %s"), *PublicConnStr, *PrivateConnStr);
					InstanceInfo.JoinParams_IsSet = true;
					InstanceInfo.GetJoinParams().PublicConnStr = PublicConnStr;
					InstanceInfo.GetJoinParams().PrivateConnStr = PrivateConnStr;
				}
				else
				{
					// fall back to local LAN detection
					auto* NetDriver = pWorld->GetNetDriver();
					UE_LOG(LogRallyHereIntegration, Log, TEXT("URH_GameInstanceSessionSubsystem::MakeActiveSessionJoinable NOT GetServerBootstrapper NetDriver %p %i %p %i"), NetDriver, NetDriver ? (int32)NetDriver->IsServer() : -1, NetDriver ? NetDriver->GetSocketSubsystem() : nullptr, pWorld->URL.Port);
					if (NetDriver != nullptr && NetDriver->IsServer() && NetDriver->GetSocketSubsystem() != nullptr && pWorld->URL.Port > 0)
					{
						bool bCanBind = false;
						const TSharedRef<FInternetAddr> LocalIp = NetDriver->GetSocketSubsystem()->GetLocalHostAddr(*GLog, bCanBind);
						UE_LOG(LogRallyHereIntegration, Log, TEXT("URH_GameInstanceSessionSubsystem::MakeActiveSessionJoinable NOT GetServerBootstrapper LocalIp %i"), LocalIp->IsValid());
						if (LocalIp->IsValid()) // validity check for the address not the shared ref
						{
							const auto LocalIPModified = LocalIp->Clone();
							// world URL should have the port that was opened for listen
							LocalIPModified->SetPort(pWorld->URL.Port);

							// temp - parse as IPv4 to determine if it should be public or private
							FIPv4Address tempIPv4;
							if (FIPv4Address::Parse(LocalIPModified->ToString(false), tempIPv4) && tempIPv4.IsSiteLocalAddress())
							{
								UE_LOG(LogRallyHereIntegration, Log, TEXT("URH_GameInstanceSessionSubsystem::MakeActiveSessionJoinable NOT GetServerBootstrapper IsSiteLocalAddress %s"), *LocalIPModified->ToString(true));
								InstanceInfo.JoinParams_IsSet = true;
								InstanceInfo.GetJoinParams().PublicConnStr.Empty();
								InstanceInfo.GetJoinParams().PrivateConnStr = TEXT("unreal://") + LocalIPModified->ToString(true);
							}
							else
							{
								// add unreal protocol name
								UE_LOG(LogRallyHereIntegration, Log, TEXT("URH_GameInstanceSessionSubsystem::MakeActiveSessionJoinable NOT GetServerBootstrapper NOT LocalAddress %s"), *LocalIPModified->ToString(true));
								InstanceInfo.JoinParams_IsSet = true;
								InstanceInfo.GetJoinParams().PublicConnStr = TEXT("unreal://") + LocalIPModified->ToString(true);
								InstanceInfo.GetJoinParams().PrivateConnStr.Empty();
							}
						}
					}
				}

	            // if match id is set, push it into the join params
	            if (GetActiveMatchId().Len())
	            {
		            InstanceInfo.SetMatchId(GetActiveMatchId());
		            InstanceInfo.GetJoinParams().CustomData_IsSet = true;
		            InstanceInfo.JoinParams_IsSet = true;
	            }

				// if it is a beacon, convert world to beacon mode
				if (ActiveSession && ActiveSession->IsBeaconSession() && ShouldInstanceBeNetworked(ActiveSession))
				{
					CreateBeaconHost(pWorld, pWorld->URL.Port, true);
				}

				const bool bRequireConnectivity = IsRunningDedicatedServer(); //|| World->URL.HasOption(TEXT("listen"));
				UE_LOG(LogRallyHereIntegration, Log, TEXT("URH_GameInstanceSessionSubsystem::MakeActiveSessionJoinable %i || %i || %i"), bRequireConnectivity, InstanceInfo.GetJoinParams().PublicConnStr.Len(), InstanceInfo.GetJoinParams().PrivateConnStr.Len());
				// Join tokens are advertised only once there are keys to check them with. With no keys, the instance opens only if
				// security tokens are accepted, and otherwise waits for the environment to have a key
				const bool bChecksJoinTokens = ShouldUseJoinTokensForJoining() && ShouldInstanceBeNetworked(ActiveSession);
				const bool bAdvertiseJoinTokens = bChecksJoinTokens && JoinTokenKeys.Num() > 0;
				if (bChecksJoinTokens && !bAdvertiseJoinTokens && !ShouldUseSecurityTokensForJoining())
				{
					UE_LOG(LogRallyHereIntegration, Error, TEXT("Session %s stays closed to other players: this host accepts only join tokens, and the environment has no join token key"), *ActiveSession->GetSessionId());
					RetryMakeActiveSessionJoinable(pWorld);
					return;
				}

				if (!bRequireConnectivity || InstanceInfo.GetJoinParams().PublicConnStr.Len() > 0 || InstanceInfo.GetJoinParams().PrivateConnStr.Len() > 0)
				{
					if (bAdvertiseJoinTokens)
					{
						InstanceInfo.GetJoinParams().GetCustomData().Add(RH_SessionCustomDataKeys::JoinTokenAlgorithmsName, TEXT("EdDSA"));
						InstanceInfo.GetJoinParams().CustomData_IsSet = true;
						InstanceInfo.JoinParams_IsSet = true;
					}

					// a platform net driver may have no IP address, so this is not an error
					UE_CLOG(ShouldInstanceBeNetworked(ActiveSession) && InstanceInfo.GetJoinParams().PublicConnStr.IsEmpty() && InstanceInfo.GetJoinParams().PrivateConnStr.IsEmpty(), LogRallyHereIntegration, Warning, TEXT("Session %s is made joinable without a connection string, other players may not be able to connect to this host"), *ActiveSession->GetSessionId());
					InstanceInfo.SetJoinStatus(ERHAPI_InstanceJoinableStatus::Joinable);
					if (!InstanceInfo.GetJoinParams().GetCustomData().Contains(RH_SessionCustomDataKeys::SessionSecurityTokenName))
					{
						// Keep one token for the life of the instance: a client that reconnects after the host changes map sends the one it
						// already has. The update above starts empty, so it never holds the instance's current token.
						FString SecurityToken;
						if (const FRHAPI_InstanceInfo* CurrentInstance = ActiveSession->GetInstanceData())
						{
							if (const auto CurrentJoinParams = CurrentInstance->GetJoinParamsOrNull())
							{
								if (const auto CurrentCustomData = CurrentJoinParams->GetCustomDataOrNull())
								{
									if (const FString* CurrentToken = CurrentCustomData->Find(RH_SessionCustomDataKeys::SessionSecurityTokenName))
									{
										SecurityToken = *CurrentToken;
									}
								}
							}
						}
						if (SecurityToken.IsEmpty() && ActiveSessionState.FallbackSecurityToken.IsSet())
						{
							// made for this active session, but its instance update has not been read back yet
							SecurityToken = ActiveSessionState.FallbackSecurityToken.GetValue();
						}
						if (SecurityToken.IsEmpty())
						{
							SecurityToken = FGuid::NewGuid().ToString();
						}

						ActiveSessionState.FallbackSecurityToken = SecurityToken;

						InstanceInfo.GetJoinParams().GetCustomData().Add(RH_SessionCustomDataKeys::SessionSecurityTokenName, SecurityToken);
						InstanceInfo.GetJoinParams().CustomData_IsSet = true;
						InstanceInfo.JoinParams_IsSet = true;
					}

					// bind a delegate to leave the instance if we fail to make it joinable
					auto Delegate = FRH_OnSessionUpdatedDelegate::CreateWeakLambda(this, [this](bool bSuccess, URH_SessionView* Session, const FRH_ErrorInfo& ErrorInfo)
						{
							// if the update failed, leave the instance, since it is not in a valid playable state
							if (!bSuccess && Session != nullptr && Session == GetActiveSession())
							{
								StartLeaveInstanceFlow();
							}
						});

					ActiveSession->UpdateInstanceInfo(InstanceInfo, Delegate);
				}
				else
				{
					UE_LOG(LogRallyHereIntegration, Error, TEXT("Session %s could not find a valid connection string on the host"), *ActiveSession->GetSessionId());
				}
			}
		}));

	return true;
}

UEngine* URH_GameInstanceSessionSubsystem::GetPEXEngine() const
{
	return GetGameInstanceSubsystem()->GetGameInstance()->GetEngine();
}
UWorld* URH_GameInstanceSessionSubsystem::GetPEXWorld() const
{
	return GetGameInstanceSubsystem()->GetWorld();	
}

FString URH_GameInstanceSessionSubsystem::GetPEXMatchId() const
{
	return GetActiveMatchId();
}

FGuid URH_GameInstanceSessionSubsystem::GetPEXPlayerId() const
{
	auto ActiveSession = GetActiveSession();
	
	// if a local player is the host, use their ID for the PEX reporting (this assumes that the host player uuid is in fact a match for a local player)
	if (IsLocallyHostedSession(ActiveSession))
	{
		auto Instance = ActiveSession->GetInstanceData();
		if (Instance != nullptr)
		{
			return Instance->GetHostPlayerUuid();	
		}
	}
	
	// otherwise use the active session's owner for the PEX reporting
	if (ActiveSession != nullptr)
	{
		auto Owner = ActiveSession->GetSessionOwner();
		if (Owner != nullptr)
		{
			return Owner->GetPlayerUuid();
		}
	}

	return FGuid();
}
FRH_RemoteFileApiDirectory URH_GameInstanceSessionSubsystem::GetPEXRemoteFileDirectory() const
{
	// if we have a server bootstrapper, use its directory, as it will check if uploading is enabled or disabled
	if (GetGameInstanceSubsystem()->GetServerBootstrapper() != nullptr)
	{
		if (GetGameInstanceSubsystem()->GetServerBootstrapper()->CanAutoUploadServerFiles())
		{
			return GetGameInstanceSubsystem()->GetServerBootstrapper()->GetAutoUploadDirectory(true);
		}
		return FRH_RemoteFileApiDirectory();
	}
	return URH_MatchSubsystem::GetMatchDeveloperFileDirectory(GetActiveMatchId());
}
bool URH_GameInstanceSessionSubsystem::GetPEXIsHost() const
{
	return ActiveSessionState.bIsHost;
}

template<typename T>
void PreparePexReportSessionData(T& Report, const FRHAPI_Session& SessionData)
{
	Report.SetServerId(FPlatformProcess::ComputerName());
	Report.SetDeviceInfo(FPlatformMisc::GetCPUBrand());
	Report.SetVersion(URH_JoinedSession::GetClientVersionForSession());

	// use the activation session info, as it should be the most consistent
	check(SessionData.Instance_IsSet);
	const auto& InstanceData = SessionData.GetInstance();

	if (auto RegionId = SessionData.GetRegionIdOrNull())
	{
		Report.SetRegionId(*RegionId);
	}

	/*
	if (SessionData.GetTeams().Num() > 0)
	{
		Report.SetExpectedTeamSize(SessionData.GetTeams()[0].GetMaxSize());
		int32 TotalPlayers = 0;
		for (const auto& Team : SessionData.GetTeams())
		{
			TotalPlayers += Team.GetMaxSize();
		}
		Report.SetExpectedPlayerCount(TotalPlayers);
	}
	*/

	if (auto AllocationId = InstanceData.GetAllocationIdOrNull())
	{
		Report.SetAllocationId(*AllocationId);
	}
	if (auto HostPlayerUuid = InstanceData.GetHostPlayerUuidOrNull())
	{
		Report.SetHostPlayerUuid(*HostPlayerUuid);
	}
	if (auto ProfileId = InstanceData.GetMatchMakingProfileIdOrNull())
	{
		Report.SetMatchmakingProfileId(*ProfileId);
	}

	const auto& StartupParams = InstanceData.GetInstanceStartupParams();
	Report.SetMapName(StartupParams.GetMap());
	if (auto GameMode = StartupParams.GetModeOrNull())
	{
		Report.SetGameMode(*GameMode);
	}

	// Attach GPU brand and RHI name to the report as custom data
	TMap<FString, FString> CustomData;
	CustomData.Add(TEXT("GPU"), FPlatformMisc::GetPrimaryGPUBrand());
	FString RHIName = GDynamicRHI ? GDynamicRHI->GetName() : TEXT("Unknown");
	CustomData.Add(TEXT("RHI"), RHIName);

	Report.SetCustomData(CustomData);
}

void URH_GameInstanceSessionSubsystem::ModifyPEXHostSummary(FRHAPI_PexHostRequest& Report) const
{
	const FDateTime DurationStartTime = ActiveSessionState.MatchStartTime.GetTicks() > 0 ? ActiveSessionState.MatchStartTime : ActiveSessionState.ActivationTime;
	if (DurationStartTime.GetTicks() > 0)
	{
		const auto Duration = FDateTime::UtcNow() - DurationStartTime;
		FRHAPI_PexCount Count;
		Count.SetCount(Duration.GetTotalSeconds());
		Report.SetMatchDuration(Count);
	}

	PreparePexReportSessionData(Report, ActiveSessionState.ActivationSessionInfo);
}

void URH_GameInstanceSessionSubsystem::SubmitPEXHostSummary(FRHAPI_PexHostRequest&& Report) const
{
	// match id should have been set before calling this function!
	check (Report.MatchId.Len() > 0);

	// modify the report to add in the session data and other game level data
	ModifyPEXHostSummary(Report);
	
	typedef RallyHereAPI::Traits_CreatePexHost BaseType;
	BaseType::Request Request;
	Request.AuthContext = GetAuthContext();
	Request.PexHostRequest = Report;
	
	auto Helper = MakeShared<FRH_SimpleQueryHelper<BaseType>>(
		BaseType::Delegate(),
		FRH_GenericSuccessWithErrorDelegate::CreateLambda([](bool bSucess, const FRH_ErrorInfo& ErrorInfo)
			{
				if (!bSucess)
				{
					if (ErrorInfo.bIsRHCommonError)
					{
						UE_LOG(LogRallyHereIntegration, Error, TEXT("Failed to submit PEX host summary.  Error Code: %s"), *ErrorInfo.RHCommonError.ErrorCode);
					}
					else
					{
						UE_LOG(LogRallyHereIntegration, Error, TEXT("Failed to submit PEX host summary: %s"), *ErrorInfo.ResponseContent);
					}
				}
				else
				{
					UE_LOG(LogRallyHereIntegration, Log, TEXT("Submitted PEX host summary successfully"));
				}
			}),
		GetDefault<URH_IntegrationSettings>()->PexReportPriority
	);
	
	Helper->Start(RH_APIs::GetAPIs().GetPlayerExperience(), Request);
}

void URH_GameInstanceSessionSubsystem::ModifyPEXClientSummary(FRHAPI_PexClientRequest& Report) const
{
	const FDateTime DurationStartTime = ActiveSessionState.MatchStartTime.GetTicks() > 0 ? ActiveSessionState.MatchStartTime : ActiveSessionState.ActivationTime;
	if (DurationStartTime.GetTicks() > 0)
	{
		const auto Duration = FDateTime::UtcNow() - DurationStartTime;
		FRHAPI_PexCount Count;
		Count.SetCount(Duration.GetTotalSeconds());
		Report.SetMatchDuration(Count);
	}

	PreparePexReportSessionData(Report, ActiveSessionState.ActivationSessionInfo);
}

void URH_GameInstanceSessionSubsystem::SubmitPEXClientSummary(FRHAPI_PexClientRequest&& Report) const
{
	// match id should have been set before calling this function!
	check (Report.MatchId.Len() > 0);

	// modify the report to add in the session data and other game level data
	ModifyPEXClientSummary(Report);
	
	typedef RallyHereAPI::Traits_CreatePexPlayer BaseType;
	BaseType::Request Request;
	Request.AuthContext = GetAuthContext();
	Request.PexClientRequest = Report;

	auto Helper = MakeShared<FRH_SimpleQueryHelper<BaseType>>(
		BaseType::Delegate(),
		FRH_GenericSuccessWithErrorDelegate::CreateLambda([](bool bSucess, const FRH_ErrorInfo& ErrorInfo)
			{
				if (!bSucess)
				{
					if (ErrorInfo.bIsRHCommonError)
					{
						UE_LOG(LogRallyHereIntegration, Error, TEXT("Failed to submit PEX player summary.  Error Code: %s"), *ErrorInfo.RHCommonError.ErrorCode);
					}
					else
					{
						UE_LOG(LogRallyHereIntegration, Error, TEXT("Failed to submit PEX player summary: %s"), *ErrorInfo.ResponseContent);
					}
				}
				else
				{
					UE_LOG(LogRallyHereIntegration, Log, TEXT("Submitted PEX player summary successfully"));
				}
			}),
		GetDefault<URH_IntegrationSettings>()->PexReportPriority
	);
	
	Helper->Start(RH_APIs::GetAPIs().GetPlayerExperience(), Request);
}

void URH_GameInstanceSessionSubsystem::OnNetworkFailure(UWorld* World, UNetDriver* NetDriver, ENetworkFailure::Type FailureType, const FString& ErrorString)
{
	// Stub in case it is needed, the default engine handler should close the map which we detect above
}

void URH_GameInstanceSessionSubsystem::OnTravelFailure(UWorld* World, ETravelFailure::Type FailureType, const FString& ErrorString)
{
	const UGameInstance* pGameInstance = GetGameInstanceSubsystem()->GetGameInstance();
	check(pGameInstance != nullptr);	// if this is somehow nullptr, this object should not exist, and we are in a very broken state

	const FWorldContext* pWorldContext = pGameInstance->GetWorldContext();
	if (pWorldContext == nullptr || pWorldContext->World() != World)
	{
		// not for our world
		return;
	}

	UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s] - %s"), ANSI_TO_TCHAR(__FUNCTION__), *ErrorString);

	if (GetActiveSession() != nullptr)
	{
		StartLeaveInstanceFlow(true);
	}
}

void URH_GameInstanceSessionSubsystem::SetActiveSession(URH_JoinedSession* JoinedSession)
{
	static FName HealthPollTimerName(TEXT("SessionInstanceHealth"));
	static FName BackfillPollTimerName(TEXT("SessionBackfill"));

	const auto* Settings = GetDefault<URH_IntegrationSettings>();
	auto* MatchSubsystem = GetGameInstanceSubsystem()->GetMatchSubsystem();

	// A join token is for one instance: drop it once the active session no longer has that instance (left, or another session)
	const FRHAPI_InstanceInfo* NewInstance = JoinedSession != nullptr ? JoinedSession->GetInstanceData() : nullptr;
	if (NewInstance == nullptr || NewInstance->GetInstanceId() != PendingJoinTokenInstanceId)
	{
		ClearPendingJoinToken();
	}

	auto OldSession = GetActiveSession();
	if (OldSession != nullptr)
	{
		check(OldSession->IsActive());
		OldSession->SetActive(false);
		OldSession->OnSessionUpdatedDelegate.RemoveAll(this);
		if (Settings->bAutoWatchPlayersOnSessionActive)
		{
			OldSession->SetWatchingPlayers(false); // TODO - maybe should be incrementing/decrementing watch counter?
		}

		if (InstanceHealthPoller.IsValid())
		{
			InstanceHealthPoller->StopPoll();
		}
		if (BackfillPoller.IsValid())
		{
			BackfillPoller->StopPoll();
		}
		LogBackfillKeepAliveStopped(TEXT("the active session changed"));

		// reset any polling override as needed for instance health
		auto* PollControl = FRH_PollControl::Get();
		if (PollControl)
		{
			PollControl->ClearPollingIntervalOverride(HealthPollTimerName);
		}

		if (Settings->bAutoCloseMatchOnSessionInactive && ActiveSessionState.bIsHost)
		{
			// Send a match update that the match is now in the closed state
			if (MatchSubsystem != nullptr && !ActiveSessionState.MatchId.IsEmpty())
			{
				const auto& MatchId = ActiveSessionState.MatchId;
				// A game that closes its matches itself (with the real end time and duration) had the record of its last match
				// overwritten here with the session end time and the session-long duration. The auto close remains the fallback
				// for a session that ends without the game closing its match.
				FRHAPI_MatchWithPlayers CachedMatch;
				const bool bAlreadyClosed = MatchSubsystem->GetMatch(MatchId, CachedMatch) && CachedMatch.State_IsSet && CachedMatch.GetState() == ERHAPI_MatchState::Closed;
				if (bAlreadyClosed)
				{
					UE_LOG(LogRallyHereIntegration, Log, TEXT("Match %s is already closed, not closing it again on session inactive"), *MatchId);
				}
				else
				{
					// send an update with the close state and end time
					FRHAPI_MatchRequest UpdateRequest;
					UpdateRequest.SetEndTimestamp(FDateTime::UtcNow());
					UpdateRequest.SetState(ERHAPI_MatchState::Closed);

					// if we can calculate a duration, do so
					const FDateTime DurationStartTime = ActiveSessionState.MatchStartTime.GetTicks() > 0 ? ActiveSessionState.MatchStartTime : ActiveSessionState.ActivationTime;
					if (DurationStartTime.GetTicks() > 0)
					{
						const auto Duration = FDateTime::UtcNow() - DurationStartTime;
						UpdateRequest.SetDurationSeconds(Duration.GetTotalSeconds());
					}

					UE_LOG(LogRallyHereIntegration, Log, TEXT("Closing match %s on session inactive"), *MatchId);
					CloseActiveMatch(UpdateRequest); // was MatchSubsystem->UpdateMatch, see CloseActiveMatch
				}

				// Trigger the bootstrapper log file upload if configured
				if (GetGameInstanceSubsystem()->GetServerBootstrapper() != nullptr)
				{
					GetGameInstanceSubsystem()->GetServerBootstrapper()->ConditionalAutoUploadLogFile();
				}
			}
		}
	}

	// write PEX Summary
	if (ActiveSessionState.PlayerExperienceCollector != nullptr)
	{
		ActiveSessionState.PlayerExperienceCollector->WriteSummary();
	}

	// clear transient flags for new tracking
	ActiveSessionState.ResetState();

	if (JoinedSession != nullptr)
	{
		// set the new active session
		check(!JoinedSession->IsActive());
		ActiveSessionState.Session = JoinedSession;
		ActiveSessionState.ActivationSessionInfo = JoinedSession->GetSessionData();
		ActiveSessionState.ActivationTime = FDateTime::UtcNow();

		auto*& ActiveSession = ActiveSessionState.Session;

		JoinedSession->SetActive(true);
		JoinedSession->OnSessionUpdatedDelegate.AddUObject(this, &URH_GameInstanceSessionSubsystem::OnActiveSessionUpdated);
		if (Settings->bAutoWatchPlayersOnSessionActive)
		{
			JoinedSession->SetWatchingPlayers(true);
		}

		// if this instance is locally hosted, set up host specific logic
		if (ActiveSession->GetInstanceData() != nullptr && IsLocallyHostedInstance(*ActiveSession->GetInstanceData()))
		{
			ActiveSessionState.bIsHost = true;
			
			// if automatic matches are enabled, create one now
			if (Settings->bAutoCreateMatches)
			{
				CreateMatchForSession(ActiveSession);
			}

			// instance health polling kickoff and config check
			if (GetShouldKeepInstanceHealthAlive())
			{
				// initiate polling
				if (InstanceHealthPoller.IsValid())
				{
					InstanceHealthPoller->StartPoll(FRH_PollFunc::CreateUObject(this, &URH_GameInstanceSessionSubsystem::PollInstanceHealth), HealthPollTimerName, true);
				}

				// kick off a check to determine if we need to override our health interval
				auto* PollControl = FRH_PollControl::Get();
				if (PollControl)
				{
					typedef RallyHereAPI::Traits_InstanceHealthConfig BaseType;

					BaseType::Request Request = {};
					Request.AuthContext = GetAuthContext();

					auto PollTimerNameCopy = HealthPollTimerName;
					auto Helper = MakeShared<FRH_SimpleQueryHelper<BaseType>>(
						BaseType::Delegate::CreateLambda([PollTimerNameCopy](const BaseType::Response& Resp)
							{
								auto* PollControl = FRH_PollControl::Get();
								const auto Content = Resp.TryGetDefaultContentAsPointer();
								if (PollControl && Resp.IsSuccessful() && Content != nullptr)
								{
									float NewInterval = Content->CadenceSeconds;
									UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s] - Updating %s timer to %f interval"), ANSI_TO_TCHAR(__FUNCTION__), *PollTimerNameCopy.ToString(), NewInterval);

									FRH_PollTimerSetting NewSetting = PollControl->GetPollTimerSetting(PollTimerNameCopy);
									NewSetting.TimerName = PollTimerNameCopy;	// make sure we set the timer name, as this could be the default configuration
									NewSetting.Interval = NewInterval;
									PollControl->SetPollingIntervalOverride(NewSetting);
								}
							}),
						FRH_GenericSuccessWithErrorDelegate(),
						GetDefault<URH_IntegrationSettings>()->SessionInstanceHealthUpdatePriority
					);

					Helper->Start(RH_APIs::GetSessionsAPI(), Request);
				}
			}

			// backfill polling kickoff and config check
			if (GetShouldKeepBackfillAlive())
			{
				// initiate polling
				StartBackfillKeepAlive(TEXT("session became active"));

				// kick off a check to determine if we need to override our health interval
				auto* PollControl = FRH_PollControl::Get();
				if (PollControl)
				{
					typedef RallyHereAPI::Traits_BackfillConfig BaseType;

					BaseType::Request Request = {};
					Request.AuthContext = GetAuthContext();

					auto PollTimerNameCopy = BackfillPollTimerName;
					auto Helper = MakeShared<FRH_SimpleQueryHelper<BaseType>>(
						BaseType::Delegate::CreateLambda([PollTimerNameCopy](const BaseType::Response& Resp)
							{
								auto* PollControl = FRH_PollControl::Get();
								const auto Content = Resp.TryGetDefaultContentAsPointer();
								if (PollControl && Resp.IsSuccessful() && Content != nullptr)
								{
									const auto CadenceSeconds = Content->Timeout;
									UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s] - Updating %s timer to %f interval"), ANSI_TO_TCHAR(__FUNCTION__), *PollTimerNameCopy.ToString(), CadenceSeconds);

									FRH_PollTimerSetting NewSetting = PollControl->GetPollTimerSetting(PollTimerNameCopy);
									NewSetting.TimerName = PollTimerNameCopy;	// make sure we set the timer name, as this could be the default configuration
									NewSetting.Interval = CadenceSeconds;
									PollControl->SetPollingIntervalOverride(NewSetting);
								}
							}),
						FRH_GenericSuccessWithErrorDelegate(),
						GetDefault<URH_IntegrationSettings>()->SessionInstanceHealthUpdatePriority
					);

					Helper->Start(RH_APIs::GetSessionsAPI(), Request);
				}
			}
			// Backfill keepalive logging
			else
			{
				UE_LOG(LogRHSession, Log, TEXT("Backfill keepalive not started for session %s: %s"), *ActiveSession->GetSessionId(), *GetBackfillKeepAliveStopReason());
			}
		}
		else if (ActiveSession->GetInstanceData() != nullptr)
		{
			check (!IsLocallyHostedInstance(*ActiveSession->GetInstanceData()));

			ActiveSessionState.bIsHost = false;
			
			// if this is not a locally hosted match and a match id is present in the session at this time, cache it to mirror server caching time
			const auto& JoinParams = ActiveSession->GetInstanceData()->GetJoinParams();
			const auto CustomData = JoinParams.GetCustomDataOrNull();
			const auto MatchIdPtr = ActiveSession->GetInstanceData()->GetMatchIdOrNull();
			if (MatchIdPtr != nullptr)
			{
				ActiveSessionState.MatchId = *MatchIdPtr;
				ActiveSessionState.MatchStartTime = ActiveSessionState.ActivationTime;
			}
		}
		
		// initialize a PEX collector if able
		ActiveSessionState.PlayerExperienceCollector = CreatePEXCollector();
	}

	// fire delegates to allow registration of handler objects
	OnActiveSessionChanged.Broadcast(OldSession, ActiveSessionState.Session);
	BLUEPRINT_OnActiveSessionChanged.Broadcast(OldSession, ActiveSessionState.Session);
}


bool URH_GameInstanceSessionSubsystem::GenerateHostURL(const URH_JoinedSession* Session, FURL& lastURL, FURL& outURL) const
{
	if (Session == nullptr)
	{
		return false;
	}

	const auto Instance = Session->GetInstanceData();
	if (Instance == nullptr)
	{
		return false;
	}

	const auto InstanceStartupParams = Instance->GetInstanceStartupParamsOrNull();
	if (!InstanceStartupParams)
	{
		return false;
	}

	FString FormattedURLString = InstanceStartupParams->Map;
	if (const auto Mode = InstanceStartupParams->GetModeOrNull())
	{
		FormattedURLString += FString::Printf(TEXT("?game=%s"), **Mode);
	}

	// append misc params directly, assume they are formated as desired
	FormattedURLString += InstanceStartupParams->GetMiscParams();

	FURL TravelURL(&lastURL, *FormattedURLString, TRAVEL_Absolute);

	// add the RH Session ID to the URL.  This is used to identify if a map loaded was on behalf of the session, for tracking reasons (ex: enable it to be joined once load completes)
	TravelURL.AddOption(*FString::Printf(TEXT("%s%s"), RH_SESSION_PARAMETER_NAME, *Session->GetSessionId()));

	// add the RH Instance Id to the URL.  This is used to identify if a map loaded was on behalf of the instance, for tracking reasons (ex: enable it to be joined once load completes)
	TravelURL.AddOption(*FString::Printf(TEXT("%s%s"), RH_INSTANCE_PARAMETER_NAME, *Instance->GetInstanceId()));

	if (!IsRunningDedicatedServer() && ShouldInstanceBeNetworked(Session))	// dedicated servers always listen
	{
		TravelURL.AddOption(TEXT("Listen"));
	}

	if (TravelURL.Valid && TravelURL.Map.Len() > 0)
	{
		outURL = TravelURL;
		return true;
	}
	return false;
}

bool URH_GameInstanceSessionSubsystem::GenerateJoinURL(const URH_JoinedSession* Session, FURL& lastURL, FURL& outURL) const
{
	if (Session == nullptr)
	{
		return false;
	}

	auto* Instance = Session->GetInstanceData();
	if (Instance == nullptr)
	{
		return false;
	}

	if (Instance->JoinStatus != ERHAPI_InstanceJoinableStatus::Joinable)
	{
		return false;
	}

	const auto JoinParams = Instance->GetJoinParamsOrNull();
	if (!JoinParams || (JoinParams->PublicConnStr.Len() == 0 && JoinParams->PrivateConnStr.Len() == 0))
	{
		return false;
	}

	// TODO - determine private vs public connection
	bool bUsePublic = JoinParams->PublicConnStr.Len() > 0;
	{
		// rule out the default address, which is the Any address in IPv4
		FIPv4Address Addr;
		if (FIPv4Address::Parse(JoinParams->PublicConnStr, Addr) && Addr == FIPv4Address::Any)
		{
			bUsePublic = false;
		}
	}
	const FString FormattedURLString = bUsePublic ? JoinParams->PublicConnStr : JoinParams->PrivateConnStr;

	FURL TravelURL(&lastURL, *FormattedURLString, TRAVEL_Absolute);

	// add the RH Session ID to the URL.  This is used to identify if a map loaded was on behalf of the session, for tracking reasons (ex: enable it to be joined once load completes)
	TravelURL.AddOption(*FString::Printf(TEXT("%s%s"), RH_SESSION_PARAMETER_NAME, *Session->GetSessionId()));

	// add the RH Instance Id to the URL.  This is used to identify if a map loaded was on behalf of the instance, for tracking reasons (ex: enable it to be joined once load completes)
	TravelURL.AddOption(*FString::Printf(TEXT("%s%s"), RH_INSTANCE_PARAMETER_NAME, *Instance->GetInstanceId()));

	if (TravelURL.Valid && TravelURL.Host.Len() > 0)
	{
		outURL = TravelURL;
		return true;
	}

	return false;
}

bool URH_GameInstanceSessionSubsystem::ValidateIncomingConnection(UNetConnection* Connection, FString& ErrorMessage) const
{
	RHStandardEvents::FInstanceLoginReceivedEvent Event;

	const auto* pWorld = GetWorld();	// actors that are not default objects always have a world
	const auto* pSession = GetActiveSession();
	const auto* pSettings = GetDefault<URH_IntegrationSettings>();

	if (Connection != nullptr)
	{
		Event.ConnectionString = RH_JoinToken::RemoveTokensFromURL(Connection->RequestURL);
		auto Platform = RH_GetPlatformFromOSSName(Connection->PlayerId.GetType());
		if (Platform.IsSet())
		{
			Event.PlatformId = EnumToString(Platform.GetValue());
		}
		Event.PlatformUserId = Connection->PlayerId.ToString();
	}

	if (pSession != nullptr)
	{
		Event.SessionId = pSession->GetSessionId();
		if (pSession->GetInstanceData() != nullptr)
		{
			Event.InstanceId = pSession->GetInstanceData()->GetInstanceId();
		}
	}

	ON_SCOPE_EXIT
	{
		auto Provider = GetGameInstanceSubsystem()->GetAnalyticsProvider();
		if (Provider != nullptr)
		{
			Event.IsSuccess = ErrorMessage.Len() == 0;

			Event.EmitTo(Provider);
		}
	};

	// if error message is already set, something else already failed
	if (ErrorMessage.Len() > 0)
	{
		return false;
	}

	if (Connection == nullptr)
	{
		ErrorMessage = TEXT("Connection is null");
		return false;
	}

	// find the player connection and import any player options desired
	FString RequestURL = Connection->RequestURL;

	auto* pRH_Conn = Cast<IRH_IpConnectionInterface>(Connection);
	if (pRH_Conn != nullptr)
	{
		bool bFound = false;
		bool bValid = false;;
		pRH_Conn->ImportPlayerOptionsfromURL(bFound, bValid);

		Event.UserId = pRH_Conn->GetRHPlayerUuid();

		if (pSettings->bRequireImportedPlayerIdsForJoining && !bFound)
		{
			ErrorMessage = TEXT("Could not import player options from URL");
			return false;
		}

		//if it is a game type of world, check required id flag (for now, editor may not have valid IDs for PIE, etc)
		if (pWorld->WorldType == EWorldType::Game)
		{
			if (pSettings->bRequireValidPlayerIdsForJoining && !bValid)
			{
				ErrorMessage = TEXT("Imported player ids are not valid");
				return false;
			}
		}
	}

	const bool bRequiresSecurityToken = ShouldUseSecurityTokensForJoining();

	// A join token that is sent is always checked, and wins over a security token. Without one, the security token is the only way in
	if (ShouldUseJoinTokensForJoining())
	{
		const FURL TempURL(nullptr, *RequestURL, TRAVEL_Absolute);
		const FString LoginJoinToken = TempURL.GetOption(*FString::Printf(TEXT("%s="), RH_JoinToken::LoginOptionName), TEXT(""));
		if (LoginJoinToken.Len() > 0 || !bRequiresSecurityToken)
		{
			const bool bHasInstance = pSession != nullptr && pSession->GetInstanceData() != nullptr;
			if (!bHasInstance)
			{
				// Same as security tokens: with no session to check against, only a bootstrapped dedicated server refuses
				if (IsRunningDedicatedServer() && GetGameInstanceSubsystem()->GetServerBootstrapper() != nullptr && GetGameInstanceSubsystem()->GetServerBootstrapper()->IsBootstrapModeEnabled())
				{
					ErrorMessage = TEXT("Join token could not be validated");
					return false;
				}
				return true;
			}

			FGuid VerifiedPlayerUuid;
			if (!ValidateIncomingJoinToken(Connection, LoginJoinToken, ErrorMessage, VerifiedPlayerUuid))
			{
				return false;
			}
			Event.UserId = VerifiedPlayerUuid;
			return true;
		}
	}

	if (ErrorMessage.Len() == 0 && bRequiresSecurityToken)
	{
		// temporary url to parse out the token
		const FURL TempURL(nullptr, *RequestURL, TRAVEL_Absolute);
		const FString LoginSecurityToken = TempURL.GetOption(TEXT("RHSecurityToken="), TEXT(""));

		// see if a security token was specified for the currently active session
		const FString* SessionSecurityToken = nullptr;
		const TOptional<FString> FallbackSessionSecurityToken = GetFallbackSessionSecurityToken();
		if (pSession != nullptr && pSession->GetInstanceData() != nullptr)
		{
			if (const auto JoinParams = pSession->GetInstanceData()->GetJoinParamsOrNull())
			{
				if (const auto CustomData = JoinParams->GetCustomDataOrNull())
				{
					SessionSecurityToken = CustomData->Find(RH_SessionCustomDataKeys::SessionSecurityTokenName);
				}
			}
		}

		if (SessionSecurityToken != nullptr)
		{
			if (*SessionSecurityToken != LoginSecurityToken)
			{
				ErrorMessage = TEXT("RH Security Token mismatch");
				return false;
			}
		}
		// this token is used to cover cases where clients attempt to connect before the server reads its own session data update to add the token
		else if (FallbackSessionSecurityToken.IsSet())
		{
			if (FallbackSessionSecurityToken.GetValue() != LoginSecurityToken)
			{
				ErrorMessage = TEXT("RH Security Token (fallback) mismatch");
				return false;
			}
		}
		else if (IsRunningDedicatedServer() && GetGameInstanceSubsystem()->GetServerBootstrapper() != nullptr && GetGameInstanceSubsystem()->GetServerBootstrapper()->IsBootstrapModeEnabled())
		{
			// if we are running a dedicated server and the server bootstrapper is enabled, failing to find a token probably means that the server is not part of a valid joinable session
			ErrorMessage = TEXT("Security token could not be validated");
			return false;
		}
	}

	return true;
}

bool URH_GameInstanceSessionSubsystem::ValidateIncomingJoinToken(UNetConnection* Connection, const FString& Token, FString& ErrorMessage, FGuid& OutPlayerUuid) const
{
	OutPlayerUuid.Invalidate();

	// The player ID the connection claimed, if any, must be the one in the token
	auto* pRH_Conn = Cast<IRH_IpConnectionInterface>(Connection);
	const FGuid ClaimedPlayerUuid = pRH_Conn != nullptr ? pRH_Conn->GetRHPlayerUuid() : FGuid();

	FRH_JoinTokenClaims Claims;
	const ERH_JoinTokenResult Result = CheckJoinToken(Token, ClaimedPlayerUuid, Claims);
	if (Result != ERH_JoinTokenResult::Valid)
	{
		ErrorMessage = RH_JoinToken::GetRejectReason(Result);
		UE_LOG(LogRallyHereIntegration, Log, TEXT("Refused a login with join token: %s"), *ErrorMessage);
		return false;
	}

	if (pRH_Conn != nullptr)
	{
		pRH_Conn->SetVerifiedRHPlayerUuid(Claims.PlayerUuid);
	}
	OutPlayerUuid = Claims.PlayerUuid;

	UE_LOG(LogRallyHereIntegration, Log, TEXT("Accepted a login with join token %s for player %s"), *Claims.TokenId, *Claims.PlayerUuid.ToString(EGuidFormats::DigitsWithHyphens));
	return true;
}

ERH_JoinTokenResult URH_GameInstanceSessionSubsystem::CheckJoinToken(const FString& Token, const FGuid& ClaimedPlayerUuid, FRH_JoinTokenClaims& OutClaims) const
{
	const URH_JoinedSession* pSession = GetActiveSession();
	const FRHAPI_InstanceInfo* pInstance = pSession != nullptr ? pSession->GetInstanceData() : nullptr;

	FRH_JoinTokenExpectations Expected;
	Expected.ClaimedPlayerUuid = ClaimedPlayerUuid;
	if (pInstance != nullptr)
	{
		Expected.SessionId = pSession->GetSessionId();
		Expected.InstanceId = pInstance->GetInstanceId();
	}

	// The issuer can't be worked out from the environment ID, but the host's own access token comes from the same environment
	if (pSession != nullptr && pSession->GetSessionOwner().GetInterface() != nullptr)
	{
		const FAuthContextPtr AuthContext = pSession->GetSessionOwner()->GetSessionAuthContext();
		if (AuthContext.IsValid())
		{
			Expected.Issuer = RH_JoinToken::GetIssuerFromAccessToken(AuthContext->GetAccessToken());
		}
	}

	// A player host's clock can't be trusted, so use the server's time when it is known
	Expected.Now = FDateTime::UtcNow();
	URH_GameInstanceSubsystem* pGISS = GetGameInstanceSubsystem();
	if (pGISS != nullptr && pGISS->GetConfigSubsystem() != nullptr)
	{
		FDateTime ServerTime;
		if (pGISS->GetConfigSubsystem()->GetServerTime(ServerTime))
		{
			Expected.Now = ServerTime;
		}
	}

	FString KeyId;
	const ERH_JoinTokenResult Result = JoinTokenKeys.Verify(Token, Expected, OutClaims, KeyId);

	// A key this host does not know may be new: reload the list, at most once every 30 seconds, so a retry can succeed
	if (Result == ERH_JoinTokenResult::UnknownKey && !KeyId.IsEmpty())
	{
		const double Now = FPlatformTime::Seconds();
		if (Now - LastUnknownJoinTokenKeyReloadTime > 30.0)
		{
			LastUnknownJoinTokenKeyReloadTime = Now;
			const_cast<URH_GameInstanceSessionSubsystem*>(this)->LoadJoinTokenKeys();
		}
	}

	return Result;
}

bool URH_GameInstanceSessionSubsystem::ShouldUseSecurityTokensForJoining() const
{
	bool bUse = GetDefault<URH_IntegrationSettings>()->bUseSecurityTokenForJoining;

	URH_GameInstanceSubsystem* pGISS = GetGameInstanceSubsystem();
	URH_ConfigSubsystem* pConfig = IsValid(pGISS) ? pGISS->GetConfigSubsystem() : nullptr;
	FString Override;
	if (IsValid(pConfig) && pConfig->GetKV(TEXT("KVOverrideUseSecurityTokenForJoining"), Override))
	{
		bUse = Override.ToBool();
	}
	return bUse;
}

bool URH_GameInstanceSessionSubsystem::ShouldUseJoinTokensForJoining() const
{
	bool bUse = GetDefault<URH_IntegrationSettings>()->bUseJoinTokenForJoining;

	URH_GameInstanceSubsystem* pGISS = GetGameInstanceSubsystem();
	URH_ConfigSubsystem* pConfig = IsValid(pGISS) ? pGISS->GetConfigSubsystem() : nullptr;
	FString Override;
	if (IsValid(pConfig) && pConfig->GetKV(TEXT("KVOverrideUseJoinTokenForJoining"), Override))
	{
		bUse = Override.ToBool();
	}
	return bUse && RH_JoinToken::IsSupported();
}

bool URH_GameInstanceSessionSubsystem::DoesInstanceAcceptJoinTokens(const FRHAPI_InstanceInfo& Instance)
{
	if (const auto JoinParams = Instance.GetJoinParamsOrNull())
	{
		if (const auto CustomData = JoinParams->GetCustomDataOrNull())
		{
			if (const FString* Algorithms = CustomData->Find(RH_SessionCustomDataKeys::JoinTokenAlgorithmsName))
			{
				TArray<FString> Names;
				Algorithms->ParseIntoArray(Names, TEXT(","));
				return Names.Contains(TEXT("EdDSA"));
			}
		}
	}
	return false;
}

void URH_GameInstanceSessionSubsystem::LoadJoinTokenKeys(TFunction<void(bool)> Done)
{
	if (Done)
	{
		JoinTokenKeyLoadWaiters.Add(MoveTemp(Done));
	}
	if (bJoinTokenKeysLoading)
	{
		return;
	}
	bJoinTokenKeysLoading = true;

	typedef RallyHereAPI::Traits_GetAllJoinTokenPublicKeys BaseType;
	BaseType::Request Request;

	auto Delegate = BaseType::Delegate::CreateWeakLambda(this, [this](const BaseType::Response& Resp)
		{
			bJoinTokenKeysLoading = false;

			bool bSuccess = false;
			if (Resp.IsSuccessful())
			{
				if (const TOptional<FRHAPI_JoinTokenPublicKeyList> Content = Resp.TryGetDefaultContentAsOptional())
				{
					JoinTokenKeys.SetKeys(Content->GetKeys());
					bSuccess = true;
					UE_LOG(LogRallyHereIntegration, Log, TEXT("Loaded %d join token keys"), JoinTokenKeys.Num());
				}
			}
			UE_CLOG(!bSuccess, LogRallyHereIntegration, Warning, TEXT("Could not load join token keys, keeping the %d already loaded"), JoinTokenKeys.Num());

			TArray<TFunction<void(bool)>> Waiters = MoveTemp(JoinTokenKeyLoadWaiters);
			JoinTokenKeyLoadWaiters.Reset();
			for (const auto& Waiter : Waiters)
			{
				Waiter(bSuccess);
			}
		});

	if (!RH_APIs::GetSessionsAPI()->GetAllJoinTokenPublicKeys(Request, Delegate, GetDefault<URH_IntegrationSettings>()->SessionGetTemplatePriority).IsValid())
	{
		// The request could not be sent, so the delegate will not be called
		bJoinTokenKeysLoading = false;
		TArray<TFunction<void(bool)>> Waiters = MoveTemp(JoinTokenKeyLoadWaiters);
		JoinTokenKeyLoadWaiters.Reset();
		for (const auto& Waiter : Waiters)
		{
			Waiter(false);
		}
	}
}

void URH_GameInstanceSessionSubsystem::StartJoinTokenKeyReloads()
{
	if (JoinTokenKeyReloadHandle.IsValid())
	{
		return;
	}

	const float Interval = FMath::Max(60.0f, GetDefault<URH_IntegrationSettings>()->JoinTokenKeyReloadSeconds);
	JoinTokenKeyReloadHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateWeakLambda(this, [this](float)
		{
			const URH_JoinedSession* ActiveSession = GetActiveSession();
			if (ActiveSession == nullptr || !IsLocallyHostedSession(ActiveSession) || !ShouldUseJoinTokensForJoining())
			{
				// Not hosting any more: stop, and load fresh keys when hosting starts again
				JoinTokenKeys.Reset();
				JoinTokenKeyReloadHandle.Reset();
				return false;
			}
			LoadJoinTokenKeys();
			return true;
		}), Interval);
}

void URH_GameInstanceSessionSubsystem::RetryMakeActiveSessionJoinable(UWorld* pWorld)
{
	if (MakeJoinableRetryHandle.IsValid())
	{
		return;
	}

	MakeJoinableRetryHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateWeakLambda(this, [this, WeakWorld = MakeWeakObjectPtr(pWorld), WeakSession = MakeWeakObjectPtr(GetActiveSession())](float)
		{
			MakeJoinableRetryHandle.Reset();
			if (WeakWorld.IsValid() && WeakSession.IsValid() && GetActiveSession() == WeakSession.Get())
			{
				// MakeActiveSessionJoinable loads the keys first when it has none
				if (JoinTokenKeys.Num() == 0)
				{
					JoinTokenKeys.Reset();
				}
				MakeActiveSessionJoinable(WeakWorld.Get());
			}
			return false;
		}), 30.0f);
}

void URH_GameInstanceSessionSubsystem::ClearPendingJoinToken()
{
	PendingJoinToken.Empty();
	PendingJoinTokenInstanceId.Empty();
	PendingJoinTokenPlayerUuid.Invalidate();
	FTSTicker::GetCoreTicker().RemoveTicker(JoinTokenRenewalHandle);
	JoinTokenRenewalHandle.Reset();
}

float URH_GameInstanceSessionSubsystem::GetJoinTokenRenewalDelay(const FDateTime& ExpiresAt)
{
	// Renew at half of the remaining time. The upper limit covers a local clock that is behind the API's: the remaining time then
	// looks longer than it is.
	const double SecondsLeft = (ExpiresAt - FDateTime::UtcNow()).GetTotalSeconds();
	return FMath::Clamp(static_cast<float>(SecondsLeft * 0.5), JoinTokenRenewalMinSeconds, JoinTokenRenewalMaxSeconds);
}

void URH_GameInstanceSessionSubsystem::ScheduleJoinTokenRenewal(float DelaySeconds)
{
	FTSTicker::GetCoreTicker().RemoveTicker(JoinTokenRenewalHandle);
	JoinTokenRenewalHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateWeakLambda(this, [this](float)
		{
			JoinTokenRenewalHandle.Reset();
			RenewJoinToken();
			return false;
		}), DelaySeconds);
}

void URH_GameInstanceSessionSubsystem::RenewJoinToken()
{
	if (PendingJoinToken.IsEmpty())
	{
		return;
	}

	// The client connects again with the same token at every map change, so it is kept valid for as long as the player is in the session
	URH_JoinedSession* Session = GetActiveSession() != nullptr ? GetActiveSession() : DesiredSession;
	const FRHAPI_InstanceInfo* Instance = Session != nullptr ? Session->GetInstanceData() : nullptr;
	const TScriptInterface<IRH_SessionOwnerInterface> Owner = Session != nullptr ? Session->GetSessionOwner() : nullptr;
	if (Instance == nullptr || Instance->GetInstanceId() != PendingJoinTokenInstanceId || Owner.GetInterface() == nullptr || Owner->GetSessionById(Session->GetSessionId()) != Session)
	{
		UE_LOG(LogRallyHereIntegration, Verbose, TEXT("No longer in the session of the join token, not renewing it"));
		ClearPendingJoinToken();
		return;
	}

	Session->CreateInstanceJoinToken(FRH_OnSessionGetInstanceJoinTokenDelegate::CreateWeakLambda(this, [this, InstanceId = PendingJoinTokenInstanceId](bool bSuccess, const FRHAPI_InstanceJoinTokenResponse& Response, const FRH_ErrorInfo& ErrorInfo)
		{
			if (PendingJoinToken.IsEmpty() || PendingJoinTokenInstanceId != InstanceId)
			{
				return; // left, or joining another instance
			}

			if (bSuccess)
			{
				PendingJoinToken = Response.GetToken();
				UE_LOG(LogRallyHereIntegration, Log, TEXT("Renewed the join token for Instance %s, it expires at %s"), *InstanceId, *Response.GetExpiresAt().ToIso8601());
				ScheduleJoinTokenRenewal(GetJoinTokenRenewalDelay(Response.GetExpiresAt()));
			}
			else
			{
				// The current token may still be valid: keep it and try again soon
				UE_LOG(LogRallyHereIntegration, Warning, TEXT("Could not renew the join token for Instance %s, trying again in %.0f seconds"), *InstanceId, JoinTokenRenewalMinSeconds);
				ScheduleJoinTokenRenewal(JoinTokenRenewalMinSeconds);
			}
		}));
}

FString URH_GameInstanceSessionSubsystem::GetJoinTokenForServerAuth(const FGuid& PlayerUuid) const
{
	const URH_JoinedSession* pSession = GetActiveSession();
	const FRHAPI_InstanceInfo* pInstance = pSession != nullptr ? pSession->GetInstanceData() : nullptr;
	if (pInstance == nullptr || PendingJoinToken.Len() == 0 || PendingJoinTokenInstanceId != pInstance->GetInstanceId() || PendingJoinTokenPlayerUuid != PlayerUuid)
	{
		return FString();
	}

	// A session the player has left stays active until the leave flow runs, but its owner no longer has it. A token sent then would
	// let the player back in until it expires.
	const TScriptInterface<IRH_SessionOwnerInterface> Owner = pSession->GetSessionOwner();
	if (Owner.GetInterface() == nullptr || Owner->GetSessionById(pSession->GetSessionId()) != pSession)
	{
		return FString();
	}
	return PendingJoinToken;
}

void URH_GameInstanceSessionSubsystem::GameModePreloginEvent(class AGameModeBase* GameMode, const FUniqueNetIdRepl& NewPlayer, FString& ErrorMessage)
{
	// find the player connection and import any player options desired
	auto* pWorld = GetWorld();
	FString RequestURL;
	if (pWorld->NetDriver != nullptr && pWorld->NetDriver->ClientConnections.Num() > 0)
	{
		const auto NetDriver = pWorld->NetDriver;
		for (int i = NetDriver->ClientConnections.Num() - 1; i >= 0; --i)
		{
			auto Client = NetDriver->ClientConnections[i];
			if (Client->PlayerId == NewPlayer && Client->ClientLoginState == EClientLoginState::LoggingIn)
			{
				ValidateIncomingConnection(Client, ErrorMessage);
				break;
			}
		}
	}
}

void URH_GameInstanceSessionSubsystem::GameModePostLoginEvent(class AGameModeBase* GameMode, APlayerController* NewPlayer)
{
	RHStandardEvents::FInstanceJoinReceivedEvent Event;

	Event.IsSuccess = NewPlayer != nullptr;

	const auto* pWorld = GetWorld();	// actors that are not default objects always have a world
	const auto* pSession = GetActiveSession();

	if (pSession != nullptr)
	{
		Event.SessionId = pSession->GetSessionId();
		if (pSession->GetInstanceData() != nullptr)
		{
			Event.InstanceId = pSession->GetInstanceData()->GetInstanceId();
		}
	}

	TOptional<FGuid> PlayerId = RH_GetPlayerUuidFromPlayerController(NewPlayer);
	if (PlayerId.IsSet() && !PlayerId->IsValid())
	{
		PlayerId.Reset();
	}

	if (PlayerId.IsSet() && PlayerId->IsValid())
	{
		Event.UserId = PlayerId;
	}

	auto Provider = GetGameInstanceSubsystem()->GetAnalyticsProvider();
	if (Provider != nullptr)
	{
		Event.EmitTo(Provider);
	}

	// if the player has already begun play (or is beginning it), update the player context and match, otherwise we need to wait for the beginplay state to verify that the match data is correct
	// this is due to player logins happening during play actor spawn, which happens before begin play and post load map callbacks, which is where we determine if we need to clean up old state
	if (NewPlayer != nullptr && PlayerId.IsSet() && (NewPlayer->IsActorBeginningPlay() || NewPlayer->HasActorBegunPlay()))
	{
		// lookup if an existing context exists for the player, else make a new one
		auto* PlayerContext = ActiveSessionState.PlayerContexts.FindByPredicate([PlayerId](const FRH_ActiveSessionStatePlayerContext& Context) { return Context.RHPlayerId == PlayerId.GetValue(); });
		if (PlayerContext == nullptr)
		{
			// create a new context for the player
			FRH_ActiveSessionStatePlayerContext NewContext;
			NewContext.RHPlayerId = PlayerId.GetValue();
			auto Index = ActiveSessionState.PlayerContexts.Add(NewContext);
			PlayerContext = &ActiveSessionState.PlayerContexts[Index];
		}

		// update the context with the new controller, and set join time
		PlayerContext->Controller = NewPlayer;
		PlayerContext->JoinedTime = FDateTime::UtcNow();
		PlayerContext->LeaveTime = FDateTime(); // unset means connected

		// update the match player
		auto Settings = GetDefault<URH_IntegrationSettings>();
		auto pMatchSubsystem = GetGameInstanceSubsystem()->GetMatchSubsystem();
		auto MatchId = GetActiveMatchId();
		if (pMatchSubsystem != nullptr && !MatchId.IsEmpty() && Settings->bAutoAddConnectedPlayersToMatches)
		{
			FRHAPI_MatchPlayerRequest MatchPlayer;

			MatchPlayer.SetPlayerUuid(PlayerContext->RHPlayerId);
			MatchPlayer.SetJoinedMatchTimestamp(PlayerContext->JoinedTime);

			pMatchSubsystem->UpdateMatchPlayer(MatchId, PlayerContext->RHPlayerId, MatchPlayer);
		}
	}
}

void URH_GameInstanceSessionSubsystem::GameModeLogoutEvent(class AGameModeBase* GameMode, AController* Exiting)
{
	RHStandardEvents::FInstanceClientDisconnectEvent Event;

	const auto* pWorld = GetWorld();	// actors that are not default objects always have a world
	const auto* pSession = GetActiveSession();

	if (pSession != nullptr)
	{
		Event.SessionId = pSession->GetSessionId();
		if (pSession->GetInstanceData() != nullptr)
		{
			Event.InstanceId = pSession->GetInstanceData()->GetInstanceId();
		}
	}

	// lookup the player context using the controller reference (as the local player or connection may be gone)
	auto* PlayerContext = ActiveSessionState.PlayerContexts.FindByPredicate([Exiting](const FRH_ActiveSessionStatePlayerContext& Context) { return Context.Controller == Exiting; });
	if (PlayerContext != nullptr)
	{
		// clear the controller reference, as it will be invalid soon
		PlayerContext->Controller = nullptr;

		// update the context with the leave time
		PlayerContext->LeaveTime = FDateTime::UtcNow();

		// calculate the duration, add to duration connected in case this is not the only time this player has been connected
		PlayerContext->DurationSeconds += (PlayerContext->LeaveTime - PlayerContext->JoinedTime).GetTotalSeconds();

		// update the event with the player id
		Event.UserId = PlayerContext->RHPlayerId;
	}

	// emit the event
	auto Provider = GetGameInstanceSubsystem()->GetAnalyticsProvider();
	if (Provider != nullptr)
	{
		Event.EmitTo(Provider);
	}

	// update the match player
	if (PlayerContext != nullptr)
	{
		auto Settings = GetDefault<URH_IntegrationSettings>();
		auto pMatchSubsystem = GetGameInstanceSubsystem()->GetMatchSubsystem();
		auto MatchId = GetActiveMatchId();
		if (pMatchSubsystem != nullptr && !MatchId.IsEmpty() && Settings->bAutoAddConnectedPlayersToMatches)
		{
			FRHAPI_MatchPlayerRequest MatchPlayer;
			MatchPlayer.SetPlayerUuid(PlayerContext->RHPlayerId);
			MatchPlayer.SetLeftMatchTimestamp(PlayerContext->LeaveTime);
			MatchPlayer.SetDurationSeconds(PlayerContext->DurationSeconds);

			pMatchSubsystem->UpdateMatchPlayer(MatchId, PlayerContext->RHPlayerId, MatchPlayer);
		}
	}
}

void URH_GameInstanceSessionSubsystem::CreateMatchForSession(const URH_JoinedSession* Session, const FString& InMatchId)
{
	const auto* Settings = GetDefault<URH_IntegrationSettings>();
	auto* pMatchSubsystem = GetGameInstanceSubsystem()->GetMatchSubsystem();

	if (pMatchSubsystem == nullptr)
	{
		UE_LOG(LogRallyHereIntegration, Error, TEXT("Match subsystem is not available, cannot create match"));
		return;
	}
	else if (Session == nullptr)
	{
		UE_LOG(LogRallyHereIntegration, Error, TEXT("Session is null, cannot create match"));
		return;
	}
	
	const auto* InstanceData = Session->GetInstanceData();

	// create the match id we will use to track the match
	const auto MatchId = InMatchId.Len() > 0 ? InMatchId : FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphensLower);

	UE_LOG(LogRallyHereIntegration, Log, TEXT("Creating match for session %s with match id %s"), *Session->GetSessionId(), *MatchId);

	// update the state object with the active match id, to lock it in (all future calls will use this value)
	const FString PreviousMatchId = ActiveSessionState.MatchId;
	ActiveSessionState.MatchId = MatchId;
	HandleActiveMatchChanged(PreviousMatchId);

	// Send a match create request to the match subsystem
	{
		// send an update with initial data satte
		FRHAPI_MatchRequest UpdateRequest;
		UpdateRequest.SetStartTimestamp(FDateTime::UtcNow());
		UpdateRequest.SetState(ERHAPI_MatchState::Pending);

		// set the session id
		const FString SessionId = Session->GetSessionId();
		{
			TArray<FRHAPI_MatchSession> Sessions;
			{
				FRHAPI_MatchSession NewSession;
				NewSession.SetSessionId(SessionId);

				if (InstanceData != nullptr)
				{
					auto ProfileId = InstanceData->GetMatchMakingProfileIdOrNull();
					if (ProfileId != nullptr)
					{
						NewSession.SetMatchmakingProfileId(*ProfileId);
					}
				}
				Sessions.Add(NewSession);
			}
			UpdateRequest.SetSessions(Sessions);
		}

		// set the Instance id
		FString InstanceId;
		if (InstanceData != nullptr)
		{
			InstanceId = InstanceData->GetInstanceId();
			TArray<FRHAPI_MatchInstance> Instances;
			{
				FRHAPI_MatchInstance NewInstance;
				
				NewInstance.SetInstanceId(InstanceId);

				auto* HostPlayerId = InstanceData->GetHostPlayerUuidOrNull();
				if (HostPlayerId != nullptr)
				{
					NewInstance.SetHostPlayerUuid(*HostPlayerId);
				}
				auto* RegionId = Session->GetSessionData().GetRegionIdOrNull();
				if (RegionId != nullptr)
				{
					NewInstance.SetRegionId(*RegionId);
				}
				//NewInstance.SetLaunchRequestTemplateId(InstanceData->GetInstanceStartupParams().launchtemplate)
				NewInstance.SetMap(InstanceData->GetInstanceStartupParams().Map);
				auto* GameMode = InstanceData->GetInstanceStartupParams().GetModeOrNull();
				if (GameMode != nullptr)
				{
					NewInstance.SetGameMode(*GameMode);
				}
				// assume match host type can be converted directly by name from instance host type
				ERHAPI_MatchHostType HostType;
				if (EnumFromString(EnumToString(InstanceData->GetHostType()), HostType))
				{
					NewInstance.SetHostType(HostType);
				}

				Instances.Add(NewInstance);
			}
			UpdateRequest.SetInstances(Instances);
		}

		// set the allocation id
		if (InstanceData != nullptr)
		{
			const auto AllocationId = InstanceData->GetAllocationIdOrNull();
			if (AllocationId != nullptr)
			{
				TArray<FRHAPI_MatchAllocation> Allocations;
				{
					FRHAPI_MatchAllocation NewAllocation;
					NewAllocation.SetAllocationId(InstanceData->GetAllocationId());
					Allocations.Add(NewAllocation);
				}
				UpdateRequest.SetAllocations(Allocations);
			}
		}
		
		// scan through all known local and remote players for connected players, and add them.  We do not set much state since we cannot determine much here
		auto* pWorld = GetGameInstanceSubsystem()->GetGameInstance()->GetWorld();
		if (Settings->bAutoAddConnectedPlayersToMatches && pWorld != nullptr)
		{
			TArray<FRHAPI_MatchPlayerRequest> Players;
			// add existing local players
			for (auto LP : GetGameInstanceSubsystem()->GetGameInstance()->GetLocalPlayers())
			{
				auto* pRH_LP = Cast<IRH_LocalPlayerInterface>(LP);
				if (pRH_LP != nullptr)
				{
					FRHAPI_MatchPlayerRequest NewPlayer;
					const auto& PlayerId = pRH_LP->GetRHPlayerUuid();
					NewPlayer.SetPlayerUuid(PlayerId);
					NewPlayer.SetJoinedMatchTimestamp(FDateTime::UtcNow());
					Players.Add(NewPlayer);
				}
			}

			// add existing remote players			
			FString RequestURL;
			if (pWorld->NetDriver != nullptr && pWorld->NetDriver->ClientConnections.Num() > 0)
			{
				for (auto Connection : pWorld->NetDriver->ClientConnections)
				{
					auto* pRH_Conn = Cast<IRH_IpConnectionInterface>(Connection);
					if (pRH_Conn != nullptr)
					{
						FRHAPI_MatchPlayerRequest NewPlayer;
						const auto& PlayerId = pRH_Conn->GetRHPlayerUuid();
						NewPlayer.SetPlayerUuid(PlayerId);
						NewPlayer.SetJoinedMatchTimestamp(FDateTime::UtcNow());
						Players.Add(NewPlayer);
					}
				}
			}
			UpdateRequest.SetPlayers(Players);
		}

		// create the match and set as active
		pMatchSubsystem->UpdateMatch(GetActiveMatchId(), UpdateRequest, FRH_OnMatchUpdateCompleteDelegate::CreateWeakLambda(this, [this, WeakSession = MakeWeakObjectPtr(Session), SessionId, InstanceId](bool bSuccess, const FRHAPI_MatchWithPlayers& Match, const FRH_ErrorInfo& ErrorInfo)
			{
				if (bSuccess)
				{
					// emit an audit event to session hinting at the match id
					if (WeakSession.IsValid())
					{
						auto Session = WeakSession.Get();
						
						FRHAPI_CreateAuditRequest AuditRequest;
						AuditRequest.SetSessionId(Session->GetSessionId());
						if (!InstanceId.IsEmpty())
						{
							AuditRequest.SetInstanceId(InstanceId);
						}

						const auto MatchId = Match.GetMatchIdOrNull();
						if (MatchId != nullptr)
						{
							AuditRequest.SetMatchId(*MatchId);
						}

						AuditRequest.SetEventName(TEXT("create_match"));

						Session->EmitAuditEvent(AuditRequest);
					}
				}
			}));
	}
}

void URH_GameInstanceSessionSubsystem::HandleActiveMatchChanged(const FString& PreviousMatchId)
{
	const FDateTime Now = FDateTime::UtcNow();

	if (PreviousMatchId.IsEmpty() || PreviousMatchId == ActiveSessionState.MatchId)
	{
		// first match of the active session: nothing has been tracked yet, and SetActiveSession creates the PEX collector
		if (PreviousMatchId.IsEmpty())
		{
			ActiveSessionState.MatchStartTime = Now;
		}
		return;
	}

	// the PEX collector caches the match id it reports under: finish the one of the previous match (before the start
	// time changes, a summary written here still belongs to the previous match)
	if (ActiveSessionState.PlayerExperienceCollector != nullptr)
	{
		ActiveSessionState.PlayerExperienceCollector->Close();
		ActiveSessionState.PlayerExperienceCollector = nullptr;
	}

	ActiveSessionState.MatchStartTime = Now;

	// the connected time of a player is reported per match (GameModeLogoutEvent), so it starts again with the match
	const auto* Settings = GetDefault<URH_IntegrationSettings>();
	auto* pMatchSubsystem = GetGameInstanceSubsystem()->GetMatchSubsystem();
	int32 NumConnectedPlayers = 0;
	for (auto& PlayerContext : ActiveSessionState.PlayerContexts)
	{
		if (!PlayerContext.Controller.IsValid())
		{
			continue;
		}
		++NumConnectedPlayers;

		// still connected (no map change, or players were carried over): finish the time in the previous match
		if (ActiveSessionState.bIsHost && pMatchSubsystem != nullptr && Settings->bAutoAddConnectedPlayersToMatches)
		{
			FRHAPI_MatchPlayerRequest MatchPlayer;
			MatchPlayer.SetPlayerUuid(PlayerContext.RHPlayerId);
			MatchPlayer.SetLeftMatchTimestamp(Now);
			MatchPlayer.SetDurationSeconds(PlayerContext.DurationSeconds + (Now - PlayerContext.JoinedTime).GetTotalSeconds());

			pMatchSubsystem->UpdateMatchPlayer(PreviousMatchId, PlayerContext.RHPlayerId, MatchPlayer);
		}

		// and start the clock again for the new match (CreateMatchForSession adds connected players to it with this join time)
		PlayerContext.JoinedTime = Now;
		PlayerContext.LeaveTime = FDateTime();
		PlayerContext.DurationSeconds = 0.0f;
	}

	// players that have left get a new context if they return (GameModePostLoginEvent)
	ActiveSessionState.PlayerContexts.RemoveAll([](const FRH_ActiveSessionStatePlayerContext& Context) { return !Context.Controller.IsValid(); });

	// the host keeps every match it updates in the match cache, drop the one that is over
	if (ActiveSessionState.bIsHost && pMatchSubsystem != nullptr)
	{
		pMatchSubsystem->RemoveMatchFromCache(PreviousMatchId);
	}

	// a new PEX collector, which caches the new match id
	ActiveSessionState.PlayerExperienceCollector = CreatePEXCollector();

	UE_LOG(LogRallyHereIntegration, Log, TEXT("Active match changed from %s to %s, per-match tracking restarted (%d connected players)"), *PreviousMatchId, *ActiveSessionState.MatchId, NumConnectedPlayers);
}

void URH_GameInstanceSessionSubsystem::OnActiveSessionUpdated(URH_SessionView* UpdatedSession)
{
	// Backfill keepalive logging: a host whose keepalive stopped restarts it when the session has a backfill to keep alive again (a new backfill id, or an instance joinable again)
	if (UpdatedSession != nullptr && UpdatedSession == ActiveSessionState.Session && ActiveSessionState.bIsHost
		&& BackfillPoller.IsValid() && !BackfillPoller->IsActive() && GetShouldKeepBackfillAlive())
	{
		StartBackfillKeepAlive(TEXT("the session has a backfill again"));
	}

	// the host sets the active match id itself (CreateMatchForSession); a client mirrors the match id of the instance
	if (UpdatedSession == nullptr || UpdatedSession != ActiveSessionState.Session || ActiveSessionState.bIsHost)
	{
		return;
	}

	const auto* InstanceData = ActiveSessionState.Session->GetInstanceData();
	const auto MatchIdPtr = InstanceData != nullptr ? InstanceData->GetMatchIdOrNull() : nullptr;
	if (MatchIdPtr == nullptr || MatchIdPtr->IsEmpty() || *MatchIdPtr == ActiveSessionState.MatchId)
	{
		return;
	}

	const FString PreviousMatchId = ActiveSessionState.MatchId;
	ActiveSessionState.MatchId = *MatchIdPtr;
	HandleActiveMatchChanged(PreviousMatchId);

	// no match id was known when the session became active, so no PEX collector could be created then
	if (PreviousMatchId.IsEmpty() && ActiveSessionState.PlayerExperienceCollector == nullptr)
	{
		ActiveSessionState.PlayerExperienceCollector = CreatePEXCollector();
	}
}

// The host's own players log in before the world begins play, so GameModePostLoginEvent never gives them a player context
void URH_GameInstanceSessionSubsystem::TrackPlayersInHostedWorld(UWorld* pWorld)
{
	if (pWorld == nullptr || !ActiveSessionState.bIsHost)
	{
		return;
	}

	const FDateTime Now = FDateTime::UtcNow();
	for (auto It = pWorld->GetPlayerControllerIterator(); It; ++It)
	{
		APlayerController* PC = It->Get();
		const TOptional<FGuid> PlayerId = RH_GetPlayerUuidFromPlayerController(PC);
		if (!PlayerId.IsSet() || !PlayerId->IsValid())
		{
			continue;
		}

		auto* PlayerContext = ActiveSessionState.PlayerContexts.FindByPredicate([&PlayerId](const FRH_ActiveSessionStatePlayerContext& Context) { return Context.RHPlayerId == PlayerId.GetValue(); });
		if (PlayerContext == nullptr)
		{
			PlayerContext = &ActiveSessionState.PlayerContexts.AddDefaulted_GetRef();
			PlayerContext->RHPlayerId = PlayerId.GetValue();
			// the time CreateMatchForSession added the player to the match with
			PlayerContext->JoinedTime = ActiveSessionState.MatchStartTime.GetTicks() > 0 ? ActiveSessionState.MatchStartTime : Now;
		}
		else if (PlayerContext->LeaveTime.GetTicks() > 0)
		{
			// back after a map change, which logged the player out and counted the time until then
			PlayerContext->JoinedTime = Now;
			PlayerContext->LeaveTime = FDateTime();
		}
		// else the player never logged out (seamless travel can replace the controller): the time since JoinedTime still counts
		PlayerContext->Controller = PC;
	}
}

void URH_GameInstanceSessionSubsystem::CloseActiveMatch(const FRHAPI_MatchRequest& CloseRequest)
{
	auto* pMatchSubsystem = GetGameInstanceSubsystem()->GetMatchSubsystem();
	const FString MatchId = ActiveSessionState.MatchId;
	if (pMatchSubsystem == nullptr || MatchId.IsEmpty())
	{
		return;
	}

	// A player host sends every player again, also those that have left: a leave time sent moments ago by
	// GameModeLogoutEvent would race with the close. The leave times cannot be part of the close request itself, since a
	// player list in a match update replaces the players of the match. A dedicated server may write to a closed match.
	TArray<FRHAPI_MatchPlayerRequest> MatchPlayers;
	if (!IsRunningDedicatedServer() && GetDefault<URH_IntegrationSettings>()->bAutoAddConnectedPlayersToMatches)
	{
		const FDateTime Now = FDateTime::UtcNow();
		for (const auto& PlayerContext : ActiveSessionState.PlayerContexts)
		{
			// not a test of the controller: it can be replaced or destroyed without a logout
			const bool bConnected = PlayerContext.LeaveTime.GetTicks() == 0;

			FRHAPI_MatchPlayerRequest& MatchPlayer = MatchPlayers.AddDefaulted_GetRef();
			MatchPlayer.SetPlayerUuid(PlayerContext.RHPlayerId);
			MatchPlayer.SetLeftMatchTimestamp(bConnected ? Now : PlayerContext.LeaveTime);
			MatchPlayer.SetDurationSeconds(PlayerContext.DurationSeconds + (bConnected ? (Now - PlayerContext.JoinedTime).GetTotalSeconds() : 0.0));
		}
	}

	if (MatchPlayers.Num() == 0)
	{
		pMatchSubsystem->UpdateMatch(MatchId, CloseRequest);
		return;
	}

	// close the match once every player update has been answered, whether it succeeded or not
	TSharedRef<int32> NumPending = MakeShared<int32>(MatchPlayers.Num());
	for (const auto& MatchPlayer : MatchPlayers)
	{
		pMatchSubsystem->UpdateMatchPlayer(MatchId, MatchPlayer.GetPlayerUuid(), MatchPlayer, FRH_OnMatchPlayerUpdateCompleteDelegate::CreateWeakLambda(pMatchSubsystem, [pMatchSubsystem, MatchId, CloseRequest, NumPending](bool bSuccess, const FRHAPI_MatchPlayerWithMatch& Player, const FRH_ErrorInfo& ErrorInfo)
			{
				if (--(*NumPending) == 0)
				{
					pMatchSubsystem->UpdateMatch(MatchId, CloseRequest);
				}
			}));
	}
}

URH_PEXCollector* URH_GameInstanceSessionSubsystem::CreatePEXCollector()
{
	auto PEXCollector = NewObject<URH_PEXCollector>(this);

	if (PEXCollector->Init(this))
	{
		return PEXCollector;
	}

	return nullptr;
}


bool URH_GameInstanceSessionSubsystem::GetShouldKeepInstanceHealthAlive_Implementation() const
{
	const auto ActiveSession = GetActiveSession();
	if (ActiveSession != nullptr
		&& GetActiveSession()->IsOnline()
		&& IsLocallyHostedInstance(*ActiveSession->GetInstanceData()))
	{
		return true;
	}

	return false;
}

ERHAPI_InstanceHealthStatus URH_GameInstanceSessionSubsystem::GetInstanceHealthStatusToReport_Implementation() const
{
	return ERHAPI_InstanceHealthStatus::Healthy;
}

void URH_GameInstanceSessionSubsystem::PollInstanceHealth(const FRH_PollCompleteFunc& Delegate)
{
	// make sure the active session is locally hosted
	auto* ActiveSession = GetActiveSession();
	if (	ActiveSession != nullptr
		&&	ActiveSession->GetInstanceData() != nullptr
		&&	GetShouldKeepInstanceHealthAlive()
		)
	{
		ActiveSession->UpdateInstanceHealth(GetInstanceHealthStatusToReport(), 
			FRH_GenericSuccessWithErrorDelegate::CreateWeakLambda(this, [this, Delegate](bool bSuccess, const FRH_ErrorInfo& ErrorInfo)
				{
					if (!bSuccess && ErrorInfo.ResponseCode == EHttpResponseCodes::NotFound)
					{
						UE_LOG(LogRHSession, Warning, TEXT("[%s] - Instance health not found, polling session"), ANSI_TO_TCHAR(__FUNCTION__))

						// its possible the session has closed this instance or is gone, in which case, poll the session immediately to trigger logic faster rather than waiting on cleanup on next poll cycle
						auto ActiveSession = GetActiveSession();
						if (ActiveSession != nullptr)
						{
							ActiveSession->ForcePollForUpdate();
						}
					}

					Delegate.ExecuteIfBound(bSuccess, GetShouldKeepInstanceHealthAlive());
				}
			));
	}
	else
	{
		// stop the timer if no active session and instance
		Delegate.ExecuteIfBound(false, false);
	}
}

bool URH_GameInstanceSessionSubsystem::GetShouldKeepBackfillAlive_Implementation() const
{
	auto* ActiveSession = GetActiveSession();
	if (ActiveSession == nullptr || ActiveSession->GetInstanceData() == nullptr || !ShouldInstanceBeNetworked(ActiveSession))
	{
		return false;
	}

	// if session has no backfill info, then we cannot backfill it
	const auto BackfillInfo = ActiveSession->GetSessionData().GetBackfillOrNull();
	if (!BackfillInfo || BackfillInfo->GetBackfillId().IsEmpty())
	{
		return false;
	}

	// if a backfill termination was requested, we should not keep it alive
	if (IsBackfillTerminated())
	{
		return false;
	}

	// check if instance is in a state where we do not want to keep backfill alive
	auto JoinStatus = ActiveSession->GetInstanceData()->GetJoinStatus();
	switch (JoinStatus)
	{
	case ERHAPI_InstanceJoinableStatus::Closed:
		return false;
	}

	return true;
}

// Backfill keepalive logging
FString URH_GameInstanceSessionSubsystem::GetBackfillKeepAliveStopReason() const
{
	auto* ActiveSession = GetActiveSession();
	if (ActiveSession == nullptr)
	{
		return TEXT("no active session");
	}
	if (ActiveSession->GetInstanceData() == nullptr)
	{
		return TEXT("the session has no instance");
	}
	if (!IsLocallyHostedInstance(*ActiveSession->GetInstanceData()))
	{
		return TEXT("the instance is not hosted here");
	}
	if (!ShouldInstanceBeNetworked(ActiveSession))
	{
		return TEXT("the instance is not networked");
	}
	const auto BackfillInfo = ActiveSession->GetSessionData().GetBackfillOrNull();
	if (!BackfillInfo || BackfillInfo->GetBackfillId().IsEmpty())
	{
		return TEXT("the session has no backfill (none was made, or it was deleted or expired)");
	}
	if (IsBackfillTerminated())
	{
		return TEXT("TerminateBackfill was called");
	}
	if (ActiveSession->GetInstanceData()->GetJoinStatus() == ERHAPI_InstanceJoinableStatus::Closed)
	{
		return TEXT("the instance is Closed");
	}
	if (!GetShouldKeepBackfillAlive())
	{
		return TEXT("GetShouldKeepBackfillAlive returned false");
	}
	return FString();
}

void URH_GameInstanceSessionSubsystem::StartBackfillKeepAlive(const TCHAR* Why)
{
	auto* ActiveSession = GetActiveSession();
	if (!BackfillPoller.IsValid() || ActiveSession == nullptr)
	{
		return;
	}
	const auto BackfillInfo = ActiveSession->GetSessionData().GetBackfillOrNull();
	BackfillKeepAliveId = BackfillInfo ? BackfillInfo->GetBackfillId() : FString();
	BackfillAcksSent = 0;
	BackfillAcksFailed = 0;
	bBackfillAckSkipped = false;
	BackfillLastAckTime = FDateTime::UtcNow();
	UE_LOG(LogRHSession, Log, TEXT("Backfill keepalive started for session %s, backfill %s (%s)"), *ActiveSession->GetSessionId(), *BackfillKeepAliveId, Why);
	BackfillPoller->StartPoll(FRH_PollFunc::CreateUObject(this, &URH_GameInstanceSessionSubsystem::PollBackfill), FName(TEXT("SessionBackfill")), false); // same timer name as BackfillPollTimerName in SyncToSession
}

void URH_GameInstanceSessionSubsystem::LogBackfillKeepAliveStopped(const FString& Reason)
{
	if (BackfillKeepAliveId.IsEmpty())
	{
		return;
	}
	const double SecondsSinceAck = (FDateTime::UtcNow() - BackfillLastAckTime).GetTotalSeconds();
	UE_LOG(LogRHSession, Warning, TEXT("Backfill keepalive stopped for backfill %s: %s (%d acks sent, %d failed, last ack %.0f s ago)"), *BackfillKeepAliveId, *Reason, BackfillAcksSent, BackfillAcksFailed, SecondsSinceAck);
	BackfillKeepAliveId.Empty();
}

void URH_GameInstanceSessionSubsystem::PollBackfill(const FRH_PollCompleteFunc& Delegate)
{
	// make sure the active session is locally hosted, and that we want to keep backfill alive
	auto* ActiveSession = GetActiveSession();
	if (	ActiveSession != nullptr
		&&	ActiveSession->GetInstanceData() != nullptr 
		&&	IsLocallyHostedInstance(*ActiveSession->GetInstanceData())
		&&	GetShouldKeepBackfillAlive()
		)
	{
		// send acknowledge if instance is joinable, else just cycle polling
		if (ActiveSession->GetInstanceData()->GetJoinStatus() == ERHAPI_InstanceJoinableStatus::Joinable)
		{
			// Backfill keepalive logging
			if (bBackfillAckSkipped)
			{
				UE_LOG(LogRHSession, Log, TEXT("Backfill keepalive: instance joinable again, acknowledging backfill %s"), *BackfillKeepAliveId);
				bBackfillAckSkipped = false;
			}
			ActiveSession->AcknowledgeBackfill(true,
				FRH_OnSessionUpdatedDelegate::CreateWeakLambda(this, [this, Delegate](bool bSuccess, URH_SessionView* Session, const FRH_ErrorInfo& ErrorInfo)
					{
						// Backfill keepalive logging: a failed ack is logged every time, a success on the first ack and then every 15th (about 5 minutes)
						if (bSuccess)
						{
							++BackfillAcksSent;
							BackfillLastAckTime = FDateTime::UtcNow();
							UE_CLOG(BackfillAcksSent == 1 || BackfillAcksSent % 15 == 0, LogRHSession, Log, TEXT("Backfill keepalive: %d acks sent for backfill %s"), BackfillAcksSent, *BackfillKeepAliveId);
						}
						else
						{
							++BackfillAcksFailed;
							UE_LOG(LogRHSession, Warning, TEXT("Backfill keepalive: ack failed for backfill %s (HTTP %d, %s), last success %.0f s ago"), *BackfillKeepAliveId, ErrorInfo.ResponseCode, *ErrorInfo.ResponseContent.Left(200), (FDateTime::UtcNow() - BackfillLastAckTime).GetTotalSeconds());
						}
						if (!bSuccess && ErrorInfo.ResponseCode == EHttpResponseCodes::NotFound)
						{
							UE_LOG(LogRHSession, Warning, TEXT("[%s] - Backfill not found, polling session"), ANSI_TO_TCHAR(__FUNCTION__))
							// its possible the session has closed this instance or the backfill data is not present, so poll the session to get an updated state.  This should prevent new backfill requests via the state checks in GetShouldKeepBackfillAlive()
							auto ActiveSession = GetActiveSession();
							if (ActiveSession != nullptr)
							{
								ActiveSession->ForcePollForUpdate();
							}
						}

						const bool bKeepGoing = GetShouldKeepBackfillAlive();
						if (!bKeepGoing)
						{
							LogBackfillKeepAliveStopped(GetBackfillKeepAliveStopReason());
						}
						Delegate.ExecuteIfBound(bSuccess, bKeepGoing);
					}
			));
		}
		else
		{
			// Backfill keepalive logging. Open Match deletes a backfill that is not acknowledged for about 96 s
			if (!bBackfillAckSkipped)
			{
				UE_LOG(LogRHSession, Log, TEXT("Backfill keepalive: instance is %s, not acknowledging backfill %s until it is Joinable"), *EnumToString(ActiveSession->GetInstanceData()->GetJoinStatus()), *BackfillKeepAliveId);
				bBackfillAckSkipped = true;
			}
			const bool bKeepGoing = GetShouldKeepBackfillAlive();
			if (!bKeepGoing)
			{
				LogBackfillKeepAliveStopped(GetBackfillKeepAliveStopReason());
			}
			Delegate.ExecuteIfBound(false, bKeepGoing);
		}
	}
	else
	{
		LogBackfillKeepAliveStopped(GetBackfillKeepAliveStopReason());
		// stop the timer if no active session and instance
		Delegate.ExecuteIfBound(false, false);
	}
}

void URH_GameInstanceSessionSubsystem::TerminateBackfill()
{
	UE_LOG(LogRHSession, Log, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));

	if (!ActiveSessionState.bIsBackfillTerminated)
	{
		ActiveSessionState.bIsBackfillTerminated = true;

		// attempt to delete the backfill request if able to
		auto* ActiveSession = GetActiveSession();
		if (ActiveSession != nullptr)
		{
			ActiveSession->DeleteBackfill();
		}
	}
}

ARH_OnlineBeaconHost* URH_GameInstanceSessionSubsystem::CreateBeaconHost(UWorld* pWorld, uint32 Port, bool bShutdownWorldNetDriver)
{
	if (pWorld == nullptr)
	{
		return nullptr;
	}

	if (bShutdownWorldNetDriver)
	{
		GEngine->ShutdownWorldNetDriver(pWorld);
	}

	auto* pBeaconHost = pWorld->SpawnActor<ARH_OnlineBeaconHost>();

	// change port to specified port
	pBeaconHost->ListenPort = Port;
	pBeaconHost->InitHost();

	// fire delegates to allow registration of handler objects
	{
		SCOPED_NAMED_EVENT(RallyHere_BroadcastBeaconCreated, FColor::Purple);
		OnBeaconCreated.Broadcast(pBeaconHost);
		BLUEPRINT_OnBeaconCreated.Broadcast(pBeaconHost);
	}

	pBeaconHost->PauseBeaconRequests(false);

	return pBeaconHost;
}

void URH_GameInstanceSessionSubsystem::SyncToSession(URH_JoinedSession* SessionInfo, const FRH_GameInstanceSessionSyncBlock& InDelegate)
{
	UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));

	// swap our session data for the update
	DesiredSession = SessionInfo;

	FRH_GameInstanceSessionSyncBlock Delegate = InDelegate;

	// if we are transitioning to a session, emit analytics events
	if (SessionInfo != nullptr)
	{
		// notify analytics that we are starting to join a session
		EmitJoinInstanceStartedEvent(DesiredSession);

		// wrapper the delegate to fire the completed analytics event to match the started event
		Delegate = FRH_GameInstanceSessionSyncBlock::FDelegate::CreateWeakLambda(this, [this, InDelegate](bool bSuccess, URH_JoinedSession* Session, const FString& Error, const FRH_ErrorInfo& ErrorInfo)
			{
				// notify analytics that we are done joining a session
				EmitJoinInstanceCompletedEvent(DesiredSession, bSuccess, Error);

				// fire delegate
				InDelegate.ExecuteIfBound(bSuccess, Session, Error, ErrorInfo);
			});
	}

	const FRHAPI_InstanceInfo* newInstanceData = DesiredSession != nullptr ? DesiredSession->GetInstanceData() : nullptr;

	// if we are in a session, and we do not want to be, start leaving (regardless of destination)
	auto pOldActiveSession = GetActiveSession();
	if (pOldActiveSession != nullptr && pOldActiveSession != DesiredSession)
	{
		// leave instance flow will call join flow on the desired session
		StartLeaveInstanceFlow(false, true, Delegate);
	}
	// if we have a session to join and are not in one
	else if (pOldActiveSession == nullptr && DesiredSession != nullptr)
	{
		StartJoinInstanceFlow(Delegate);
	}
	// we are already in the correct instance
	else
	{
		check(pOldActiveSession == DesiredSession);
		Delegate.ExecuteIfBound(true, DesiredSession, TEXT("Already in session"), FRH_ErrorInfo());
	}
}

bool URH_GameInstanceSessionSubsystem::IsReadyToJoinInstance(const URH_JoinedSession* Session, bool bLog) const
{
	FString LogLine;
	bool bIsReady = IsReadyToJoinInstanceWithReason(Session, LogLine);
	if (bLog && LogLine.Len() > 0)
	{
		UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s] - %s"), ANSI_TO_TCHAR(__FUNCTION__), *LogLine);
	}
	return bIsReady;
}

bool URH_GameInstanceSessionSubsystem::IsReadyToJoinInstanceWithReason(const URH_JoinedSession* Session, FString& Error) const
{
	if (Session->IsActive())
	{
		// session is already active, cannot join it
		Error = FString::Printf(TEXT("[%s] - Session already active"), ANSI_TO_TCHAR(__FUNCTION__));
		return false;
	}

	const auto* Instance = Session->GetInstanceData();
	if (Instance == nullptr)
	{
		// session has no instance to join
		Error = FString::Printf(TEXT("[%s] - Session has no instance"), ANSI_TO_TCHAR(__FUNCTION__));
		return false;
	}

	// A Closed instance is never ready to join, for its host as well as for a client. Closed is final ("Host has left,
	// been timed out, or could not be found"), and an instance can stay on its session in that state so its data
	// (instance id, match id, custom data) stays readable. The joinable-state test below covers only instances hosted
	// elsewhere, so a locally hosted Closed instance would otherwise be hosted a second time. Unjoinable is left alone:
	// it may become joinable again, and a host must be able to bring its own Unjoinable instance up.
	if (Instance->GetJoinStatus() == ERHAPI_InstanceJoinableStatus::Closed)
	{
		Error = FString::Printf(TEXT("[%s] - Instance %s of session %s is closed"), ANSI_TO_TCHAR(__FUNCTION__), *Instance->GetInstanceId(), *Session->GetSessionId());
		return false;
	}

	// todo - ensure all local players are in the session
	// see if host player id is in the list of local players
	UGameInstance* pGameInstance = GetGameInstanceSubsystem()->GetGameInstance();

	const auto LocalPlayers = pGameInstance->GetLocalPlayers();
	for (auto LP : LocalPlayers)
	{
		auto pLPSubsystem = LP->GetSubsystem<URH_LocalPlayerSubsystem>();
		if (pLPSubsystem != nullptr && !pLPSubsystem->GetSessionSubsystem()->IsInSession(Session->GetSessionId()))
		{
			// someone is not in the session
			FGuid playerId = FGuid();
			RH_GetPlayerIdFromLocalPlayer(LP, &playerId);
			Error = FString::Printf(TEXT("[%s] - player %s not in session"), ANSI_TO_TCHAR(__FUNCTION__), *playerId.ToString());
			return false;
		}
	}

	auto pWorldContext = pGameInstance->GetWorldContext();

	if (IsLocallyHostedInstance(*Instance))
	{
		FURL hostURL;
		if (GenerateHostURL(Session, pWorldContext->LastURL, hostURL) && hostURL.Valid && hostURL.Map.Len() > 0)
		{
		}
		else
		{
			Error = FString::Printf(TEXT("[%s] - Locally hosted session cannot generated host URL"), ANSI_TO_TCHAR(__FUNCTION__));
			return false;
		}
	}
	else
	{
		// specifically call out joinable state errors
		if (Instance->GetJoinStatus() != ERHAPI_InstanceJoinableStatus::Joinable)
		{
			Error = FString::Printf(TEXT("[%s] - Instance is not in joinable state"), ANSI_TO_TCHAR(__FUNCTION__));
			return false;
		}

		FURL JoinURL;
		if (!GenerateJoinURL(Session, pWorldContext->LastURL, JoinURL))
		{
			Error = FString::Printf(TEXT("[%s] - Could not generate join URL"), ANSI_TO_TCHAR(__FUNCTION__));
			return false;
		}
	}

	return true;
}

const FRHAPI_InstanceInfo* URH_GameInstanceSessionSubsystem::GetInstance() const
{
	if (GetActiveSession() != nullptr)
	{
		return GetActiveSession()->GetSessionData().GetInstanceOrNull();
	}

	return nullptr;
}

bool URH_GameInstanceSessionSubsystem::IsLocallyHostedInstance(const FRHAPI_InstanceInfo& Instance) const
{
	// determine whether a local player is host player
	if (IsRunningDedicatedServer())
	{
		// TEMP DISABLED WHILE INSTANCE REGISTRATION IS BEING FINALIZED
		//check(Instance.HostType == ERHAPI_HostType::Dedicated);
		return true;
	}
	else if (Instance.HostType == ERHAPI_HostType::Player || Instance.HostType == ERHAPI_HostType::Standalone)
	{
		// see if host player id is in the list of local players
		UGameInstance* pGameInstance = GetGameInstanceSubsystem()->GetGameInstance();
		if (pGameInstance != nullptr)
		{
			const TArray<ULocalPlayer*> LocalPlayers = pGameInstance->GetLocalPlayers();
			for (auto player : LocalPlayers)
			{
				FGuid playerId;
				if (RH_GetPlayerIdFromLocalPlayer(player, &playerId)
					&& playerId == Instance.GetHostPlayerUuid())
				{
					return true;
				}
			}
		}
	}

	return false;
}

bool URH_GameInstanceSessionSubsystem::ShouldInstanceBeNetworked(const URH_JoinedSession* Session) const
{
	if (Session == nullptr)
	{
		return false;
	}

	// dedicated servers always listen
	if (IsRunningDedicatedServer())
	{
		return true;
	}

	// only the host can play on a standalone instance, so there is nothing to listen for
	// temporary check until we have a template setting for joinability type
	return !Session->IsOffline() && !Session->IsInstanceStandalone();
}

bool URH_GameInstanceSessionSubsystem::IsPlayerLocal(const FRHAPI_SessionPlayer& Player) const
{
	// see if host player id is in the list of local players
	const UGameInstance* pGameInstance = GetGameInstanceSubsystem()->GetGameInstance();
	if (pGameInstance != nullptr)
	{
		const TArray<ULocalPlayer*> LocalPlayers = pGameInstance->GetLocalPlayers();
		for (const auto LocalPlayer : LocalPlayers)
		{
			FGuid PlayerId;
			if (RH_GetPlayerIdFromLocalPlayer(LocalPlayer, &PlayerId)
				&& PlayerId == Player.PlayerUuid)
			{
				return true;
			}
		}
	}

	return false;
}

void URH_GameInstanceSessionSubsystem::SendGamesightMatchPlayed(UGameInstance* pGameInstance, const FRHAPI_InstanceInfo& RHInstance)
{
	if (auto GamesightHelper = NewObject<URHGamesightHelper>(this))
	{
		const auto LocalPlayers = pGameInstance->GetLocalPlayers();
		for (auto LP : LocalPlayers)
		{
			GamesightHelper->Initialize(pGameInstance, LP);
			auto Params = FGamesightEventParameters();
			Params.TransactionID = RHInstance.GetInstanceId();
			GamesightHelper->SendEvent(EGamesightEvent::ESE_MatchPlayed, Params);
		}
	}
}

bool URH_GameInstanceSessionSubsystem::StartJoinInstanceFlow(const FRH_GameInstanceSessionSyncBlock& Delegate)
{
	UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));

	if (DesiredSession == nullptr)
	{
		Delegate.ExecuteIfBound(false, DesiredSession, TEXT("Session does not exist"), FRH_ErrorInfo());
		return false;
	}
	if (DesiredSession->GetSessionData().GetInstanceOrNull() == nullptr)
	{
		Delegate.ExecuteIfBound(false, DesiredSession, TEXT("Instance does not exist"), FRH_ErrorInfo());
		return false;
	}
	else if (!IsReadyToJoinInstance(DesiredSession, true))
	{
		Delegate.ExecuteIfBound(false, DesiredSession, TEXT("Client not ready to join instance"), FRH_ErrorInfo());
		return false;
	}

	const FRHAPI_Session& Session = DesiredSession->GetSessionData();
	const FRHAPI_InstanceInfo& Instance = DesiredSession->GetSessionData().GetInstance();

	UE_LOG(LogRallyHereIntegration, Log, TEXT("Starting join of Instance under Session %s"), *Session.SessionId);

	// kick travel with flags
	UGameInstance* pGameInstance = GetGameInstanceSubsystem()->GetGameInstance();
	check(pGameInstance != nullptr);	// if this is somehow nullptr, this object should not exist, and we are in a very broken state

	FWorldContext* pWorldContext = pGameInstance->GetWorldContext();
	check(pWorldContext != nullptr && pWorldContext->World() != nullptr);	// if we are somehow travelling without a world context, we are in a broken state, and should not have gotten to this point

	if (IsLocallyHostedInstance(Instance))
	{
		FURL hostURL;
		if (GenerateHostURL(DesiredSession, pWorldContext->LastURL, hostURL) && hostURL.Valid && hostURL.Map.Len() > 0)
		{
			UE_LOG(LogRallyHereIntegration, Log, TEXT("Setting travel to %s"), *hostURL.ToString());

			// set state now before we start travel (which may fail in line)
			SetActiveSession(DesiredSession);

			// store the active session before travelling, in case it gets changed during travel.  We want to make sure we execute the delegate with the correct session reference
			auto ActiveSession = GetActiveSession();

			const bool bTravelStarted = HostTravel(pWorldContext->World(), hostURL);
			
			Delegate.ExecuteIfBound(bTravelStarted, ActiveSession, TEXT("Travel Started"), FRH_ErrorInfo());
			SendGamesightMatchPlayed(pGameInstance, Instance);
			return true;
		}
		else
		{
			UE_LOG(LogRallyHereIntegration, Warning, TEXT("Could not host session because URL could not be generated correctly"));

			StartLeaveInstanceFlow(false, false, Delegate);
			return false;
		}
	}

	// A token from an earlier join is never sent to another instance
	ClearPendingJoinToken();

	// The engine asks for login options when it connects, so the join token has to be in hand before travel starts
	if (DoesInstanceAcceptJoinTokens(Instance))
	{
		URH_JoinedSession* JoiningSession = DesiredSession;
		const FString InstanceId = Instance.GetInstanceId();
		const URH_LocalPlayerSubsystem* pOwner = JoiningSession->GetSessionOwner().GetInterface() != nullptr ? JoiningSession->GetSessionOwner()->GetLocalPlayerSubsystem() : nullptr;
		const FGuid OwnerPlayerUuid = pOwner != nullptr ? pOwner->GetPlayerUuid() : FGuid();

		UE_LOG(LogRallyHereIntegration, Log, TEXT("Getting a join token for Instance %s"), *InstanceId);
		JoiningSession->CreateInstanceJoinToken(FRH_OnSessionGetInstanceJoinTokenDelegate::CreateWeakLambda(this, [this, JoiningSession, InstanceId, OwnerPlayerUuid, Delegate](bool bSuccess, const FRHAPI_InstanceJoinTokenResponse& Response, const FRH_ErrorInfo& ErrorInfo)
			{
				const FRHAPI_InstanceInfo* CurrentInstance = DesiredSession == JoiningSession ? JoiningSession->GetInstanceData() : nullptr;
				if (CurrentInstance == nullptr || CurrentInstance->GetInstanceId() != InstanceId)
				{
					Delegate.ExecuteIfBound(false, JoiningSession, TEXT("Session or instance changed while getting a join token"), ErrorInfo);
					return;
				}

				if (bSuccess)
				{
					PendingJoinToken = Response.GetToken();
					PendingJoinTokenInstanceId = InstanceId;
					PendingJoinTokenPlayerUuid = OwnerPlayerUuid;
					ScheduleJoinTokenRenewal(GetJoinTokenRenewalDelay(Response.GetExpiresAt()));
				}
				else if (GetSecurityTokenForInstance(*CurrentInstance).IsEmpty())
				{
					UE_LOG(LogRallyHereIntegration, Warning, TEXT("Could not get a join token for Instance %s, and it has no other way to join"), *InstanceId);
					Delegate.ExecuteIfBound(false, JoiningSession, TEXT("Could not get a join token"), ErrorInfo);
					return;
				}
				else
				{
					UE_LOG(LogRallyHereIntegration, Warning, TEXT("Could not get a join token for Instance %s, joining with its security token"), *InstanceId);
				}

				TravelToRemoteInstance(Delegate);
			}));
		return true;
	}

	return TravelToRemoteInstance(Delegate);
}

FString URH_GameInstanceSessionSubsystem::GetSecurityTokenForInstance(const FRHAPI_InstanceInfo& Instance)
{
	if (const auto JoinParams = Instance.GetJoinParamsOrNull())
	{
		if (const auto CustomData = JoinParams->GetCustomDataOrNull())
		{
			if (const FString* SecurityToken = CustomData->Find(RH_SessionCustomDataKeys::SessionSecurityTokenName))
			{
				return *SecurityToken;
			}
		}
	}
	return FString();
}

bool URH_GameInstanceSessionSubsystem::TravelToRemoteInstance(const FRH_GameInstanceSessionSyncBlock& Delegate)
{
	if (DesiredSession == nullptr || DesiredSession->GetInstanceData() == nullptr)
	{
		Delegate.ExecuteIfBound(false, DesiredSession, TEXT("Instance does not exist"), FRH_ErrorInfo());
		return false;
	}

	const FRHAPI_InstanceInfo& Instance = *DesiredSession->GetInstanceData();

	UGameInstance* pGameInstance = GetGameInstanceSubsystem()->GetGameInstance();
	check(pGameInstance != nullptr);
	FWorldContext* pWorldContext = pGameInstance->GetWorldContext();
	check(pWorldContext != nullptr && pWorldContext->World() != nullptr);

	FURL JoinURL;
	if (GenerateJoinURL(DesiredSession, pWorldContext->LastURL, JoinURL))
	{
		UE_LOG(LogRallyHereIntegration, Log, TEXT("Setting travel to %s"), *JoinURL.ToString());

		// set state now before we start travel (which may fail in line)
		SetActiveSession(DesiredSession);

		// store the active session before travelling, in case it gets changed during travel.  We want to make sure we execute the delegate with the correct session reference
		auto ActiveSession = GetActiveSession();

		bool bTravelStarted = ClientTravel(pWorldContext->World(), JoinURL);

		Delegate.ExecuteIfBound(bTravelStarted, GetActiveSession(), TEXT("Travel started"), FRH_ErrorInfo());

		SendGamesightMatchPlayed(pGameInstance, Instance);
		return true;
	}
	else
	{
		UE_LOG(LogRallyHereIntegration, Warning, TEXT("Could not join session because URL could not be generated correctly"));
	}

	Delegate.ExecuteIfBound(false, DesiredSession, TEXT("Could not generate URL to join"), FRH_ErrorInfo());

	return false;
}

bool URH_GameInstanceSessionSubsystem::HostTravel(UWorld* pWorld, const FURL& HostURL)
{
	auto ActiveSession = GetActiveSession();
	check(ActiveSession != nullptr);

	bool bIsServerWithBootstrapping = IsRunningDedicatedServer() && URH_GameInstanceServerBootstrapper::IsBootstrapModeEnabled();

	// determine if we can use a restart rather than a travel
	const auto ExistingURL = pWorld->URL;
	
	bool bGameStateMatch = true;
	{
		// map should match in both cases
		UE_CLOG(ExistingURL.Map != HostURL.Map, LogRHSession, Verbose, TEXT("HostTravel: Existing map %s does not match host map %s"), *ExistingURL.Map, *HostURL.Map);
		bGameStateMatch &= ExistingURL.Map == HostURL.Map;		

		const auto& HostMapURLOptionsWhitelist = GetDefault<URH_IntegrationSettings>()->HostMapURLOptionsWhitelist;

		for (const auto& WhitelistOption : HostMapURLOptionsWhitelist)
		{
			const auto& ExistingOption = ExistingURL.GetOption(*WhitelistOption, nullptr);
			const auto& HostOption = HostURL.GetOption(*WhitelistOption, nullptr);
			const bool bMatch = ExistingOption == HostOption;
			UE_CLOG(!bMatch, LogRHSession, Verbose, TEXT("HostTravel: Existing option %s value %s does not match host URL option %s"), *WhitelistOption, ExistingOption ? ExistingOption : TEXT("null"), HostOption ? HostOption : TEXT("null"));
			UE_CLOG(bMatch, LogRHSession, VeryVerbose, TEXT("HostTravel: Existing option %s value %s matches host URL option %s"), *WhitelistOption, ExistingOption ? ExistingOption : TEXT("null"), HostOption ? HostOption : TEXT("null"));
			bGameStateMatch &= bMatch;
		}
	}

	bool bNetworkStateMatch = true;
	{
		const bool bExistingNetworked = pWorld->NetDriver != nullptr && pWorld->NetDriver->IsServer();
		const bool bShouldBeNetworked = ShouldInstanceBeNetworked(ActiveSession);
		const bool bServerNetworkMatch = bExistingNetworked == bShouldBeNetworked;
		UE_CLOG(!bServerNetworkMatch, LogRHSession, Verbose, TEXT("HostTravel: Existing world is %s, but instance should be %s"), bExistingNetworked ? TEXT("networked") : TEXT("not networked"), bShouldBeNetworked ? TEXT("networked") : TEXT("not networked"));
		bNetworkStateMatch &= bServerNetworkMatch;

		// if networked, we must be hosting on the same port as the existing world
		if (bShouldBeNetworked)
		{
			UE_CLOG(ExistingURL.Port != HostURL.Port, LogRHSession, Verbose, TEXT("HostTravel: Existing world port is %d, but session port is %d"), ExistingURL.Port, HostURL.Port);
			bNetworkStateMatch &= ExistingURL.Port == HostURL.Port;
		}
	}

	// determine if players can be transferred to the new world, and kick them if not
	{
		// use the session as a proxy - if the session id matches old vs new world, transfer the players (assume host is loading a new instance for an existing session)
		bool bSessionIdMatch = ExistingURL.GetOption(RH_SESSION_PARAMETER_NAME, nullptr) == HostURL.GetOption(RH_SESSION_PARAMETER_NAME, nullptr);
		bool bCanTransferPlayers = bSessionIdMatch;
		
		// if we cannot transfer players, kick any players currently present that are not the host
		if (!bCanTransferPlayers && pWorld->GetNumPlayerControllers() > 0)
		{
			UE_LOG(LogRHSession, Log, TEXT("HostTravel: Kicking players from world %s"), *pWorld->GetName());
			
			// create a copy of the player controllers, as we will be kicking them
			TArray<APlayerController*> PlayerControllerCopy;
			{
				for (auto It = pWorld->GetPlayerControllerIterator(); It; ++It)
				{
					const auto PC = *It;
					if (PC.IsValid())
					{
						PlayerControllerCopy.Add(PC.Get());
					}
				}
			}

			auto GameSession = pWorld->GetAuthGameMode() ? pWorld->GetAuthGameMode()->GameSession : nullptr;
			const FText KickMessage = FText::FromString(TEXT("Host is loading a new instance"));
			
			for (auto PC : PlayerControllerCopy)
			{
				if (!PC->IsLocalPlayerController() && PC->GetNetConnection() != nullptr)
				{
					// use game session to kick the player if possible, otherwise destroy the controller
					TOptional<FGuid> PlayerUuid = RH_GetPlayerUuidFromPlayerController(PC);
					UE_LOG(LogRHSession, VeryVerbose, TEXT("HostTravel: Kicking player %s (%s)"), *PC->GetName(), PlayerUuid->IsValid() ? *PlayerUuid->ToString(EGuidFormats::DigitsWithHyphensLower) : TEXT("unknown"));
					
					if (GameSession)
					{
						GameSession->KickPlayer(PC, KickMessage);
					}
					else
					{
						// otherwise just destroy the controller
						PC->ClientWasKicked(KickMessage);
						PC->Destroy();
					}
				}
			}
		}
	}
	
	const auto LoadingMethod = GetDefault<URH_IntegrationSettings>()->HostMapLoadMethod;
	const bool bLoadingMethodCanSkipTravel = LoadingMethod == ERH_HostMapLoadMethod::ServerTravelOnlyIfNeeded;
	if (bLoadingMethodCanSkipTravel
		&& bGameStateMatch && bNetworkStateMatch
		)
	{
		UE_LOG(LogRHSession, Log, TEXT("HostTravel: Existing world %s matches state, marking as joinable"), *pWorld->GetName());
		
		// since map is already in the correct stage, mark as joinable to allow clients to join. No map load follows to track the
		// players or to add the connection address, match id and security token, so do all of it here
		TrackPlayersInHostedWorld(pWorld);
		return MakeActiveSessionJoinable(pWorld);
	}
	else
	{
		UE_CLOG(bLoadingMethodCanSkipTravel, LogRHSession, Log, TEXT("HostTravel: Existing world %s does not match state, starting travel"), *pWorld->GetName());
		
		// set status to pending before starting travel (it will run asyncnrhonously on the http thread while travelling)
		FRHAPI_InstanceInfoUpdate InstanceInfo = ActiveSession->GetInstanceUpdateInfoDefaults();
		InstanceInfo.SetJoinStatus(ERHAPI_InstanceJoinableStatus::Pending);
		InstanceInfo.SetVersion(URH_JoinedSession::GetClientVersionForSession());
		ActiveSession->UpdateInstanceInfo(InstanceInfo);

		// if doing a seamless travel, the network must match (as seamless travel will not change network state)
		if (LoadingMethod == ERH_HostMapLoadMethod::SeamlessTravelAlways && bNetworkStateMatch)
		{
			UE_LOG(LogRHSession, Log, TEXT("HostTravel: Starting seamless travel to %s"), *HostURL.ToString(false));
			pWorld->SeamlessTravel(HostURL.ToString(false), true);
		
			return true;
		}
		else // 	ERH_HostMapLoadMethod::ServerTravelAlways, Default
		{
			UE_LOG(LogRHSession, Log, TEXT("HostTravel: Starting server travel to %s"), *HostURL.ToString(false));
			return pWorld->ServerTravel(HostURL.ToString(false), true, false);
		}
	}
}

bool URH_GameInstanceSessionSubsystem::ClientTravel(UWorld* pWorld, const FURL& JoinURL)
{
	FString JoinURLString;
	{
		// since we allow hostnames, which parse incorrectly in the engine when using the default port, temporarily change the default port so taht we can generate the URL properly but contain the default port
		TGuardValue<int32> PortGuard(FURL::UrlConfig.DefaultPort, -1); // DefaultPort is a signed int, this should never match, causing it to always be emitted into the string
		JoinURLString = JoinURL.ToString(true);
	}

	GEngine->SetClientTravel(pWorld, *JoinURLString, TRAVEL_Absolute);

	return true;
}

void URH_GameInstanceSessionSubsystem::StartLeaveInstanceFlow(bool bAlreadyDisconnected, bool bCheckDesired, const FRH_GameInstanceSessionSyncBlock& Delegate)
{
	UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));

	// kick travel to default map
	const UGameInstance* pGameInstance = GetGameInstanceSubsystem()->GetGameInstance();
	check(pGameInstance != nullptr);	// if this is somehow nullptr, this object should not exist, and we are in a very broken state

	auto ActiveSession = GetActiveSession();
	if (ActiveSession != nullptr && IsLocallyHostedSession(ActiveSession))
	{
		// instance info updates are not really properly using optional flags, so get a default object and pass it
		FRHAPI_InstanceInfoUpdate InstanceInfo = ActiveSession->GetInstanceUpdateInfoDefaults();

		// host has left the world
		InstanceInfo.SetJoinStatus(ERHAPI_InstanceJoinableStatus::Closed);

		ActiveSession->UpdateInstanceInfo(InstanceInfo);
	}

	// since we need to catch cases where we disconnected from a session without using the normal leave flow, route other disconnects through here but prevent recursion
	if (!bAlreadyDisconnected)
	{
		GEngine->HandleDisconnect(pGameInstance->GetWorld(), pGameInstance->GetWorld()->GetNetDriver());
	}

	EmitLeaveInstanceEvent(ActiveSession);

	// clear out active session.
	if (ActiveSession != nullptr)
	{
		SetActiveSession(nullptr);
	}

	if (bCheckDesired && DesiredSession != nullptr)
	{
		StartJoinInstanceFlow(Delegate);
	}
	else
	{
		Delegate.ExecuteIfBound(true, DesiredSession, TEXT("Travelled to null or did not want to travel after leaving a session"), FRH_ErrorInfo());
	}
}

// quick analytics hooks
template<typename EventType>
void EmitEventToAllProvidersOnce(UGameInstance* pGameInstance, const EventType& Event)
{
	const auto pGameInstanceSubsystem = pGameInstance->GetSubsystem<URH_GameInstanceSubsystem>();
	TSharedPtr<IAnalyticsProvider> pGameInstanceProvider = nullptr;
	if (pGameInstanceSubsystem != nullptr)
	{
		pGameInstanceProvider = pGameInstanceSubsystem->GetAnalyticsProvider();
	}

	// emit to the shared provider if it exists
	if (pGameInstanceProvider.IsValid())
	{
		Event.EmitTo(pGameInstanceSubsystem->GetAnalyticsProvider());
	}

	// emit analytics update to all local players
	if (pGameInstance != nullptr)
	{
		const auto LocalPlayers = pGameInstance->GetLocalPlayers();
		for (auto LP : LocalPlayers)
		{
			auto pLPSubsystem = LP->GetSubsystem<URH_LocalPlayerSubsystem>();
			if (pLPSubsystem != nullptr && pLPSubsystem->GetAnalyticsProvider())
			{
				// do not re-emit to the game instance provider if its shared
				auto Provider = pLPSubsystem->GetAnalyticsProvider();
				if (Provider != pGameInstanceProvider)
				{
					Event.EmitTo(pLPSubsystem->GetAnalyticsProvider());
				}
			}
		}
	}
}

void URH_GameInstanceSessionSubsystem::EmitJoinInstanceStartedEvent(const URH_JoinedSession* Session) const
{
	UGameInstance* pGameInstance = GetGameInstanceSubsystem()->GetGameInstance();
	const auto* Instance = Session != nullptr ? Session->GetInstanceData() : nullptr;

	TOptional<FString> SessionId = Session != nullptr ? Session->GetSessionId() : TOptional<FString>();
	TOptional<FString> InstanceId = Session != nullptr && Session->GetInstanceData() != nullptr ? Session->GetInstanceData()->GetInstanceId() : TOptional<FString>();

	// if we have a session owner, use their bound instance id if it is set, as it is more accurate in case instance is swapped out
    auto SessionOwner = Session != nullptr ? Session->GetSessionOwner() : nullptr;
    InstanceId = SessionOwner != nullptr && SessionOwner->GetBoundInstanceId().IsSet() ? SessionOwner->GetBoundInstanceId() : InstanceId;
	
	{
		RHStandardEvents::FInstanceJoinStartEvent Event;
		
		Event.SessionId = SessionId;
		if (InstanceId.IsSet())
		{
			Event.InstanceId = InstanceId.GetValue();
		}

		if (Instance != nullptr)
		{
			// borrowed from IsReadyToJoinInstance() to minimally generate URLs
			auto pWorldContext = pGameInstance->GetWorldContext();

			if (IsLocallyHostedInstance(*Instance))
			{
				FURL hostURL;
				if (GenerateHostURL(Session, pWorldContext->LastURL, hostURL) && hostURL.Valid && hostURL.Map.Len() > 0)
				{
					Event.ConnectionString = hostURL.ToString(false);
				}
			}
			else
			{
				FURL JoinURL;
				if (GenerateJoinURL(Session, pWorldContext->LastURL, JoinURL))
				{
					Event.ConnectionString = JoinURL.ToString(false);
				}
			}
		}
		EmitEventToAllProvidersOnce(pGameInstance, Event);
	}

	
}

void URH_GameInstanceSessionSubsystem::EmitJoinInstanceCompletedEvent(const URH_JoinedSession* Session, bool bSuccess, const FString& Error) const
{
	UGameInstance* pGameInstance = GetGameInstanceSubsystem()->GetGameInstance();
	
	TOptional<FString> SessionId = Session != nullptr ? Session->GetSessionId() : TOptional<FString>();
	TOptional<FString> InstanceId = Session != nullptr && Session->GetInstanceData() != nullptr ? Session->GetInstanceData()->GetInstanceId() : TOptional<FString>();

	// if we have a session owner, use their bound instance id if it is set, as it is more accurate in case instance is swapped out
	auto SessionOwner = Session != nullptr ? Session->GetSessionOwner() : nullptr;
	InstanceId = SessionOwner != nullptr && SessionOwner->GetBoundInstanceId().IsSet() ? SessionOwner->GetBoundInstanceId() : InstanceId;
	TOptional<FGuid> PlayerUuid = SessionOwner != nullptr ? SessionOwner->GetPlayerUuid() : TOptional<FGuid>();
	
	{
		RHStandardEvents::FInstanceJoinCompleteEvent Event;
		Event.SessionId = SessionId;
		Event.InstanceId = InstanceId;
		Event.IsSuccess = bSuccess;
		Event.Reason = Error;

		EmitEventToAllProvidersOnce(pGameInstance, Event);
	}

	if (SessionId.IsSet())
	{
		FRHAPI_CreateAuditRequest Request;
		Request.SetSessionId(SessionId.GetValue());
		if (InstanceId.IsSet())
		{
			Request.SetInstanceId(InstanceId.GetValue());
		}
		if (PlayerUuid.IsSet() && PlayerUuid->IsValid())
		{
			Request.SetPlayerUuid(PlayerUuid.GetValue());
		}

		// make an event name that is recognizable and informative
		FString EventName = FString::Printf(TEXT("instance_join_%s"), bSuccess ? TEXT("success") : TEXT("failed"));
		if (!Error.IsEmpty())
		{
			EventName += TEXT(": ") + Error;
		}

		Request.SetEventName(EventName.Left(100)); // make sure it will fit in the field length on the API

		Session->EmitAuditEvent(Request);
	}
}

void URH_GameInstanceSessionSubsystem::EmitLeaveInstanceEvent(const URH_JoinedSession* Session, const FString& Reason) const
{
	UGameInstance* pGameInstance = GetGameInstanceSubsystem()->GetGameInstance();
	
	TOptional<FString> SessionId = Session != nullptr ? Session->GetSessionId() : TOptional<FString>();
	TOptional<FString> InstanceId = Session != nullptr && Session->GetInstanceData() != nullptr ? Session->GetInstanceData()->GetInstanceId() : TOptional<FString>();

	// if we have a session owner, use their bound instance id if it is set, as it is more accurate in case instance is swapped out
	auto SessionOwner = Session != nullptr ? Session->GetSessionOwner() : nullptr;
	InstanceId = SessionOwner != nullptr && SessionOwner->GetBoundInstanceId().IsSet() ? SessionOwner->GetBoundInstanceId() : InstanceId;
	TOptional<FGuid> PlayerUuid = SessionOwner != nullptr ? SessionOwner->GetPlayerUuid() : TOptional<FGuid>();
	
	{
		RHStandardEvents::FInstanceLeftEvent Event;
		Event.SessionId = SessionId;
		Event.InstanceId = InstanceId;
		Event.Reason = Reason;

		EmitEventToAllProvidersOnce(pGameInstance, Event);
	}

	if (SessionId.IsSet())
	{
		FRHAPI_CreateAuditRequest Request;
		Request.SetSessionId(SessionId.GetValue());
		if (InstanceId.IsSet())
		{
			Request.SetInstanceId(InstanceId.GetValue());
		}
		if (PlayerUuid.IsSet() && PlayerUuid->IsValid())
		{
			Request.SetPlayerUuid(PlayerUuid.GetValue());
		}

		// make an event name that is recognizable and informative
		FString EventName = FString::Printf(TEXT("instance_leave"));
		if (!Reason.IsEmpty())
		{
			EventName += TEXT(": ") + Reason;
		}

		Request.SetEventName(EventName.Left(100)); // make sure it will fit in the field length on the API

		Session->EmitAuditEvent(Request);
	}
}