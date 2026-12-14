// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_PlayerDirectory.h"
#include "RH_PlayerInfoV2.h"
#include "RH_PlayerDataFetchers.h"
#include "RH_PlayerInventoryV2.h"
#include "RH_PlayerNotificationsV2.h"
#include "RH_PlayerNotifications.h"
#include "RH_GameInstanceSubsystem.h"
#include "RH_IntegrationSettings.h"
#include "RallyHereIntegrationModule.h"
#include "RallyHereAPIAuthContext.h"
#include "Common/RH_Future.h"
#include "Common/RH_Logging.h"
#include "UsersAPI.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"

FString RH_PlayerData::KindsToString(ERH_PlayerDataKinds Kinds)
{
	FString Out;
	const UEnum* Enum = StaticEnum<ERH_PlayerDataKinds>();
	ForEachKind(Kinds, [&Out, Enum](ERH_PlayerDataKinds Kind)
	{
		if (!Out.IsEmpty())
		{
			Out += TEXT("|");
		}
		Out += Enum != nullptr ? Enum->GetNameStringByValue(static_cast<int64>(Kind)) : FString::Printf(TEXT("0x%x"), static_cast<uint32>(Kind));
	});
	return Out.IsEmpty() ? FString(TEXT("None")) : Out;
}

FGuid RH_PlayerData::GetViewerUuid(const TSharedPtr<RallyHereAPI::FAuthContext>& AuthContext)
{
	if (AuthContext.IsValid() && AuthContext->IsLoggedIn() && AuthContext->GetLoginResult().IsSet())
	{
		return AuthContext->GetLoginResult().GetValue().GetActivePlayerUuid();
	}
	return FGuid();
}

