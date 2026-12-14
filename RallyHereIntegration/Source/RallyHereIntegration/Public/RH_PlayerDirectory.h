// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "Templates/SubclassOf.h"
#include "Async/Future.h"
#include "Containers/Ticker.h"
#include "Kismet/BlueprintAsyncActionBase.h"
#include "RH_SubsystemPluginBase.h"
#include "RH_PlayerDataTypes.h"
#include "RH_PlayerNotificationsV2.h"

#include "RH_PlayerDirectory.generated.h"

class URH_PlayerInfoV2;
class URH_PlayerNotifications;
class FRH_PlayerDataFetcher;

/** @addtogroup PlayerInfoV2
 *  @{
 */

/** Completion of URH_PlayerDirectory::Request */
DECLARE_DELEGATE_OneParam(FRH_OnPlayerRequestCompleteDelegate, const FRH_PlayerRequestResult& /*Result*/);
/** Completion of URH_PlayerDirectory::Request (Blueprint) */
DECLARE_DYNAMIC_DELEGATE_OneParam(FRH_OnPlayerRequestCompleteDynamicDelegate, const FRH_PlayerRequestResult&, Result);
/** Completion of URH_PlayerDirectory::LookupPlayers */
DECLARE_DELEGATE_OneParam(FRH_OnPlayerLookupCompleteDelegate, const FRH_PlayerLookupResult& /*Result*/);
/** Completion of URH_PlayerDirectory::LookupPlayers (Blueprint) */
DECLARE_DYNAMIC_DELEGATE_OneParam(FRH_OnPlayerLookupCompleteDynamicDelegate, const FRH_PlayerLookupResult&, Result);

/**
 * @brief PlayerInfo V2: one directory of players per game instance (created when bPlayerDirectoryEnabled).
 *
 * - GetOrCreatePlayer / FindPlayer give the per-player handle (URH_PlayerInfoV2).
 * - Request / RequestAsync fetch kinds of data for several players; the result comes once, after every part.
 * - Watch keeps kinds of some players current by polling while the owner lives; Unwatch / UnwatchAll end it. Only
 *   watches poll; binding a handle's OnDataChanged never does.
 * - LookupPlayers finds players by display names and platform ids.
 * - StartNotificationStreaming streams a logged-in player's notifications (URH_PlayerNotificationsV2); their routes
 *   mark kinds stale and refresh what is watched, and order notifications fetch the order.
 * Works without a local player (dedicated servers, hosts): calls use the game instance's credentials unless a request
 * names others (FRH_PlayerRequestOptions::AuthContext) or the player's own credentials were registered (streaming
 * registers them, so a split-screen player's inventory uses that player's credentials).
 */
UCLASS(BlueprintType, Config = RallyHereIntegration, DefaultConfig)
class RALLYHEREINTEGRATION_API URH_PlayerDirectory : public URH_GameInstanceSubsystemPlugin
{
	GENERATED_BODY()

public:
	URH_PlayerDirectory(const FObjectInitializer& ObjectInitializer);

	virtual void Initialize() override;
	virtual void Deinitialize() override;

	// Players

	/** @brief The handle for a player, created on first use. Null for an invalid (zero) UUID. */
	UFUNCTION(BlueprintCallable, Category = "Player Directory")
	URH_PlayerInfoV2* GetOrCreatePlayer(const FGuid& PlayerUuid);

	/** @brief The handle for a player if one exists. */
	UFUNCTION(BlueprintPure, Category = "Player Directory")
	URH_PlayerInfoV2* FindPlayer(const FGuid& PlayerUuid) const;

	/** @brief The player linked to a platform id, if a linked-platform fetch or lookup has seen it. */
	UFUNCTION(BlueprintPure, Category = "Player Directory")
	URH_PlayerInfoV2* FindPlayerByPlatformId(const FRH_PlayerPlatformId& PlatformId) const;

	/** @brief Every handle, by player UUID. */
	const TMap<FGuid, TObjectPtr<URH_PlayerInfoV2>>& GetPlayers() const { return Players; }

	/** @brief Records that a platform id belongs to a player (fetchers and lookups call this). */
	void AddPlatformLink(const FRH_PlayerPlatformId& PlatformId, const FGuid& PlayerUuid);

	// Requests

