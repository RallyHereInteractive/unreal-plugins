// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "RH_PlayerDataTypes.h"
#include "PlayerPresence.h"
#include "PlayerLinkedPortalsResponse.h"
#include "Platform.h"
#include "PlayerSessions.h"
#include "RecentlyPlayedWithResponse.h"
#include "AllPlayerDeserterStatuses.h"
#include "PlayerRankRequestResponseV2.h"

#include "RH_PlayerInfoV2.generated.h"

class URH_PlayerInfoV2;
class URH_PlayerDirectory;
class URH_PlayerInventoryV2;
class URH_PlayerNotificationsV2;
class URH_PlayerSettingsV2;
class URH_PlayerMatchesV2;
class URH_PlayerReportsV2;

/** @addtogroup PlayerInfoV2
 *  @{
 */

/**
 * @brief Presence of a player: the API model plus its state.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerPresenceData
{
	GENERATED_BODY()

	/** @brief State of the presence data. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRH_PlayerDataState State;

	/** @brief The last good presence received. Defaults (offline) until bHasValue. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRHAPI_PlayerPresence Presence;

	/** @brief ETag of Presence, sent as If-None-Match on the next request. */
	UPROPERTY()
	FString ETag;
};

/**
 * @brief Linked platforms of a player (the source of the display name): the API model plus its state.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerLinkedPlatformsData
{
	GENERATED_BODY()

	/** @brief State of the linked platform data (also the state of the display name). */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRH_PlayerDataState State;

	/** @brief The last good response received. Empty until bHasValue. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRHAPI_PlayerLinkedPortalsResponse LinkedPlatforms;
};

/**
 * @brief The sessions a player is a member of (GetPlayerSessionsByUuid): the API model plus its state.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerSessionsData
{
	GENERATED_BODY()

	/** @brief State of the session data. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRH_PlayerDataState State;

	/** @brief The last good response received (sessions by session type). Empty until bHasValue. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRHAPI_PlayerSessions Sessions;

	/** @brief ETag of Sessions, sent as If-None-Match on the next request. */
	UPROPERTY()
	FString ETag;
};

/**
 * @brief The players a player recently played with (GetPlayerRecentlyPlayedWith): the API model plus its state.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerRecentlyPlayedData
{
	GENERATED_BODY()

	/** @brief State of the recently played data. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRH_PlayerDataState State;

	/** @brief The last good response received. Empty until bHasValue. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRHAPI_RecentlyPlayedWithResponse RecentlyPlayed;

	/** @brief ETag of RecentlyPlayed, sent as If-None-Match on the next request. */
	UPROPERTY()
	FString ETag;
};

/**
 * @brief Deserter statuses of a player (GetAllPlayerDeserters): the API model plus its state.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerDeserterData
{
	GENERATED_BODY()

	/** @brief State of the deserter data. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRH_PlayerDataState State;

	/** @brief The last good response received. Empty (not a deserter) until bHasValue. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRHAPI_AllPlayerDeserterStatuses Deserter;
};

/**
 * @brief Rankings of a player (GetAllPlayerUuidRanksV2): the API model plus its state.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerRankingsData
{
	GENERATED_BODY()

	/** @brief State of the ranking data. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRH_PlayerDataState State;

	/** @brief The last good response received. Empty until bHasValue. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRHAPI_PlayerRankRequestResponseV2 Rankings;
};

/** Fired at most once per frame per player, with every kind that changed (value or status) since the last time. */
DECLARE_MULTICAST_DELEGATE_TwoParams(FRH_OnPlayerDataChangedNative, URH_PlayerInfoV2* /*Player*/, ERH_PlayerDataKinds /*Kinds*/);
/** Fired at most once per frame per player; Kinds is an ERH_PlayerDataKinds bitmask. */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FRH_OnPlayerDataChangedDynamic, URH_PlayerInfoV2*, Player, int32, Kinds);

/**
 * @brief PlayerInfo V2: the handle for one player, by UUID, created by URH_PlayerDirectory. Holds the data the
 * directory has fetched for the player and the state of each kind.
 *
 * Reads never block and never return null: data not yet fetched reads as defaults, and a failed refresh keeps the last
 * good value. Binding OnDataChanged does not start any fetch or poll; use URH_PlayerDirectory::Request or Watch.
 */