URH_PlayerDirectory::URH_PlayerDirectory(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, PresencePollIntervalSeconds(30.0f)
	, LinkedPlatformsPollIntervalSeconds(300.0f)
	, PresenceMaxConcurrentRequests(8)
	, LinkedPlatformsMaxConcurrentRequests(8)
	, InventoryPollIntervalSeconds(0.0f)
	, InventoryOrdersPollIntervalSeconds(30.0f)
	, PendingOrderPollIntervalSeconds(2.0f)
	, PendingOrderTimeoutSeconds(120.0f)
	, SessionsPollIntervalSeconds(60.0f)
	, RecentlyPlayedPollIntervalSeconds(600.0f)
	, DeserterPollIntervalSeconds(120.0f)
	, RankingsPollIntervalSeconds(300.0f)
	, SettingsPollIntervalSeconds(0.0f)
	, MatchesPollIntervalSeconds(600.0f)
	, ReportsPollIntervalSeconds(0.0f)
	, SessionsMaxConcurrentRequests(4)
	, RecentlyPlayedMaxConcurrentRequests(4)
	, DeserterMaxConcurrentRequests(4)
	, RankingsMaxConcurrentRequests(4)
	, SettingsMaxConcurrentRequests(4)
	, MatchesMaxConcurrentRequests(2)
	, ReportsMaxConcurrentRequests(2)
	, ReportsPageSize(0)
	, DefaultMaxConcurrentRequests(4)
	, SchedulerIntervalSeconds(1.0f)
{
}

void URH_PlayerDirectory::Initialize()
{
	Super::Initialize();

	ResolvedPlayerInfoClass = URH_PlayerInfoV2::StaticClass();
	if (PlayerInfoClass.IsValid())
	{
		if (UClass* Loaded = PlayerInfoClass.TryLoadClass<URH_PlayerInfoV2>())
		{
			ResolvedPlayerInfoClass = Loaded;
		}
		else
		{
			UE_LOG(LogRallyHereIntegration, Warning, TEXT("[%s] PlayerInfoClass %s could not be loaded; using URH_PlayerInfoV2"), ANSI_TO_TCHAR(__FUNCTION__), *PlayerInfoClass.ToString());
		}
	}

	CreateFetchers();
}

void URH_PlayerDirectory::Deinitialize()
{
	if (SchedulerTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(SchedulerTickerHandle);
		SchedulerTickerHandle.Reset();
	}
	if (NotifyTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(NotifyTickerHandle);
		NotifyTickerHandle.Reset();
	}

	Watches.Empty();
	PendingNotify.Empty();

	for (const TPair<FGuid, TObjectPtr<URH_PlayerInfoV2>>& Pair : Players)
	{
		if (Pair.Value != nullptr && Pair.Value->GetNotifications() != nullptr)
		{
			Pair.Value->GetNotifications()->StopStreaming(true);
		}
	}
	PlayerAuthContexts.Empty();

	// fail what is still pending; continuations run now, while the directory is still valid
	TArray<TSharedRef<FRH_PlayerDataFetcher>> OldFetchers = MoveTemp(Fetchers);
	Fetchers.Reset();
	for (const TSharedRef<FRH_PlayerDataFetcher>& Fetcher : OldFetchers)
	{
		Fetcher->Shutdown();
	}

	Super::Deinitialize();
}

void URH_PlayerDirectory::CreateFetchers()
{
	AddFetcher(MakeShared<FRH_PlayerPresenceFetcher>(this));
	AddFetcher(MakeShared<FRH_PlayerLinkedPlatformsFetcher>(this));
	AddFetcher(MakeShared<FRH_PlayerInventoryFetcher>(this));
	AddFetcher(MakeShared<FRH_PlayerSessionsFetcher>(this));
	AddFetcher(MakeShared<FRH_PlayerRecentlyPlayedFetcher>(this));
	AddFetcher(MakeShared<FRH_PlayerDeserterFetcher>(this));
	AddFetcher(MakeShared<FRH_PlayerRankingsFetcher>(this));
	AddFetcher(MakeShared<FRH_PlayerSettingsFetcher>(this));
	AddFetcher(MakeShared<FRH_PlayerMatchesFetcher>(this));
	AddFetcher(MakeShared<FRH_PlayerReportsFetcher>(this));
	// Notifications are not fetched: they stream (StartNotificationStreaming). Requests for them fail with "not implemented".
}

void URH_PlayerDirectory::AddFetcher(const TSharedRef<FRH_PlayerDataFetcher>& Fetcher)
{
	const ERH_PlayerDataKinds StateKind = Fetcher->GetStateKind();
	Fetchers.RemoveAll([StateKind](const TSharedRef<FRH_PlayerDataFetcher>& Existing)
	{
		return Existing->GetStateKind() == StateKind;
	});
	Fetchers.Add(Fetcher);
}

TSharedPtr<FRH_PlayerDataFetcher> URH_PlayerDirectory::FindFetcher(ERH_PlayerDataKinds Kind) const
{
	const ERH_PlayerDataKinds First = RH_PlayerData::FirstKind(Kind);
	for (const TSharedRef<FRH_PlayerDataFetcher>& Fetcher : Fetchers)
	{
		if (EnumHasAnyFlags(Fetcher->GetServedKinds(), First))
		{
			return Fetcher;
		}
	}
	return nullptr;
}

FAuthContextPtr URH_PlayerDirectory::ResolveAuthContext(const FRH_PlayerRequestOptions& Options) const
{
	return Options.AuthContext.IsValid() ? Options.AuthContext : GetAuthContext();
}

FAuthContextPtr URH_PlayerDirectory::ResolveAuthContextForPlayer(const FGuid& PlayerUuid, const FRH_PlayerRequestOptions& Options) const
{
	if (Options.AuthContext.IsValid())
	{
		return Options.AuthContext;
	}
	if (const TWeakPtr<RallyHereAPI::FAuthContext>* Registered = PlayerAuthContexts.Find(PlayerUuid))
	{
		const FAuthContextPtr Pinned = Registered->Pin();
		if (Pinned.IsValid() && Pinned->IsLoggedIn())
		{
			return Pinned;
		}
	}
	return GetAuthContext();
}

void URH_PlayerDirectory::SetPlayerAuthContext(const FGuid& PlayerUuid, const FAuthContextPtr& InAuthContext)
{
	if (!PlayerUuid.IsValid())
	{
		return;
	}
	if (InAuthContext.IsValid())
	{
		PlayerAuthContexts.Add(PlayerUuid, InAuthContext);
	}
	else
	{
		PlayerAuthContexts.Remove(PlayerUuid);
	}
}

float URH_PlayerDirectory::GetPollInterval(ERH_PlayerDataKinds Kind) const
{
	switch (RH_PlayerData::FirstKind(Kind))
	{
	case ERH_PlayerDataKinds::Presence:
		return PresencePollIntervalSeconds;
	case ERH_PlayerDataKinds::LinkedPlatforms:
	case ERH_PlayerDataKinds::DisplayName:
		return LinkedPlatformsPollIntervalSeconds;
	case ERH_PlayerDataKinds::Inventory:
		return InventoryPollIntervalSeconds;
	case ERH_PlayerDataKinds::Sessions:
		return SessionsPollIntervalSeconds;
	case ERH_PlayerDataKinds::RecentlyPlayed:
		return RecentlyPlayedPollIntervalSeconds;
	case ERH_PlayerDataKinds::Deserter:
		return DeserterPollIntervalSeconds;
	case ERH_PlayerDataKinds::Rankings:
		return RankingsPollIntervalSeconds;
	case ERH_PlayerDataKinds::Settings:
		return SettingsPollIntervalSeconds;
	case ERH_PlayerDataKinds::Matches:
		return MatchesPollIntervalSeconds;
	case ERH_PlayerDataKinds::Reports:
		return ReportsPollIntervalSeconds;
	default:
		return 0.0f;
	}
}

int32 URH_PlayerDirectory::GetMaxConcurrentRequests(ERH_PlayerDataKinds Kind) const
{
	switch (RH_PlayerData::FirstKind(Kind))
	{
	case ERH_PlayerDataKinds::Presence:
		return PresenceMaxConcurrentRequests;
	case ERH_PlayerDataKinds::LinkedPlatforms:
	case ERH_PlayerDataKinds::DisplayName:
		return LinkedPlatformsMaxConcurrentRequests;
	case ERH_PlayerDataKinds::Sessions:
		return SessionsMaxConcurrentRequests;
	case ERH_PlayerDataKinds::RecentlyPlayed:
		return RecentlyPlayedMaxConcurrentRequests;
	case ERH_PlayerDataKinds::Deserter:
		return DeserterMaxConcurrentRequests;
	case ERH_PlayerDataKinds::Rankings:
		return RankingsMaxConcurrentRequests;
	case ERH_PlayerDataKinds::Settings:
		return SettingsMaxConcurrentRequests;
	case ERH_PlayerDataKinds::Matches:
		return MatchesMaxConcurrentRequests;
	case ERH_PlayerDataKinds::Reports:
		return ReportsMaxConcurrentRequests;
	default:
		return DefaultMaxConcurrentRequests;
	}
}

// Players

URH_PlayerInfoV2* URH_PlayerDirectory::GetOrCreatePlayer(const FGuid& PlayerUuid)
{
	if (!PlayerUuid.IsValid())
	{
		return nullptr;
	}

	if (TObjectPtr<URH_PlayerInfoV2>* Existing = Players.Find(PlayerUuid))
	{
		return *Existing;
	}

	UClass* Class = ResolvedPlayerInfoClass != nullptr ? ResolvedPlayerInfoClass.Get() : URH_PlayerInfoV2::StaticClass();
	URH_PlayerInfoV2* Player = NewObject<URH_PlayerInfoV2>(this, Class);
	Player->InitializeForPlayer(PlayerUuid);
	Players.Add(PlayerUuid, Player);
	return Player;
}

URH_PlayerInfoV2* URH_PlayerDirectory::FindPlayer(const FGuid& PlayerUuid) const
{
	const TObjectPtr<URH_PlayerInfoV2>* Existing = Players.Find(PlayerUuid);
	return Existing != nullptr ? Existing->Get() : nullptr;
}

URH_PlayerInfoV2* URH_PlayerDirectory::FindPlayerByPlatformId(const FRH_PlayerPlatformId& PlatformId) const
{
	const FGuid* PlayerUuid = PlatformIdToPlayer.Find(PlatformId);
	return PlayerUuid != nullptr ? FindPlayer(*PlayerUuid) : nullptr;
}

void URH_PlayerDirectory::AddPlatformLink(const FRH_PlayerPlatformId& PlatformId, const FGuid& PlayerUuid)
{
	if (PlatformId.IsValid() && PlayerUuid.IsValid())
	{
		PlatformIdToPlayer.Add(PlatformId, PlayerUuid);
	}
}

// Requests

TFuture<FRH_PlayerRequestResult> URH_PlayerDirectory::RequestAsync(const TArray<FGuid>& PlayerUuids, ERH_PlayerDataKinds Kinds, const FRH_PlayerRequestOptions& Options)
{
	Kinds &= ERH_PlayerDataKinds::All;

	FRH_PlayerRequestResult Immediate;
	TArray<TFuture<FRH_PlayerFetchResult>> Fetches;

	for (const FGuid& PlayerUuid : PlayerUuids)
	{
		if (Immediate.Players.Contains(PlayerUuid))
		{
			continue;
		}
		Immediate.Players.Add(PlayerUuid);

		if (Kinds == ERH_PlayerDataKinds::None)
		{
			continue;
		}

		URH_PlayerInfoV2* Player = GetOrCreatePlayer(PlayerUuid);
		if (Player == nullptr)
		{
			Immediate.Failures.Add(FRH_PlayerFetchResult::MakeFailure(PlayerUuid, Kinds, TEXT("Invalid player id")));
			continue;
		}

		// per player: a local player's own credentials when registered
		const FAuthContextPtr AuthContext = ResolveAuthContextForPlayer(PlayerUuid, Options);
		ERH_PlayerDataKinds Remaining = Kinds;
		for (const TSharedRef<FRH_PlayerDataFetcher>& Fetcher : Fetchers)
		{
			const ERH_PlayerDataKinds Served = Remaining & Fetcher->GetServedKinds();
			if (Served == ERH_PlayerDataKinds::None)
			{
				continue;
			}
			Remaining &= ~Served;
			Fetches.Add(Fetcher->Request(Player, Served, Options, AuthContext));
		}

		if (Remaining != ERH_PlayerDataKinds::None)
		{
			Immediate.Failures.Add(FRH_PlayerFetchResult::MakeFailure(PlayerUuid, Remaining,
				FString::Printf(TEXT("Not implemented: %s"), *RH_PlayerData::KindsToString(Remaining))));
		}
	}

	return RH::WhenAll(MoveTemp(Fetches)).Then([Immediate](TFuture<TArray<FRH_PlayerFetchResult>> Completed)
	{
		FRH_PlayerRequestResult Result = Immediate;
		for (const FRH_PlayerFetchResult& Fetch : Completed.Consume())
		{
			if (!Fetch.bSuccess)
			{
				Result.Failures.Add(Fetch);
			}
		}
		Result.bSuccess = Result.Failures.Num() == 0;
		return Result;
	});
}

void URH_PlayerDirectory::Request(const TArray<FGuid>& PlayerUuids, ERH_PlayerDataKinds Kinds, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerRequestCompleteDelegate& OnComplete)
{
	RH::Then(RequestAsync(PlayerUuids, Kinds, Options), this, [OnComplete](const FRH_PlayerRequestResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	});
}

void URH_PlayerDirectory::BLUEPRINT_Request(const TArray<FGuid>& PlayerUuids, int32 Kinds, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerRequestCompleteDynamicDelegate& OnComplete)
{
	Request(PlayerUuids, RH_PlayerData::KindsFromMask(Kinds), Options, FRH_OnPlayerRequestCompleteDelegate::CreateLambda([OnComplete](const FRH_PlayerRequestResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	}));
}

// Watches

void URH_PlayerDirectory::AddWatch(const UObject* Owner, FRH_PlayerWatchToken Token, const TArray<FGuid>& PlayerUuids, ERH_PlayerDataKinds Kinds, const FRH_PlayerRequestOptions& Options)
{
	Kinds &= ERH_PlayerDataKinds::All;
	if (Kinds == ERH_PlayerDataKinds::None)
	{
		return;
	}

	const bool bHasOwner = Owner != nullptr;
	TArray<FGuid> Watched;
	for (const FGuid& PlayerUuid : PlayerUuids)
	{
		if (!PlayerUuid.IsValid() || Watched.Contains(PlayerUuid))
		{
			continue;
		}
		Watched.Add(PlayerUuid);

		FRH_PlayerWatch* Existing = Watches.FindByPredicate([&](const FRH_PlayerWatch& Watch)
		{
			return Watch.PlayerUuid == PlayerUuid
				&& (bHasOwner ? (Watch.bHasOwner && Watch.Owner.Get() == Owner) : (!Watch.bHasOwner && Watch.Token == Token));
		});
		if (Existing != nullptr)
		{
			Existing->Kinds |= Kinds;
			Existing->Options = Options;
			continue;
		}

		FRH_PlayerWatch& Watch = Watches.AddDefaulted_GetRef();
		Watch.Owner = Owner;
		Watch.bHasOwner = bHasOwner;
		Watch.Token = Token;
		Watch.PlayerUuid = PlayerUuid;
		Watch.Kinds = Kinds;
		Watch.Options = Options;
	}

	if (Watched.Num() > 0)
	{
		// fetch now (per Options); the scheduler keeps it current from here
		RequestAsync(Watched, Kinds, Options);
		EnsureScheduler();
	}
}

void URH_PlayerDirectory::Watch(const UObject* Owner, const TArray<FGuid>& PlayerUuids, ERH_PlayerDataKinds Kinds, const FRH_PlayerRequestOptions& Options)
{
	if (Owner == nullptr)
	{
		UE_LOG(LogRallyHereIntegration, Warning, TEXT("[%s] Watch without an owner is ignored; use WatchWithToken"), ANSI_TO_TCHAR(__FUNCTION__));
		return;
	}
	AddWatch(Owner, FRH_PlayerWatchToken(), PlayerUuids, Kinds, Options);
}

FRH_PlayerWatchToken URH_PlayerDirectory::WatchWithToken(const TArray<FGuid>& PlayerUuids, ERH_PlayerDataKinds Kinds, const FRH_PlayerRequestOptions& Options)
{
	FRH_PlayerWatchToken Token;
	Token.Id = ++LastWatchToken;
	AddWatch(nullptr, Token, PlayerUuids, Kinds, Options);
	return Token;
}

void URH_PlayerDirectory::Unwatch(const UObject* Owner, const TArray<FGuid>& PlayerUuids, ERH_PlayerDataKinds Kinds)
{
	if (Owner == nullptr)
	{
		return;
	}

	for (FRH_PlayerWatch& Watch : Watches)
	{
		if (Watch.bHasOwner && Watch.Owner.Get() == Owner && (PlayerUuids.Num() == 0 || PlayerUuids.Contains(Watch.PlayerUuid)))
		{
			Watch.Kinds &= ~Kinds;
		}
	}
	Watches.RemoveAll([](const FRH_PlayerWatch& Watch)
	{
		return Watch.Kinds == ERH_PlayerDataKinds::None || Watch.IsOwnerGone();
	});
}

void URH_PlayerDirectory::UnwatchAll(const UObject* Owner)
{
	if (Owner == nullptr)
	{
		return;
	}

	Watches.RemoveAll([Owner](const FRH_PlayerWatch& Watch)
	{
		return (Watch.bHasOwner && Watch.Owner.Get() == Owner) || Watch.IsOwnerGone();
	});
}

void URH_PlayerDirectory::Unwatch(FRH_PlayerWatchToken& Token)
{
	if (!Token.IsValid())
	{
		return;
	}

	const FRH_PlayerWatchToken Removed = Token;
	Watches.RemoveAll([Removed](const FRH_PlayerWatch& Watch)
	{
		return !Watch.bHasOwner && Watch.Token == Removed;
	});
	Token.Reset();
}

void URH_PlayerDirectory::BLUEPRINT_Watch(const UObject* Owner, const TArray<FGuid>& PlayerUuids, int32 Kinds, const FRH_PlayerRequestOptions& Options)
{
	Watch(Owner, PlayerUuids, RH_PlayerData::KindsFromMask(Kinds), Options);
}

void URH_PlayerDirectory::BLUEPRINT_Unwatch(const UObject* Owner, const TArray<FGuid>& PlayerUuids, int32 Kinds)
{
	Unwatch(Owner, PlayerUuids, RH_PlayerData::KindsFromMask(Kinds));
}

void URH_PlayerDirectory::EnsureScheduler()
{
	if (!SchedulerTickerHandle.IsValid())
	{
		SchedulerTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &URH_PlayerDirectory::OnSchedulerTick), FMath::Max(0.1f, SchedulerIntervalSeconds));
	}
}