	/**
	 * @brief Fetches kinds of data for players. Completes once, after every player and kind, with the failures listed.
	 * Kinds not implemented yet fail at once with "not implemented". Duplicate players are fetched once.
	 */
	TFuture<FRH_PlayerRequestResult> RequestAsync(const TArray<FGuid>& PlayerUuids, ERH_PlayerDataKinds Kinds, const FRH_PlayerRequestOptions& Options = FRH_PlayerRequestOptions());

	/** @brief As RequestAsync, with a delegate. The delegate is not called if the directory is gone by then. */
	void Request(const TArray<FGuid>& PlayerUuids, ERH_PlayerDataKinds Kinds, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerRequestCompleteDelegate& OnComplete);

	/** @brief Fetches kinds of data for players; see also the "Request Player Data" async node. */
	UFUNCTION(BlueprintCallable, Category = "Player Directory", Meta = (DisplayName = "Request Player Data (Delegate)", AutoCreateRefTerm = "Options,OnComplete"))
	void BLUEPRINT_Request(const TArray<FGuid>& PlayerUuids, UPARAM(Meta = (Bitmask, BitmaskEnum = "/Script/RallyHereIntegration.ERH_PlayerDataKinds")) int32 Kinds, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerRequestCompleteDynamicDelegate& OnComplete);

	// Watches

	/**
	 * @brief Keeps kinds of players current while Owner lives: fetches them now (per Options) and refreshes them at
	 * each kind's poll interval. Watching again adds kinds. Watches of a destroyed owner are dropped at the next poll;
	 * an owner that is hidden but alive should call UnwatchAll(this).
	 */
	void Watch(const UObject* Owner, const TArray<FGuid>& PlayerUuids, ERH_PlayerDataKinds Kinds, const FRH_PlayerRequestOptions& Options = FRH_PlayerRequestOptions());
	/** @brief Ends watching kinds of players for Owner. An empty player list means every player Owner watches. */
	void Unwatch(const UObject* Owner, const TArray<FGuid>& PlayerUuids, ERH_PlayerDataKinds Kinds = ERH_PlayerDataKinds::All);
	/** @brief Ends every watch of Owner. */
	UFUNCTION(BlueprintCallable, Category = "Player Directory", Meta = (DefaultToSelf = "Owner"))
	void UnwatchAll(const UObject* Owner);

	/** @brief Watch for C++ code without an owner object. Keep the token and pass it to Unwatch. */
	FRH_PlayerWatchToken WatchWithToken(const TArray<FGuid>& PlayerUuids, ERH_PlayerDataKinds Kinds, const FRH_PlayerRequestOptions& Options = FRH_PlayerRequestOptions());
	/** @brief Ends an owner-less watch and resets the token. */
	void Unwatch(FRH_PlayerWatchToken& Token);

	/** @brief Keeps kinds of players current while Owner (default: self) lives. */
	UFUNCTION(BlueprintCallable, Category = "Player Directory", Meta = (DisplayName = "Watch Players", DefaultToSelf = "Owner", AutoCreateRefTerm = "Options"))
	void BLUEPRINT_Watch(const UObject* Owner, const TArray<FGuid>& PlayerUuids, UPARAM(Meta = (Bitmask, BitmaskEnum = "/Script/RallyHereIntegration.ERH_PlayerDataKinds")) int32 Kinds, const FRH_PlayerRequestOptions& Options);
	/** @brief Ends watching kinds of players for Owner (default: self). An empty player list means all of them. */
	UFUNCTION(BlueprintCallable, Category = "Player Directory", Meta = (DisplayName = "Unwatch Players", DefaultToSelf = "Owner"))
	void BLUEPRINT_Unwatch(const UObject* Owner, const TArray<FGuid>& PlayerUuids, UPARAM(Meta = (Bitmask, BitmaskEnum = "/Script/RallyHereIntegration.ERH_PlayerDataKinds")) int32 Kinds);

	/** @brief Every watch, for the debug tool. Includes watches of dead owners not yet dropped. */
	const TArray<FRH_PlayerWatch>& GetWatches() const { return Watches; }

	// Lookups

