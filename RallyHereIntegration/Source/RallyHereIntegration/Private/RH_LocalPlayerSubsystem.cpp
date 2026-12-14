// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_LocalPlayerSubsystem.h"
#include "Common/RH_Future.h"
#include "RH_PlayerInfoV2.h"
#include "RH_PlayerInventoryV2.h"
#include "RH_IntegrationSettings.h"
#include "RallyHereIntegrationModule.h"
#include "OnlineSubsystemUtils.h"
#include "RH_GameInstanceSubsystem.h"
#include "Engine/LocalPlayer.h"
#include "Engine/GameInstance.h"
#include "Misc/EngineVersion.h"
#include "Net/OnlineEngineInterface.h"
#include "Analytics.h"
#include "Interfaces/IAnalyticsProvider.h"

#include "RH_LocalPlayerLoginSubsystem.h"
#include "RH_LocalPlayerPresenceSubsystem.h"
#include "RH_LocalPlayerSessionSubsystem.h"
#include "RH_AdSubsystem.h"
#include "RH_FriendSubsystem.h"
#include "RH_FriendSubsystemV2.h" // Friends V2
#include "RH_ConfigSubsystem.h"
#include "RH_EntitlementSubsystem.h"
#include "RH_PurgeSubsystem.h"
#include "RH_PlayerNotifications.h"
#include "RH_Events.h"
// Notifications V2 streaming through the player directory
#include "RH_PlayerDirectory.h"

namespace
{
	/** The game instance's player directory (PlayerInfo V2), if enabled */
	URH_PlayerDirectory* FindPlayerDirectory(const ULocalPlayer* LocalPlayer)
	{
		const UGameInstance* GameInstance = LocalPlayer != nullptr ? LocalPlayer->GetGameInstance() : nullptr;
		const URH_GameInstanceSubsystem* GISubsystem = GameInstance != nullptr ? GameInstance->GetSubsystem<URH_GameInstanceSubsystem>() : nullptr;
		return GISubsystem != nullptr ? GISubsystem->GetPlayerDirectory() : nullptr;
	}
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice ConsoleFlushEvents(
	TEXT("rh.events.pflush"),
	TEXT("Flushes all player analytics providers in the current world"),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
		{
			if (World != nullptr)
			{
				auto* GameInstance = World->GetGameInstance();
				if (GameInstance != nullptr)
				{
					for (auto LP : GameInstance->GetLocalPlayers())
					{
						auto* Subsystem = LP->GetSubsystem<URH_LocalPlayerSubsystem>();
						if (Subsystem != nullptr)
						{
							auto AnalyticsProvider = Subsystem->GetAnalyticsProvider();
							if (AnalyticsProvider.IsValid())
							{
								AnalyticsProvider->FlushEvents();
							}
						}
					}
				}
			}
		}));


bool URH_LocalPlayerSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	TArray<UClass*> ChildClasses;
	GetDerivedClasses(GetClass(), ChildClasses, false);

	if (ChildClasses.Num() > 0)
	{
		UE_LOG(LogRallyHereIntegration, Display, TEXT("Found %i derived classes when attemping to create (%s), skipping creation"), ChildClasses.Num(), *GetClass()->GetName());
		return false;
	}

	return true;
}