bool URH_PlayerDirectory::OnSchedulerTick(float DeltaTime)
{
	Watches.RemoveAll([](const FRH_PlayerWatch& Watch)
	{
		return Watch.IsOwnerGone();
	});

	if (Watches.Num() == 0)
	{
		SchedulerTickerHandle.Reset();
		return false;
	}

	// what is watched per player, across owners
	struct FWatched
	{
		ERH_PlayerDataKinds Kinds = ERH_PlayerDataKinds::None;
		FRH_PlayerRequestOptions Options;
	};
	TMap<FGuid, FWatched> ByPlayer;
	for (const FRH_PlayerWatch& Watch : Watches)
	{
		FWatched& Entry = ByPlayer.FindOrAdd(Watch.PlayerUuid);
		Entry.Kinds |= Watch.Kinds;
		if (!Entry.Options.AuthContext.IsValid())
		{
			Entry.Options.AuthContext = Watch.Options.AuthContext;
		}
	}

	const FDateTime Now = FDateTime::UtcNow();
	for (TPair<FGuid, FWatched>& Pair : ByPlayer)
	{
		const FAuthContextPtr AuthContext = ResolveAuthContextForPlayer(Pair.Key, Pair.Value.Options);
		if (!AuthContext.IsValid() || !AuthContext->IsLoggedIn())
		{
			continue;
		}

		URH_PlayerInfoV2* Player = GetOrCreatePlayer(Pair.Key);
		if (Player == nullptr)
		{
			continue;
		}

		for (const TSharedRef<FRH_PlayerDataFetcher>& Fetcher : Fetchers)
		{
			const ERH_PlayerDataKinds Served = Pair.Value.Kinds & Fetcher->GetServedKinds();
			if (Served == ERH_PlayerDataKinds::None || Fetcher->IsPending(Pair.Key))
			{
				continue;
			}

			const float Interval = GetPollInterval(Fetcher->GetStateKind());
			if (Interval <= 0.0f)
			{
				continue;
			}

			const FRH_PlayerDataState& State = Player->GetState(Fetcher->GetStateKind());
			if (State.LastAttempted.GetTicks() != 0 && Now - State.LastAttempted < FTimespan::FromSeconds(Interval))
			{
				continue;
			}

			FRH_PlayerRequestOptions PollOptions = Pair.Value.Options;
			PollOptions.bForce = true;
			Fetcher->Request(Player, Served, PollOptions, AuthContext);
		}

		// watched inventories follow the order feed (orders made elsewhere: other clients, servers, the web)
		if (EnumHasAnyFlags(Pair.Value.Kinds, ERH_PlayerDataKinds::Inventory))
		{
			if (URH_PlayerInventoryV2* Inventory = Player->GetInventory())
			{
				Inventory->PollOrderFeedIfDue(Now, InventoryOrdersPollIntervalSeconds);
			}
		}
	}

	return true;
}