UCLASS(BlueprintType, Transient)
class RALLYHEREINTEGRATION_API URH_PlayerInfoV2 : public UObject
{
	GENERATED_BODY()

public:
	/** @brief Sets the player; called once by the directory. */
	virtual void InitializeForPlayer(const FGuid& InPlayerUuid);

	/** @brief The player's UUID. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2")
	const FGuid& GetPlayerUuid() const { return PlayerUuid; }

	/** @brief The directory that owns this handle. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2")
	URH_PlayerDirectory* GetDirectory() const;

	/** @brief State of one kind (the lowest bit if several are given). */
	const FRH_PlayerDataState& GetState(ERH_PlayerDataKinds Kind) const;
	/** @brief State of one kind (the lowest bit if several are given). */
	UFUNCTION(BlueprintPure, Category = "Player Info V2", Meta = (DisplayName = "Get Data State"))
	FRH_PlayerDataState BLUEPRINT_GetState(UPARAM(Meta = (Bitmask, BitmaskEnum = "/Script/RallyHereIntegration.ERH_PlayerDataKinds")) int32 Kind) const { return GetState(RH_PlayerData::KindsFromMask(Kind)); }

	/** @brief True if every given kind holds a good value (possibly from before a failure). */
	bool HasData(ERH_PlayerDataKinds Kinds) const;
	/** @brief True if every given kind holds a good value (possibly from before a failure). */
	UFUNCTION(BlueprintPure, Category = "Player Info V2", Meta = (DisplayName = "Has Data"))
	bool BLUEPRINT_HasData(UPARAM(Meta = (Bitmask, BitmaskEnum = "/Script/RallyHereIntegration.ERH_PlayerDataKinds")) int32 Kinds) const { return HasData(RH_PlayerData::KindsFromMask(Kinds)); }

	// Presence

	/** @brief Presence and its state. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Presence")
	const FRH_PlayerPresenceData& GetPresenceData() const { return PresenceData; }

	/** @brief The online status from presence; Offline until presence is known. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Presence")
	ERHAPI_OnlineStatus GetOnlineStatus() const;

	// Linked platforms and display name

	/** @brief Linked platforms and their state. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Linked Platforms")
	const FRH_PlayerLinkedPlatformsData& GetLinkedPlatformsData() const { return LinkedPlatformsData; }

	/** @brief The linked platform ids (entries without a platform user id are skipped). */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Linked Platforms")
	TArray<FRH_PlayerPlatformId> GetPlatformIds() const;

	/**
	 * @brief The display name, as V1's URH_PlayerInfo derives it: the name on the linked platform of PreferredPlatform
	 * (Anon: the platform the player is logged in on), else on the first linked platform. Falls back to the presence
	 * display name. Empty if none is known. Not sanitized.
	 */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Display Name")
	FString GetDisplayName(ERHAPI_Platform PreferredPlatform = ERHAPI_Platform::Anon) const;

	/** @brief True if GetDisplayName would return a name. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Display Name")
	bool HasDisplayName() const { return !GetDisplayName().IsEmpty(); }

	/**
	 * @brief The platform the player is logged in on: from the directory's credentials if they are this player's,
	 * else from presence. Anon if unknown.
	 */
	UFUNCTION(BlueprintPure, Category = "Player Info V2")
	ERHAPI_Platform GetLoggedInPlatform() const;

	// Inventory (subobject, created on first use)

	/** @brief The inventory, or null if it was never requested. Use URH_PlayerDirectory::Request/Watch with Inventory to fill it. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Inventory")
	URH_PlayerInventoryV2* GetInventory() const;

	/** @brief The inventory, created if needed (empty until fetched). */
	UFUNCTION(BlueprintCallable, Category = "Player Info V2|Inventory")
	URH_PlayerInventoryV2* GetOrCreateInventory();

	// Notifications (subobject, only where streaming happens)

	/** @brief The notification stream, or null if this player does not stream (only logged-in local players do). */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Notifications")
	URH_PlayerNotificationsV2* GetNotifications() const;

	/** @brief The notification stream, created if needed; the directory calls this when it starts streaming. */
	URH_PlayerNotificationsV2* GetOrCreateNotifications();