void URH_LocalPlayerSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
    UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));

    AuthContext = MakeShared<RallyHereAPI::FAuthContext>(RH_APIs::GetAPIs().GetAuth());
	AuthContext->OnLoginComplete().AddUObject(this, &URH_LocalPlayerSubsystem::OnUserLoggedIn);
	AuthContext->OnLogout().AddUObject(this, &URH_LocalPlayerSubsystem::OnUserLoggedOut);
	AuthContext->OnLoginUserChanged().AddUObject(this, &URH_LocalPlayerSubsystem::OnUserChanged);
	AuthContext->SetRefreshTokenExpiredDelegate(RallyHereAPI::FAuthContextLoginRefreshTokenExpired::CreateUObject(this, &URH_LocalPlayerSubsystem::OnUserRefreshTokenExpired));

	const auto* Settings = GetDefault<URH_IntegrationSettings>();

    // Create Subsystems
	// Create all the subsystem objects first, so they can refer to each other during initialization
    LoginSubsystem = AddSubsystemPlugin<URH_LocalPlayerLoginSubsystem>(Settings->LocalPlayerLoginSubsystemClass);
	AdSubsystem = AddSubsystemPlugin<URH_AdSubsystem>(Settings->AdSubsystemClass);
	// V1 friends can be switched off; V2 friends are created alongside when switched on
	if (Settings->bFriendSubsystemEnabled)
	{
		FriendSubsystem = AddSubsystemPlugin<URH_FriendSubsystem>(Settings->FriendSubsystemClass);
	}
	else
	{
		UE_LOG(LogRallyHereIntegration, Log, TEXT("[%s] V1 FriendSubsystem is disabled (bFriendSubsystemEnabled=false)"), ANSI_TO_TCHAR(__FUNCTION__));
	}
	if (Settings->bFriendSubsystemV2Enabled)
	{
		FriendSubsystemV2 = AddSubsystemPlugin<URH_FriendSubsystemV2>(Settings->FriendSubsystemV2Class);
	}
	SessionSubsystem = AddSubsystemPlugin<URH_LocalPlayerSessionSubsystem>(Settings->LocalPlayerSessionSubsystemClass);
	PresenceSubsystem = AddSubsystemPlugin<URH_LocalPlayerPresenceSubsystem>(Settings->LocalPlayerPresenceSubsystemClass);
	PurgeSubsystem = AddSubsystemPlugin<URH_PurgeSubsystem>(Settings->PurgeSubsystemClass);
	EntitlementSubsystem = AddSubsystemPlugin<URH_EntitlementSubsystem>(Settings->EntitlementSubsystemClass);

	if (Settings->ShouldUseLocalPlayerSandboxing() && Settings->bPlayerInfoSubsystemEnabled) // no sandboxed V1 PlayerInfo when V1 PlayerInfo is off
	{
		SandboxedPlayerInfoSubsystem = AddSandboxedSubsystemPlugin<URH_PlayerInfoSubsystem>(Settings->PlayerInfoSubsystemClass);
	}

	// Initialize Subsystems
	for (auto Plugin : SubsystemPlugins)
	{
		Plugin->Initialize();
	}
	for (auto Plugin : SandboxedSubsystemPlugins)
	{
		Plugin->Initialize();
	}

	// get the default configured provider
	CreateAnalyticsProvider();

	if (AnalyticsProvider.IsValid())
	{
		AnalyticsStartTime = FDateTime::UtcNow();
		AnalyticsProvider->StartSession();

		// emit the auto correlation start event
		RHStandardEvents::FCorrelationStartEvent::AutoEmit(AnalyticsProvider, GetLocalPlayer()->GetGameInstance());

		// emit the auto client device event on the next frame (to allow for game viewport to be initialized)
		if (GetLocalPlayer()->GetWorld() != nullptr)
		{
			auto& TimerManager = GetLocalPlayer()->GetWorld()->GetTimerManager();

			TimerManager.SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this, [this]()
			{
				if (AnalyticsProvider.IsValid())
				{
					RHStandardEvents::FClientDeviceEvent::AutoEmit(AnalyticsProvider, GetLocalPlayer()->GetGameInstance());
				}
			}));
		}
	}

	// bind to config subsystem on game instance to listen for config updates
	auto pGameInstance = GetLocalPlayer()->GetGameInstance();
	if (pGameInstance != nullptr)
	{
		auto pGISubsystem = pGameInstance->GetSubsystem<URH_GameInstanceSubsystem>();
		if (pGISubsystem != nullptr && pGISubsystem->GetConfigSubsystem() != nullptr)
		{
			pGISubsystem->GetConfigSubsystem()->OnKVsUpdated.AddUObject(this, &URH_LocalPlayerSubsystem::OnConfigKVsUpdated);
		}
	}
}