void URH_PlayerDirectory::QueueChangeNotify(URH_PlayerInfoV2* Player)
{
	if (Player == nullptr)
	{
		return;
	}

	PendingNotify.Add(Player);
	if (!NotifyTickerHandle.IsValid())
	{
		NotifyTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &URH_PlayerDirectory::OnNotifyTick), 0.0f);
	}
}

bool URH_PlayerDirectory::OnNotifyTick(float DeltaTime)
{
	NotifyTickerHandle.Reset();

	// changes queued by listeners while flushing go out on the next tick
	TArray<TWeakObjectPtr<URH_PlayerInfoV2>> ToFlush = MoveTemp(PendingNotify);
	PendingNotify.Reset();
	for (const TWeakObjectPtr<URH_PlayerInfoV2>& Player : ToFlush)
	{
		if (URH_PlayerInfoV2* Pinned = Player.Get())
		{
			Pinned->FlushChanged();
		}
	}
	return false;
}

// Notifications

URH_PlayerNotificationsV2* URH_PlayerDirectory::StartNotificationStreaming(const FGuid& PlayerUuid, const FAuthContextPtr& InAuthContext, URH_PlayerNotifications* V1Source)
{
	URH_PlayerInfoV2* Player = GetOrCreatePlayer(PlayerUuid);
	if (Player == nullptr || !InAuthContext.IsValid())
	{
		return nullptr;
	}

	SetPlayerAuthContext(PlayerUuid, InAuthContext);

	URH_PlayerNotificationsV2* Stream = Player->GetOrCreateNotifications();
	Stream->StartStreaming(InAuthContext, V1Source);
	return Stream;
}