	// Sessions

	/** @brief The sessions the player is a member of, and their state. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Sessions")
	const FRH_PlayerSessionsData& GetSessionsData() const { return SessionsData; }

	// Recently played with

	/** @brief The players this player recently played with, and their state. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Recently Played")
	const FRH_PlayerRecentlyPlayedData& GetRecentlyPlayedData() const { return RecentlyPlayedData; }

	/** @brief The UUIDs of the players this player recently played with, in the order the API gave them. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Recently Played")
	TArray<FGuid> GetRecentlyPlayedPlayerUuids() const;

	// Deserter

	/** @brief Deserter statuses and their state. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Deserter")
	const FRH_PlayerDeserterData& GetDeserterData() const { return DeserterData; }

	/** @brief The deserter status for a deserter id, if held. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Deserter")
	bool FindDeserterStatus(const FString& DeserterId, FRHAPI_PlayerDeserterStatus& OutStatus) const;

	/** @brief True if any held deserter status is set (fail forward: false until known). */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Deserter")
	bool IsDeserter() const;

	// Rankings

	/** @brief Rankings and their state. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Rankings")
	const FRH_PlayerRankingsData& GetRankingsData() const { return RankingsData; }

	/** @brief The ranking for a rank id, if held. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Rankings")
	bool FindRanking(const FString& RankId, FRHAPI_PlayerRankResponseV2& OutRanking) const;

	// Settings (subobject, created on first use; cached per viewer)

	/** @brief The settings, or null if they were never requested. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Settings")
	URH_PlayerSettingsV2* GetSettings() const;

	/** @brief The settings, created if needed (empty until read). */
	UFUNCTION(BlueprintCallable, Category = "Player Info V2|Settings")
	URH_PlayerSettingsV2* GetOrCreateSettings();

	// Matches (subobject, created on first use)

	/** @brief The match history, or null if it was never requested. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Matches")
	URH_PlayerMatchesV2* GetMatches() const;

	/** @brief The match history, created if needed (empty until read). */
	UFUNCTION(BlueprintCallable, Category = "Player Info V2|Matches")
	URH_PlayerMatchesV2* GetOrCreateMatches();

	// Reports (subobject, created on first use; cached per viewer)

	/** @brief The reports, or null if they were never requested. */
	UFUNCTION(BlueprintPure, Category = "Player Info V2|Reports")
	URH_PlayerReportsV2* GetReports() const;

	/** @brief The reports, created if needed (empty until read). */
	UFUNCTION(BlueprintCallable, Category = "Player Info V2|Reports")
	URH_PlayerReportsV2* GetOrCreateReports();

	// Change notification

	/** @brief Fired at most once per frame with every kind that changed. Binding does not start a fetch or poll. */
	FRH_OnPlayerDataChangedNative OnDataChanged;

	/** @brief Fired at most once per frame with every kind that changed (bitmask). Binding does not start a fetch or poll. */
	UPROPERTY(BlueprintAssignable, Category = "Player Info V2", Meta = (DisplayName = "On Data Changed"))
	FRH_OnPlayerDataChangedDynamic BLUEPRINT_OnDataChanged;

	// Writes, for fetchers (C++ only)