void URH_LocalPlayerSubsystem::Deinitialize()
{
    UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));

	auto pGameInstance = GetLocalPlayer()->GetGameInstance();
	if (pGameInstance != nullptr)
	{
		auto pGISubsystem = pGameInstance->GetSubsystem<URH_GameInstanceSubsystem>();
		if (pGISubsystem != nullptr && pGISubsystem->GetConfigSubsystem() != nullptr)
		{
			pGISubsystem->GetConfigSubsystem()->OnKVsUpdated.RemoveAll(this);
		}
	}

	// Stop this player's V2 notification stream
	if (URH_PlayerDirectory* Directory = FindPlayerDirectory(GetLocalPlayer()))
	{
		Directory->StopNotificationStreaming(AuthContext);
	}
	
	if (AnalyticsProvider.IsValid())
	{
		// emit a correlation end event
		{
			RHStandardEvents::FCorrelationEndEvent CorrelationEndEvent;

			CorrelationEndEvent.Reason = TEXT("Shutdown");

			if (AnalyticsStartTime.IsSet())
			{
				CorrelationEndEvent.DurationSeconds = (FDateTime::UtcNow() - AnalyticsStartTime.GetValue()).GetTotalSeconds();
			}
			AnalyticsStartTime.Reset();

			CorrelationEndEvent.EmitTo(AnalyticsProvider);
		}

		AnalyticsProvider->EndSession();
	}

	// Deinitialize Subsystems
	for (auto Plugin : SandboxedSubsystemPlugins)
	{
		if (Plugin != nullptr)
		{
			Plugin->Deinitialize();
		}
	}
	SandboxedSubsystemPlugins.Reset();
	for (auto Plugin : SubsystemPlugins)
	{
		if (Plugin != nullptr)
		{
			Plugin->Deinitialize();
		}
	}
	SubsystemPlugins.Reset();

	// Abandon references so that the subsystems can be GC'd
	LoginSubsystem = nullptr;
	AdSubsystem = nullptr;
	FriendSubsystem = nullptr;
	FriendSubsystemV2 = nullptr; // release V2 friends with the others
	SessionSubsystem = nullptr;
	PresenceSubsystem = nullptr;
	PurgeSubsystem = nullptr;
	EntitlementSubsystem = nullptr;

	if (AuthContext.IsValid())
	{
		AuthContext->OnLoginUserChanged().RemoveAll(this);
	}
    AuthContext.Reset();
}

void URH_LocalPlayerSubsystem::OnConfigKVsUpdated(URH_ConfigSubsystem* pConfig)
{
	if (IsLoggedIn() && LastLoginTime.IsSet() && LastLoginTime.GetValue() < pConfig->GetKickBeforeHint())
	{
		if (GetLoginSubsystem() != nullptr)
		{
			UE_LOG(LogRallyHereIntegration, Warning, TEXT("Kicked due to KickBeforeHint from config (%s < %s)"), *LastLoginTime.GetValue().ToIso8601(), *pConfig->GetKickBeforeHint().ToIso8601());
			GetLoginSubsystem()->Logout();
		}
	}
}

bool URH_LocalPlayerSubsystem::IsLoggedIn() const
{
	return AuthContext.IsValid() && AuthContext->IsLoggedIn();
}

void URH_LocalPlayerSubsystem::OnUserLoggedIn(bool bSuccess)
{
	LastLoginTime = FDateTime::UtcNow();
	
	// handle initial push of successful login to game instance here, as many things bind to OnUserChanged and we are not assured to be first in the order
	auto pGameInstance = GetLocalPlayer()->GetGameInstance();
	if (pGameInstance != nullptr)
	{
		auto pGISubsystem = pGameInstance->GetSubsystem<URH_GameInstanceSubsystem>();
		if (pGISubsystem != nullptr)
		{
			if (bSuccess)
			{
				// if we are now logged in, update game instance to use our auth context
				pGISubsystem->SetAuthContext(GetAuthContext());

				// if we have an analytics provider and game instance does not have one, set it as the auth provider
				if (GetAnalyticsProvider().IsValid() && !pGISubsystem->GetAnalyticsProvider().IsValid())
				{
					pGISubsystem->SetAnalyticsProvider(GetAnalyticsProvider());
				}

				// update the last login time to the server time, if we have it
				if (pGISubsystem->GetConfigSubsystem() != nullptr)
				{
					FDateTime ServerTimeNow;
					if (pGISubsystem->GetConfigSubsystem()->GetServerTime(ServerTimeNow))
					{
						LastLoginTime = ServerTimeNow;
					}
				}
			}
			else
			{
				// if we are no longer logged in, see if there is someone logged in to use for the game instance level auth context
				if (pGISubsystem->GetAuthContext() == GetAuthContext())
				{
					pGISubsystem->SetAuthContext(nullptr);
					for (const auto* Player : pGameInstance->GetLocalPlayers())
					{
						auto* pPlayerSubsystem = Player->GetSubsystem<URH_LocalPlayerSubsystem>();
						if (pPlayerSubsystem != nullptr && pPlayerSubsystem->IsLoggedIn())
						{
							pGISubsystem->SetAuthContext(pPlayerSubsystem->GetAuthContext());
							break;
						}
					}
				}

				// if we are no longer logged in, see if there is someone logged in to use for the game instance level analytics provider
				if (pGISubsystem->GetAnalyticsProvider() == GetAnalyticsProvider())
				{
					pGISubsystem->SetAnalyticsProvider(nullptr);
					for (const auto* Player : pGameInstance->GetLocalPlayers())
					{
						auto* pPlayerSubsystem = Player->GetSubsystem<URH_LocalPlayerSubsystem>();
						if (pPlayerSubsystem != nullptr && pPlayerSubsystem->GetAnalyticsProvider().IsValid())
						{
							pGISubsystem->SetAnalyticsProvider(pPlayerSubsystem->GetAnalyticsProvider());
							break;
						}
					}
				}
			}
		}
	}

	if (!bSuccess)
	{
		OnLoginOrTokenRefreshFailed.Broadcast();
		BLUEPRINT_OnLoginOrTokenRefreshFailed.Broadcast();
	}

}