void URH_PlayerDirectory::StopNotificationStreaming(const FAuthContextPtr& InAuthContext)
{
	if (!InAuthContext.IsValid())
	{
		return;
	}

	for (const TPair<FGuid, TObjectPtr<URH_PlayerInfoV2>>& Pair : Players)
	{
		URH_PlayerNotificationsV2* Stream = Pair.Value != nullptr ? Pair.Value->GetNotifications() : nullptr;
		if (Stream != nullptr && Stream->IsStreaming() && Stream->GetAuthContext() == InAuthContext)
		{
			Stream->StopStreaming(true);
		}
	}

	for (auto It = PlayerAuthContexts.CreateIterator(); It; ++It)
	{
		if (!It.Value().IsValid() || It.Value().Pin() == InAuthContext)
		{
			It.RemoveCurrent();
		}
	}
}

ERH_PlayerDataKinds URH_PlayerDirectory::GetKindsForRoute(const FRH_NotificationRoute& Route) const
{
	if (Route.Api == TEXT("inventory"))
	{
		// entitlement notifications report processing; the orders it makes notify on their own
		return Route.ResourceType == TEXT("entitlement") ? ERH_PlayerDataKinds::None : ERH_PlayerDataKinds::Inventory;
	}
	if (Route.Api == TEXT("presence"))
	{
		return ERH_PlayerDataKinds::Presence;
	}
	if (Route.Api == TEXT("session"))
	{
		return ERH_PlayerDataKinds::Sessions;
	}
	return ERH_PlayerDataKinds::None;
}