	/**
	 * @brief Finds players by display names and/or platform ids (LookupPlayerByPortal: one call for the names, one per
	 * platform for the ids). Creates handles for the players found and records platform links.
	 */
	TFuture<FRH_PlayerLookupResult> LookupPlayersAsync(const TArray<FString>& DisplayNames, const TArray<FRH_PlayerPlatformId>& PlatformIds, const FRH_PlayerRequestOptions& Options = FRH_PlayerRequestOptions());
	/** @brief As LookupPlayersAsync, with a delegate. The delegate is not called if the directory is gone by then. */
	void LookupPlayers(const TArray<FString>& DisplayNames, const TArray<FRH_PlayerPlatformId>& PlatformIds, const FRH_OnPlayerLookupCompleteDelegate& OnComplete, const FRH_PlayerRequestOptions& Options = FRH_PlayerRequestOptions());
	/** @brief Finds players by display names and/or platform ids. */
	UFUNCTION(BlueprintCallable, Category = "Player Directory", Meta = (DisplayName = "Lookup Players", AutoCreateRefTerm = "DisplayNames,PlatformIds,OnComplete"))
	void BLUEPRINT_LookupPlayers(const TArray<FString>& DisplayNames, const TArray<FRH_PlayerPlatformId>& PlatformIds, const FRH_OnPlayerLookupCompleteDynamicDelegate& OnComplete);

	// Helpers

	/** @brief True if Kinds contains any of Test (both ERH_PlayerDataKinds bitmasks). */
	UFUNCTION(BlueprintPure, Category = "Player Directory")
	static bool PlayerDataKindsContain(int32 Kinds, UPARAM(Meta = (Bitmask, BitmaskEnum = "/Script/RallyHereIntegration.ERH_PlayerDataKinds")) int32 Test) { return (Kinds & Test) != 0; }

	/** @brief Options.AuthContext if set, else the game instance's credentials. */
	FAuthContextPtr ResolveAuthContext(const FRH_PlayerRequestOptions& Options) const;

	/** @brief Options.AuthContext if set, else the player's own registered credentials (if logged in), else the game instance's. */
	FAuthContextPtr ResolveAuthContextForPlayer(const FGuid& PlayerUuid, const FRH_PlayerRequestOptions& Options) const;

	/** @brief Registers a player's own credentials (a local player); calls about that player use them. Null clears. */
	void SetPlayerAuthContext(const FGuid& PlayerUuid, const FAuthContextPtr& AuthContext);

	// Notifications

	/**
	 * @brief Starts streaming a logged-in player's notifications with that player's credentials (and registers them for
	 * the player). Creates the handle's URH_PlayerNotificationsV2. If V1Source is set (V1 notifications already stream
	 * for the player), its stream is relayed instead of polling a second time.
	 */
	URH_PlayerNotificationsV2* StartNotificationStreaming(const FGuid& PlayerUuid, const FAuthContextPtr& AuthContext, URH_PlayerNotifications* V1Source = nullptr);

	/** @brief Stops every stream that uses the credentials and forgets them as any player's credentials. */
	void StopNotificationStreaming(const FAuthContextPtr& AuthContext);

	/**
	 * @brief Called by a stream for each notification: maps the route to kinds (GetKindsForRoute), marks them stale on
	 * the player the route names (else the streaming player), refreshes what is watched, and fetches orders named by
	 * inventory order routes. Fires OnNotificationRouted first.
	 */
	virtual void HandleNotificationRoute(URH_PlayerInfoV2* StreamingPlayer, const FRHAPI_Notification& Notification, const FRH_NotificationRoute& Route);

	/** @brief The kinds of player data a route says changed (inventory, presence, sessions); None for others (V1 listens to no other APIs). */
	virtual ERH_PlayerDataKinds GetKindsForRoute(const FRH_NotificationRoute& Route) const;

	/** @brief Every streamed notification of every streaming player, with its route. */
	FRH_OnNotificationRoutedNative OnNotificationRouted;

	/** @brief Every streamed notification of every streaming player, with its route (Blueprint). */
	UPROPERTY(BlueprintAssignable, Category = "Player Directory", Meta = (DisplayName = "On Notification Routed"))
	FRH_OnNotificationRoutedDynamic BLUEPRINT_OnNotificationRouted;

	/** @brief Every player's URH_PlayerInfoV2::OnDataChanged, fired right after it (at most once per frame per player). */
	FRH_OnPlayerDataChangedNative OnPlayerDataChanged;

	/** @brief Every player's OnDataChanged (Blueprint); Kinds is an ERH_PlayerDataKinds bitmask. */
	UPROPERTY(BlueprintAssignable, Category = "Player Directory", Meta = (DisplayName = "On Player Data Changed"))
	FRH_OnPlayerDataChangedDynamic BLUEPRINT_OnPlayerDataChanged;

	// Inventory settings