void URH_LocalPlayerSubsystem::OnUserLoggedOut(bool bRefreshTokenExpired)
{
	LastLoginTime.Reset();
	
	// trigger login as failure, to push logout to game instance
	OnUserLoggedIn(false);

	// trigger use change, to handle user delta response
	OnUserChanged();
}

void URH_LocalPlayerSubsystem::OnUserChanged()
{
	const auto Settings = GetDefault<URH_IntegrationSettings>();

	// Stop the V2 notification stream of the previous user of these credentials
	URH_PlayerDirectory* Directory = FindPlayerDirectory(GetLocalPlayer());
	if (Directory != nullptr)
	{
		Directory->StopNotificationStreaming(AuthContext);
	}

	FGuid OldUuid;
	URH_PlayerInfo* OldPlayerInfo = PlayerInfoCache.Get();
	// clear notification watch on last player info
	if (PlayerInfoCache.IsValid())
	{
		OldUuid = PlayerInfoCache->GetRHPlayerUuid();
		if (PlayerInfoCache->GetPlayerNotifications() != nullptr)
		{
			// stop streaming and clear out history as we may not be able to conveniently resume from here
			PlayerInfoCache->StopStreamingNotifications(true);
			PlayerInfoCache.Reset();
		}
	}

	for (auto Plugin : SubsystemPlugins)
	{
		Plugin->OnUserChanged();
		Plugin->OnUserChanged(OldUuid, OldPlayerInfo);
	}

	if (AnalyticsProvider.IsValid())
	{
		auto PlayerUuid = GetPlayerUuid();
		AnalyticsProvider->SetUserID(PlayerUuid.IsValid() ? PlayerUuid.ToString(EGuidFormats::DigitsWithHyphensLower) : TEXT(""));
	}

	// Entitlement auto-processing moved out of the PlayerInfo branch so it also runs with V1 PlayerInfo off
	auto AutoProcessPlatformEntitlements = FSimpleDelegate::CreateWeakLambda(this, [this]()
			{
				// if auto processing is enabled, process platform entitlements
				auto Settings = GetDefault<URH_IntegrationSettings>();
				if (Settings->bAutoProcessPlatformEntitlementsOnLogin)
				{
					// process platform entitlements
					auto pEntitlementSubsystem = GetEntitlementSubsystem();
					if (pEntitlementSubsystem != nullptr)
					{
						auto EntitlementDelegate = FRH_ProcessEntitlementCompletedDelegate::CreateWeakLambda(this, [this](bool bSuccess, FRHAPI_PlatformEntitlementProcessResult Result)
							{
								if (bSuccess)
								{
									OnAutoEntitlementsProcessed.Broadcast(true);
									UE_LOG(LogRallyHereIntegration, Verbose, TEXT("Auto platform entitlements processed successfully"));
								}
								else
								{
									OnAutoEntitlementsProcessed.Broadcast(false);
									UE_LOG(LogRallyHereIntegration, Warning, TEXT("Failed to auto process platform entitlements"));
								}
							});
						pEntitlementSubsystem->SubmitEntitlementsForLoggedInOSS(EntitlementDelegate);
					}
				}
			});

	PlayerInfoCache = GetLocalPlayerInfo();
	if (PlayerInfoCache.IsValid())
	{
		if (PlayerInfoCache->GetPlayerNotifications() != nullptr)
		{
			// start streaming notifications for this player
			PlayerInfoCache->StartStreamingNotifications();
		}

		if (PlayerInfoCache->GetPlayerInventory() != nullptr && Settings->bAutoCreateInventorySessionOnLogin)
		{
			// start an inventory session so that inventory queries will work as expected for session based inventory grants

			// create a delegate that calls the multicast delegate when the inventory session is created
			auto InventoryDelegate = FRH_OnInventorySessionUpdateDelegateBlock::FDelegate::CreateWeakLambda(this, [this, AutoProcessPlatformEntitlements](bool bSuccess, const FRH_ErrorInfo& ErrorInfo)
				{
					if (bSuccess)
					{
						UE_LOG(LogRallyHereIntegration, Verbose, TEXT("Inventory session created successfully"));

						OnAutoInventorySessionCreated.Broadcast(true);

						AutoProcessPlatformEntitlements.Execute();
					}
					else
					{
						UE_LOG(LogRallyHereIntegration, Warning, TEXT("Failed to create inventory session"));
						OnAutoInventorySessionCreated.Broadcast(false);

						AutoProcessPlatformEntitlements.Execute();
					}
				});

			const auto PlatformId = GetPlayerPlatformId();
			if (PlatformId.IsValid())
			{
				TOptional<ERHAPI_InventoryPlatform> InventoryPlatformOptional;
				ERHAPI_InventoryPlatform InventoryPlatform;
				if (!EnumFromString(EnumToString(PlatformId.PlatformType), InventoryPlatform))
				{
					// if we don't have a valid inventory platform, we can't create an inventory session
					UE_LOG(LogRallyHereIntegration, Warning, TEXT("Failed to get inventory platform for player"));
				}
				else
				{
					InventoryPlatformOptional = InventoryPlatform;
				}
				PlayerInfoCache->GetPlayerInventory()->CreateInventorySession(InventoryPlatformOptional, InventoryDelegate);
			}
		}
		else
		{
			AutoProcessPlatformEntitlements.Execute();
		}
	}
	// With V1 PlayerInfo off the inventory session is created through Inventory V2 (notifications stream through the directory below); then entitlements are processed
	else if (!Settings->bPlayerInfoSubsystemEnabled && GetPlayerUuid().IsValid())
	{
		URH_PlayerInfoV2* Player = Directory != nullptr ? Directory->GetOrCreatePlayer(GetPlayerUuid()) : nullptr;
		URH_PlayerInventoryV2* InventoryV2 = Player != nullptr ? Player->GetOrCreateInventory() : nullptr;
		const auto PlatformId = GetPlayerPlatformId();
		if (InventoryV2 != nullptr && Settings->bAutoCreateInventorySessionOnLogin && PlatformId.IsValid())
		{
			TOptional<ERHAPI_InventoryPlatform> InventoryPlatformOptional;
			ERHAPI_InventoryPlatform InventoryPlatform;
			if (EnumFromString(EnumToString(PlatformId.PlatformType), InventoryPlatform))
			{
				InventoryPlatformOptional = InventoryPlatform;
			}
			else
			{
				UE_LOG(LogRallyHereIntegration, Warning, TEXT("Failed to get inventory platform for player"));
			}

			RH::Then(InventoryV2->CreateInventorySessionAsync(InventoryPlatformOptional), this, [this, AutoProcessPlatformEntitlements](bool bSuccess)
				{
					if (bSuccess)
					{
						UE_LOG(LogRallyHereIntegration, Verbose, TEXT("Inventory session created successfully (Inventory V2)"));
					}
					else
					{
						UE_LOG(LogRallyHereIntegration, Warning, TEXT("Failed to create inventory session (Inventory V2)"));
					}
					OnAutoInventorySessionCreated.Broadcast(bSuccess);
					AutoProcessPlatformEntitlements.Execute();
				});
		}
		else
		{
			AutoProcessPlatformEntitlements.Execute();
		}
	}

	// Stream V2 notifications for the logged-in player (relaying V1's stream when V1 streams too)
	if (Directory != nullptr && GetPlayerUuid().IsValid() && AuthContext.IsValid() && AuthContext->IsLoggedIn())
	{
		URH_PlayerNotifications* V1Notifications = PlayerInfoCache.IsValid() ? PlayerInfoCache->GetPlayerNotifications() : nullptr;
		Directory->StartNotificationStreaming(GetPlayerUuid(), AuthContext, V1Notifications);
	}
}