void URH_PlayerDirectory::HandleNotificationRoute(URH_PlayerInfoV2* StreamingPlayer, const FRHAPI_Notification& Notification, const FRH_NotificationRoute& Route)
{
	{
		SCOPED_NAMED_EVENT(RallyHere_BroadcastDirectoryNotificationRouted, FColor::Purple);
		OnNotificationRouted.Broadcast(StreamingPlayer, Notification, Route);
		BLUEPRINT_OnNotificationRouted.Broadcast(StreamingPlayer, Notification, Route);
	}

	if (!Route.IsValid())
	{
		return;
	}

	const ERH_PlayerDataKinds Kinds = GetKindsForRoute(Route) & ERH_PlayerDataKinds::All;
	if (Kinds == ERH_PlayerDataKinds::None)
	{
		return;
	}

	// the player the route names; nobody holds data for a player without a handle
	URH_PlayerInfoV2* Target = Route.PlayerUuid.IsValid() ? FindPlayer(Route.PlayerUuid) : StreamingPlayer;
	if (Target == nullptr)
	{
		return;
	}

	// player_order_completed (/inventory/v2/player/{uuid}/order/{order_id}): the order carries the changes
	if (EnumHasAnyFlags(Kinds, ERH_PlayerDataKinds::Inventory) && Route.ResourceType == TEXT("order") && !Route.ResourceId.IsEmpty())
	{
		if (URH_PlayerInventoryV2* Inventory = Target->GetInventory())
		{
			Inventory->HandleOrderNotification(Route.ResourceId);
		}
		return;
	}

	Target->MarkStale(Kinds);

	// refresh at once what is watched; the rest is fetched on the next request
	ERH_PlayerDataKinds Watched = ERH_PlayerDataKinds::None;
	FRH_PlayerRequestOptions Options;
	for (const FRH_PlayerWatch& Watch : Watches)
	{
		if (Watch.PlayerUuid == Target->GetPlayerUuid() && !Watch.IsOwnerGone())
		{
			Watched |= Watch.Kinds;
			if (!Options.AuthContext.IsValid())
			{
				Options.AuthContext = Watch.Options.AuthContext;
			}
		}
	}
	Watched &= Kinds;
	if (Watched != ERH_PlayerDataKinds::None)
	{
		Options.bForce = true;
		RequestAsync({ Target->GetPlayerUuid() }, Watched, Options);
	}
}