	/** @brief Seconds between polls of a pending order. */
	float GetPendingOrderPollIntervalSeconds() const { return PendingOrderPollIntervalSeconds; }
	/** @brief Seconds after which a pending order is given up (zero: never). */
	float GetPendingOrderTimeoutSeconds() const { return PendingOrderTimeoutSeconds; }

	/** @brief Setting types read whole (every key) when Settings is requested or watched, besides the types already read. */
	const TArray<FString>& GetSettingsTypeIds() const { return SettingsTypeIds; }
	/** @brief Page size of the reports read when Reports is requested or watched (zero: the server's default). */
	int32 GetReportsPageSize() const { return ReportsPageSize; }

	/** @brief Seconds between refreshes of a watched kind; zero or less: not polled. */
	virtual float GetPollInterval(ERH_PlayerDataKinds Kind) const;
	/** @brief Most calls in flight at once for a kind. */
	virtual int32 GetMaxConcurrentRequests(ERH_PlayerDataKinds Kind) const;

	/** @brief The fetcher that keeps the state of a kind, if the kind is implemented. */
	TSharedPtr<FRH_PlayerDataFetcher> FindFetcher(ERH_PlayerDataKinds Kind) const;

	/** @brief Queues a handle for its OnDataChanged on the next tick; called by the handle. */
	void QueueChangeNotify(URH_PlayerInfoV2* Player);

protected:
	/** @brief Creates the fetchers; override to add kinds or replace a fetcher. */
	virtual void CreateFetchers();
	/** @brief Adds a fetcher; it serves its kinds from then on. */
	void AddFetcher(const TSharedRef<FRH_PlayerDataFetcher>& Fetcher);

	/** @brief Starts the poll ticker if it is not running. */
	void EnsureScheduler();
	/** @brief Poll tick: drops dead owners and refreshes watched kinds that are due. */
	bool OnSchedulerTick(float DeltaTime);
	/** @brief Next-tick flush of queued OnDataChanged. */
	bool OnNotifyTick(float DeltaTime);

	/** @brief Adds or extends a watch entry and fetches the kinds now (per Options). */
	void AddWatch(const UObject* Owner, FRH_PlayerWatchToken Token, const TArray<FGuid>& PlayerUuids, ERH_PlayerDataKinds Kinds, const FRH_PlayerRequestOptions& Options);

	// Config

	/** @brief Handle class to create (a subclass of URH_PlayerInfoV2); empty for the default. */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory", Meta = (MetaClass = "/Script/RallyHereIntegration.RH_PlayerInfoV2"))
	FSoftClassPath PlayerInfoClass;

	/** @brief Seconds between presence refreshes for watched players (zero: no polling). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	float PresencePollIntervalSeconds;

	/** @brief Seconds between linked platform (and display name) refreshes for watched players (zero: no polling). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	float LinkedPlatformsPollIntervalSeconds;

	/** @brief Most presence calls in flight at once. */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	int32 PresenceMaxConcurrentRequests;

	/** @brief Most linked platform calls in flight at once. */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	int32 LinkedPlatformsMaxConcurrentRequests;

	/** @brief Seconds between full inventory reads for watched players (zero: none; the order feed keeps it current). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	float InventoryPollIntervalSeconds;

	/** @brief Seconds between polls of the order feed for watched inventories (zero: none; notifications still apply orders). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	float InventoryOrdersPollIntervalSeconds;

	/** @brief Seconds between polls of an order that has not completed yet. */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	float PendingOrderPollIntervalSeconds;

	/** @brief Seconds after which an order that has not completed is given up and its caller told so (zero: never). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	float PendingOrderTimeoutSeconds;

	/** @brief Seconds between session membership refreshes for watched players (zero: none; session notifications still mark them stale). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	float SessionsPollIntervalSeconds;

	/** @brief Seconds between recently-played-with refreshes for watched players (zero: no polling). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	float RecentlyPlayedPollIntervalSeconds;

	/** @brief Seconds between deserter status refreshes for watched players (zero: no polling). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	float DeserterPollIntervalSeconds;

	/** @brief Seconds between ranking refreshes for watched players (zero: no polling). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	float RankingsPollIntervalSeconds;

	/** @brief Seconds between settings refreshes for watched players (zero: no polling; writes keep the cache current). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	float SettingsPollIntervalSeconds;

	/** @brief Seconds between match history polls for watched players (zero: no polling). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	float MatchesPollIntervalSeconds;

	/** @brief Seconds between report refreshes for watched players (zero: no polling). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	float ReportsPollIntervalSeconds;

	/** @brief Most session calls in flight at once. */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	int32 SessionsMaxConcurrentRequests;