void URH_LocalPlayerSubsystem::OnUserRefreshTokenExpired(FSimpleDelegate CompletionDelegate)
{
	// attempt an autologin
	if (LoginSubsystem != nullptr)
	{
		LoginSubsystem->ResubmitLastSuccessfulLogin(FRH_OnLoginComplete::CreateWeakLambda(this, [this, CompletionDelegate](const FRH_LoginResult&) {
			// login has completed, either login was successful (in which case auth context is already updated), or it failed, in which case auth context needs to know to logout
			CompletionDelegate.ExecuteIfBound();
		}));
	}
	else
	{
		CompletionDelegate.ExecuteIfBound();
	}
}

FGuid URH_LocalPlayerSubsystem::GetPlayerUuid() const
{
	if (AuthContext.IsValid() && AuthContext->IsLoggedIn())
	{
		auto LoginResult = AuthContext->GetLoginResult();
		if (LoginResult.IsSet())
		{
			return LoginResult->GetActivePlayerUuid(FGuid());
		}
	}

	return FGuid();
}

TOptional<ERHAPI_Platform> URH_LocalPlayerSubsystem::GetLoggedInPlatform() const
{
	if (IsLoggedIn() && AuthContext->GetLoginResult().IsSet())
	{
		return AuthContext->GetLoginResult()->GetPlatform();
	}
	return TOptional<ERHAPI_Platform>();
}