// Lookups

TFuture<FRH_PlayerLookupResult> URH_PlayerDirectory::LookupPlayersAsync(const TArray<FString>& DisplayNames, const TArray<FRH_PlayerPlatformId>& PlatformIds, const FRH_PlayerRequestOptions& Options)
{
	using TLookup = RallyHereAPI::Traits_LookupPlayerByPortal;

	const FAuthContextPtr AuthContext = ResolveAuthContext(Options);
	const int32 Priority = GetDefault<URH_IntegrationSettings>()->UsersLookupPlayerPriority;

	TArray<TFuture<RH::TAPIResponse<TLookup>>> Calls;
	// per call: the platform of a platform id lookup, unset for the display name lookup
	TArray<TOptional<ERHAPI_Platform>> CallPlatforms;

	TArray<FString> Names;
	for (const FString& Name : DisplayNames)
	{
		if (!Name.IsEmpty())
		{
			Names.AddUnique(Name);
		}
	}
	if (Names.Num() > 0)
	{
		TLookup::Request Request;
		Request.AuthContext = AuthContext;
		Request.DisplayName = Names;
		Calls.Add(RH::CallAPI<TLookup>(RH_APIs::GetUsersAPI(), Request, Priority));
		CallPlatforms.Add(TOptional<ERHAPI_Platform>());
	}

	TMap<ERHAPI_Platform, TArray<FString>> IdsByPlatform;
	for (const FRH_PlayerPlatformId& PlatformId : PlatformIds)
	{
		if (PlatformId.IsValid())
		{
			IdsByPlatform.FindOrAdd(PlatformId.PlatformType).AddUnique(PlatformId.UserId);
		}
	}
	for (const TPair<ERHAPI_Platform, TArray<FString>>& Pair : IdsByPlatform)
	{
		TLookup::Request Request;
		Request.AuthContext = AuthContext;
		Request.Platform = Pair.Key;
		Request.Identities = Pair.Value;
		Calls.Add(RH::CallAPI<TLookup>(RH_APIs::GetUsersAPI(), Request, Priority));
		CallPlatforms.Add(Pair.Key);
	}

	if (Calls.Num() == 0)
	{
		FRH_PlayerLookupResult Empty;
		Empty.bSuccess = true;
		return MakeFulfilledPromise<FRH_PlayerLookupResult>(MoveTemp(Empty)).GetFuture();
	}

	return RH::Then(RH::WhenAll(MoveTemp(Calls)), this, [this, CallPlatforms](const TArray<RH::TAPIResponse<TLookup>>& Responses) -> FRH_PlayerLookupResult
	{
		FRH_PlayerLookupResult Result;
		Result.bSuccess = true;

		for (int32 Index = 0; Index < Responses.Num(); ++Index)
		{
			const RH::TAPIResponse<TLookup>& Response = Responses[Index];
			if (!Response.IsValid() || !Response->IsSuccessful())
			{
				Result.bSuccess = false;
				Result.ErrorInfo = Response.IsValid() ? FRH_ErrorInfo(*Response) : FRH_ErrorInfo();
				continue;
			}

			const FRHAPI_LookupResults* Content = Response->TryGetDefaultContentAsPointer();
			if (Content == nullptr)
			{
				continue;
			}

			if (!CallPlatforms[Index].IsSet())
			{
				if (const TArray<TMap<FString, TArray<FRHAPI_PlayerResponse>>>* ByName = Content->GetDisplayNamesOrNull())
				{
					for (const TMap<FString, TArray<FRHAPI_PlayerResponse>>& NameMap : *ByName)
					{
						for (const TPair<FString, TArray<FRHAPI_PlayerResponse>>& NamePair : NameMap)
						{
							for (const FRHAPI_PlayerResponse& Player : NamePair.Value)
							{
								if (GetOrCreatePlayer(Player.PlayerUuid) != nullptr)
								{
									FRH_PlayerLookupMatch& Match = Result.Matches.AddDefaulted_GetRef();
									Match.PlayerUuid = Player.PlayerUuid;
									Match.DisplayName = NamePair.Key;
								}
							}
						}
					}
				}
				continue;
			}

			const ERHAPI_Platform Platform = CallPlatforms[Index].GetValue();
			const TMap<FString, TArray<FRHAPI_PlatformIdentityLookupResults>>* ByPlatform = Content->GetIdentityPlatformsByPlatformOrNull();
			if (ByPlatform == nullptr)
			{
				// older responses only fill the deprecated field
				ByPlatform = Content->GetIdentityPlatformsOrNull();
			}
			if (ByPlatform == nullptr)
			{
				continue;
			}

			for (const TPair<FString, TArray<FRHAPI_PlatformIdentityLookupResults>>& PlatformPair : *ByPlatform)
			{
				for (const FRHAPI_PlatformIdentityLookupResults& Identities : PlatformPair.Value)
				{
					const TMap<FString, FRHAPI_PlayerResponse>* IdentityMap = Identities.GetIdentityOrNull();
					if (IdentityMap == nullptr)
					{
						continue;
					}
					for (const TPair<FString, FRHAPI_PlayerResponse>& IdentityPair : *IdentityMap)
					{
						const FGuid PlayerUuid = IdentityPair.Value.PlayerUuid;
						if (GetOrCreatePlayer(PlayerUuid) == nullptr)
						{
							continue;
						}
						const FRH_PlayerPlatformId PlatformId(IdentityPair.Key, Platform);
						AddPlatformLink(PlatformId, PlayerUuid);

						FRH_PlayerLookupMatch& Match = Result.Matches.AddDefaulted_GetRef();
						Match.PlayerUuid = PlayerUuid;
						Match.PlatformId = PlatformId;
					}
				}
			}
		}

		return Result;
	});
}