	/** @brief Most recently-played-with calls in flight at once. */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	int32 RecentlyPlayedMaxConcurrentRequests;

	/** @brief Most deserter calls in flight at once. */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	int32 DeserterMaxConcurrentRequests;

	/** @brief Most ranking calls in flight at once. */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	int32 RankingsMaxConcurrentRequests;

	/** @brief Most settings refreshes in flight at once (one refresh reads every type it covers). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	int32 SettingsMaxConcurrentRequests;

	/** @brief Most match history polls in flight at once (one poll can read several pages). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	int32 MatchesMaxConcurrentRequests;

	/** @brief Most report reads in flight at once. */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	int32 ReportsMaxConcurrentRequests;

	/** @brief Setting types read whole (every key) when Settings is requested or watched, besides the types already read. */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	TArray<FString> SettingsTypeIds;

	/** @brief Page size of the reports read when Reports is requested or watched (zero: the server's default). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	int32 ReportsPageSize;

	/** @brief Most calls in flight at once for kinds without their own setting. */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	int32 DefaultMaxConcurrentRequests;

	/** @brief Seconds between checks of the watches (drop dead owners, start due refreshes). */
	UPROPERTY(Config, EditAnywhere, Category = "Player Directory")
	float SchedulerIntervalSeconds;

	// State

	/** @brief Handles by player UUID. */
	UPROPERTY(Transient, VisibleInstanceOnly, Category = "Player Directory")
	TMap<FGuid, TObjectPtr<URH_PlayerInfoV2>> Players;

	/** @brief Player by platform id, from linked platforms and lookups. */
	TMap<FRH_PlayerPlatformId, FGuid> PlatformIdToPlayer;

	/** @brief Fetchers, one per implemented kind. */
	TArray<TSharedRef<FRH_PlayerDataFetcher>> Fetchers;

	/** @brief Every watch. */
	TArray<FRH_PlayerWatch> Watches;
	/** @brief Last token handed out. */
	uint64 LastWatchToken = 0;

	/** @brief Players' own credentials (local players), by player. */
	TMap<FGuid, TWeakPtr<RallyHereAPI::FAuthContext>> PlayerAuthContexts;

	/** @brief Handles waiting for their OnDataChanged. */
	TArray<TWeakObjectPtr<URH_PlayerInfoV2>> PendingNotify;

	FTSTicker::FDelegateHandle SchedulerTickerHandle;
	FTSTicker::FDelegateHandle NotifyTickerHandle;

	/** @brief Class actually used for handles. */
	UPROPERTY(Transient)
	TSubclassOf<URH_PlayerInfoV2> ResolvedPlayerInfoClass;
};

/** Completion of the "Request Player Data" node */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FRH_RequestPlayerDataCompleted, const FRH_PlayerRequestResult&, Result);

/**
 * @brief Blueprint node "Request Player Data": fetches kinds of data for players and fires Completed once.
 */
UCLASS()
class RALLYHEREINTEGRATION_API URH_AsyncAction_RequestPlayerData : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	/**
	 * @brief Fetches kinds of data for players from the game instance's player directory and fires Completed once.
	 * Completed reports failure for every player if the directory is not enabled.
	 */
	UFUNCTION(BlueprintCallable, Category = "Player Directory", Meta = (DisplayName = "Request Player Data", BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject", AutoCreateRefTerm = "Options"))
	static URH_AsyncAction_RequestPlayerData* RequestPlayerData(UObject* WorldContextObject, const TArray<FGuid>& PlayerUuids, UPARAM(Meta = (Bitmask, BitmaskEnum = "/Script/RallyHereIntegration.ERH_PlayerDataKinds")) int32 Kinds, const FRH_PlayerRequestOptions& Options);

	virtual void Activate() override;

	/** @brief Fired once with the result. */
	UPROPERTY(BlueprintAssignable)
	FRH_RequestPlayerDataCompleted Completed;

protected:
	void Finish(const FRH_PlayerRequestResult& Result);

	TWeakObjectPtr<URH_PlayerDirectory> Directory;
	TArray<FGuid> PlayerUuids;
	ERH_PlayerDataKinds Kinds = ERH_PlayerDataKinds::None;
	FRH_PlayerRequestOptions Options;
};

/** @} */