FUniqueNetIdWrapper URH_LocalPlayerSubsystem::GetOSSUniqueId() const
{
#if RH_FROM_ENGINE_VERSION(5,0)
	return GetLocalPlayer()->GetUniqueNetIdForPlatformUser();
#else
	return GetLocalPlayer()->GetUniqueNetIdFromCachedControllerId();
#endif
}

#if RH_FROM_ENGINE_VERSION(5,0)
FPlatformUserId URH_LocalPlayerSubsystem::GetPlatformUserId() const
{
	return GetLocalPlayer()->GetPlatformUserId();
}
#else
int32 URH_LocalPlayerSubsystem::GetPlatformUserId() const
{
	return GetLocalPlayer()->GetControllerId();
}
#endif

TSharedPtr<class IAnalyticsProvider> URH_LocalPlayerSubsystem::CreateAnalyticsProvider()
{
	if (!AnalyticsProvider.IsValid())
	{
		AnalyticsProvider = RHStandardEvents::AutoCreateAnalyticsProvider();
	}

	return AnalyticsProvider;
}

URH_PlayerInfoSubsystem* URH_LocalPlayerSubsystem::GetPlayerInfoSubsystem() const
{
	if (SandboxedPlayerInfoSubsystem != nullptr)
	{
		return SandboxedPlayerInfoSubsystem;
	}

	auto pGameInstance = GetLocalPlayer()->GetGameInstance();
	if (pGameInstance == nullptr)
	{
		return nullptr;
	}

	auto pGISubsystem = pGameInstance->GetSubsystem<URH_GameInstanceSubsystem>();
	if (pGISubsystem == nullptr)
	{
		return nullptr;
	}

	return pGISubsystem->GetPlayerInfoSubsystem();
}

URH_PlayerInfo* URH_LocalPlayerSubsystem::GetLocalPlayerInfo() const
{
	auto pRH_PlayerInfoSubsystem = GetPlayerInfoSubsystem();
	if (pRH_PlayerInfoSubsystem == nullptr)
	{
		return nullptr;
	}

	auto LocalPlayerInfo = pRH_PlayerInfoSubsystem->GetOrCreatePlayerInfo(GetPlayerUuid());

#if PLATFORM_WINGDK || PLATFORM_XSX
	if (LocalPlayerInfo != nullptr)
	{
		auto PlayerPlatformId = GetPlayerPlatformId();
		if (PlayerPlatformId.IsValid())
		{
			if (URH_PlayerPlatformInfo* PlayerPlatformInfo = pRH_PlayerInfoSubsystem->GetOrCreatePlayerPlatformInfo(PlayerPlatformId))
			{
				if (const UWorld* World = GWorld)
				{
					const auto Identity = Online::GetIdentityInterface(World);
					if (const ULocalPlayer* LocalPlayer = World->GetFirstLocalPlayerFromController())
					{
						const auto PlayerId = LocalPlayer->GetPreferredUniqueNetId();
						if (Identity.IsValid() && PlayerId.IsValid())
						{
							PlayerPlatformInfo->DisplayName = Identity->GetPlayerNickname(*PlayerId);
							LocalPlayerInfo->AddLinkedPlatformId(PlayerPlatformId);
						}
					}
				}
			}
		}
	}
#endif
	
	return LocalPlayerInfo;
}