void URH_PlayerDirectory::LookupPlayers(const TArray<FString>& DisplayNames, const TArray<FRH_PlayerPlatformId>& PlatformIds, const FRH_OnPlayerLookupCompleteDelegate& OnComplete, const FRH_PlayerRequestOptions& Options)
{
	RH::Then(LookupPlayersAsync(DisplayNames, PlatformIds, Options), this, [OnComplete](const FRH_PlayerLookupResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	});
}

void URH_PlayerDirectory::BLUEPRINT_LookupPlayers(const TArray<FString>& DisplayNames, const TArray<FRH_PlayerPlatformId>& PlatformIds, const FRH_OnPlayerLookupCompleteDynamicDelegate& OnComplete)
{
	LookupPlayers(DisplayNames, PlatformIds, FRH_OnPlayerLookupCompleteDelegate::CreateLambda([OnComplete](const FRH_PlayerLookupResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	}));
}

///

URH_AsyncAction_RequestPlayerData* URH_AsyncAction_RequestPlayerData::RequestPlayerData(UObject* WorldContextObject, const TArray<FGuid>& PlayerUuids, int32 Kinds, const FRH_PlayerRequestOptions& Options)
{
	URH_AsyncAction_RequestPlayerData* Action = NewObject<URH_AsyncAction_RequestPlayerData>();
	Action->PlayerUuids = PlayerUuids;
	Action->Kinds = RH_PlayerData::KindsFromMask(Kinds);
	Action->Options = Options;

	UWorld* World = GEngine != nullptr ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	UGameInstance* GameInstance = World != nullptr ? World->GetGameInstance() : nullptr;
	URH_GameInstanceSubsystem* Subsystem = GameInstance != nullptr ? GameInstance->GetSubsystem<URH_GameInstanceSubsystem>() : nullptr;
	Action->Directory = Subsystem != nullptr ? Subsystem->GetPlayerDirectory() : nullptr;

	Action->RegisterWithGameInstance(WorldContextObject);
	return Action;
}

void URH_AsyncAction_RequestPlayerData::Activate()
{
	URH_PlayerDirectory* Dir = Directory.Get();
	if (Dir == nullptr)
	{
		FRH_PlayerRequestResult Result;
		for (const FGuid& PlayerUuid : PlayerUuids)
		{
			if (!Result.Players.Contains(PlayerUuid))
			{
				Result.Players.Add(PlayerUuid);
				Result.Failures.Add(FRH_PlayerFetchResult::MakeFailure(PlayerUuid, Kinds, TEXT("Player directory is not available")));
			}
		}
		Result.bSuccess = Result.Failures.Num() == 0;
		Finish(Result);
		return;
	}

	RH::Then(Dir->RequestAsync(PlayerUuids, Kinds, Options), this, [this](const FRH_PlayerRequestResult& Result)
	{
		Finish(Result);
	});
}

void URH_AsyncAction_RequestPlayerData::Finish(const FRH_PlayerRequestResult& Result)
{
	Completed.Broadcast(Result);
	SetReadyToDestroy();
}