	/** @brief Marks a request as started for the kinds. */
	void BeginFetch(ERH_PlayerDataKinds Kinds);
	/** @brief Records the outcome of a request for the kinds; a failure keeps the value. */
	void CompleteFetch(ERH_PlayerDataKinds Kinds, bool bSuccess, const FRH_ErrorInfo& ErrorInfo = FRH_ErrorInfo(), const FString& ErrorMessage = FString());
	/** @brief Stores a new presence (with its ETag); queues a change if it differs. */
	void SetPresence(const FRHAPI_PlayerPresence& InPresence, const FString& InETag);
	/** @brief Stores new linked platforms; queues a change (LinkedPlatforms and DisplayName) if they differ. */
	void SetLinkedPlatforms(const FRHAPI_PlayerLinkedPortalsResponse& InLinkedPlatforms);
	/** @brief Stores new sessions (with their ETag); queues a change if they differ. */
	void SetSessions(const FRHAPI_PlayerSessions& InSessions, const FString& InETag);
	/** @brief Stores new recently played players (with their ETag); queues a change if they differ. */
	void SetRecentlyPlayed(const FRHAPI_RecentlyPlayedWithResponse& InRecentlyPlayed, const FString& InETag);
	/** @brief Stores new deserter statuses; queues a change if they differ. */
	void SetDeserter(const FRHAPI_AllPlayerDeserterStatuses& InDeserter);
	/** @brief Stores new rankings; queues a change if they differ. */
	void SetRankings(const FRHAPI_PlayerRankRequestResponseV2& InRankings);
	/** @brief Marks kinds stale (a notification said they changed): the next request fetches them whatever their age. */
	void MarkStale(ERH_PlayerDataKinds Kinds);
	/** @brief Queues OnDataChanged for the kinds; it fires on the next tick. */
	void QueueChanged(ERH_PlayerDataKinds Kinds);
	/** @brief Fires OnDataChanged with the queued kinds, if any; called by the directory. */
	void FlushChanged();
	/** @brief The kinds queued for the next OnDataChanged. */
	ERH_PlayerDataKinds GetPendingChanged() const { return PendingChanged; }

protected:
	/** @brief Mutable state of one kind (the lowest bit). DisplayName shares the LinkedPlatforms state. */
	FRH_PlayerDataState& GetMutableState(ERH_PlayerDataKinds Kind);
	/** @brief Kinds that share the state of Kind (DisplayName with LinkedPlatforms). */
	static ERH_PlayerDataKinds GetKindsSharingState(ERH_PlayerDataKinds Kind);

	/** @brief The player. */
	UPROPERTY(VisibleInstanceOnly, Category = "Player Info V2")
	FGuid PlayerUuid;

	/** @brief Presence. */
	UPROPERTY(VisibleInstanceOnly, Category = "Player Info V2")
	FRH_PlayerPresenceData PresenceData;

	/** @brief Linked platforms (and display name). */
	UPROPERTY(VisibleInstanceOnly, Category = "Player Info V2")
	FRH_PlayerLinkedPlatformsData LinkedPlatformsData;

	/** @brief Inventory, created on first use. */
	UPROPERTY(Transient, VisibleInstanceOnly, Category = "Player Info V2")
	TObjectPtr<URH_PlayerInventoryV2> Inventory;

	/** @brief Notification stream, created where streaming happens. */
	UPROPERTY(Transient, VisibleInstanceOnly, Category = "Player Info V2")
	TObjectPtr<URH_PlayerNotificationsV2> Notifications;

	/** @brief Sessions. */
	UPROPERTY(VisibleInstanceOnly, Category = "Player Info V2")
	FRH_PlayerSessionsData SessionsData;

	/** @brief Recently played with. */
	UPROPERTY(VisibleInstanceOnly, Category = "Player Info V2")
	FRH_PlayerRecentlyPlayedData RecentlyPlayedData;

	/** @brief Deserter statuses. */
	UPROPERTY(VisibleInstanceOnly, Category = "Player Info V2")
	FRH_PlayerDeserterData DeserterData;

	/** @brief Rankings. */
	UPROPERTY(VisibleInstanceOnly, Category = "Player Info V2")
	FRH_PlayerRankingsData RankingsData;

	/** @brief Settings, created on first use. */
	UPROPERTY(Transient, VisibleInstanceOnly, Category = "Player Info V2")
	TObjectPtr<URH_PlayerSettingsV2> Settings;

	/** @brief Match history, created on first use. */
	UPROPERTY(Transient, VisibleInstanceOnly, Category = "Player Info V2")
	TObjectPtr<URH_PlayerMatchesV2> Matches;

	/** @brief Reports, created on first use. */
	UPROPERTY(Transient, VisibleInstanceOnly, Category = "Player Info V2")
	TObjectPtr<URH_PlayerReportsV2> Reports;

	/** @brief States of kinds without a data struct of their own yet, by kind bit. */
	TMap<uint32, FRH_PlayerDataState> OtherStates;

	/** @brief Kinds changed since the last OnDataChanged. */
	ERH_PlayerDataKinds PendingChanged = ERH_PlayerDataKinds::None;
};

/** @} */