FRH_PlayerPlatformId URH_LocalPlayerSubsystem::GetPlayerPlatformId() const
{
	// #RHTODO: Consider making this use the PlayerInfo for the local player instead,
	//          though we will need to make sure the platform id is setup upon login.
	if (IsLoggedIn() && AuthContext->GetLoginResult().IsSet())
	{
		FRH_PlayerPlatformId PlayerPlatformId;

		PlayerPlatformId.UserId = AuthContext->GetLoginResult()->GetPortalUserId();
		PlayerPlatformId.PlatformType = AuthContext->GetLoginResult()->GetPlatform();
		return PlayerPlatformId;
	}

	return FRH_PlayerPlatformId();
}

IOnlineSubsystem* URH_LocalPlayerSubsystem::GetOSS(const FName& SubsystemName) const
{
	ULocalPlayer* LocalPlayer = GetLocalPlayer();
	UWorld* World = IsValid(LocalPlayer) ? LocalPlayer->GetWorld() : nullptr;

	if (IsValid(World))
	{
		const IOnlineSubsystemUtils* OnlineUtils = Online::GetUtils();
		if (!SubsystemName.IsNone() && OnlineUtils)
		{
			const FName Name = OnlineUtils->GetOnlineIdentifier(World, SubsystemName);
			if (Name != NAME_None)
			{
				if (IOnlineSubsystem* FoundOSS = IOnlineSubsystem::Get(Name))
				{
					return FoundOSS;
				}
			}
		}

		if (IOnlineSubsystem* DefaultOSS = IOnlineSubsystem::Get(NAME_None))
		{
			// For PiE, we need to get at the specific instance of the subsystem for this particular player

			if (OnlineUtils)
			{
				const FName Name = OnlineUtils->GetOnlineIdentifier(World, DefaultOSS->GetSubsystemName());
				if (Name != DefaultOSS->GetInstanceName())
				{
					if (IOnlineSubsystem* FoundOSS = IOnlineSubsystem::Get(Name))
					{
						return FoundOSS;
					}
				}
			}

			return DefaultOSS;
		}
	}

    return nullptr;
}

URH_PlayerNotifications* URH_LocalPlayerSubsystem::GetPlayerNotifications() const
{
	auto* LocalPlayerInfo = GetLocalPlayerInfo();
	if (LocalPlayerInfo != nullptr)
	{
		return LocalPlayerInfo->GetPlayerNotifications();
	}
	return nullptr;
}

void URH_LocalPlayerSubsystem::CustomEndpoint(const FRH_CustomEndpointRequestWrapper& RequestWrapper, const RallyHereAPI::FDelegate_CustomEndpointSend& Delegate)
{
	UE_LOG(LogRallyHereIntegration, VeryVerbose, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));

	typedef RallyHereAPI::Traits_CustomEndpointSend BaseType;

	BaseType::Request Request;
	Request.AuthContext = GetAuthContext();
	Request.EndpointId = RequestWrapper.EndpointId;
	if (RequestWrapper.ContentType.Len() > 0)
	{
		Request.ContentType = RequestWrapper.ContentType;
	}
	if (RequestWrapper.Body.GetValue().IsValid())
	{
		Request.Body = RequestWrapper.Body;
	}

	BaseType::DoCall(RH_APIs::GetAPIs().GetCustom(), Request, Delegate, RequestWrapper.Priority);

}

void URH_LocalPlayerSubsystem::CustomEndpoint(const FRH_CustomEndpointRequestWrapper& Request, const FRH_CustomEndpointDelegateBlock& Delegate)
{
	auto InternalDelegate = RallyHereAPI::FDelegate_CustomEndpointSend::CreateLambda([Delegate](const RallyHereAPI::FResponse_CustomEndpointSend& Resp)
		{
			FRH_CustomEndpointResponseWrapper ResponseWrapper(Resp);
			Delegate.ExecuteIfBound(Resp.IsSuccessful(), ResponseWrapper, FRH_ErrorInfo(Resp));
		});
	CustomEndpoint(Request, InternalDelegate);
}