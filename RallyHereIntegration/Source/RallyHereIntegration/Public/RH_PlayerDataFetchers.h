// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "RH_PlayerDataTypes.h"
#include "Common/RH_Future.h"

class URH_PlayerDirectory;
class URH_PlayerInfoV2;

/** @addtogroup PlayerInfoV2
 *  @{
 */

/**
 * @brief Fetches one kind of player data (one API) for the player directory. One instance per kind per directory.
 *
 * The base class does the bookkeeping every kind needs:
 * - a request for data that is fresh enough (FRH_PlayerRequestOptions::MaxAge, unless bForce) completes at once;
 * - at most one call in flight per player (per player and viewer for kinds that depend on who asks): a request for a
 *   player already being fetched joins that call;
 * - at most GetMaxConcurrent() calls in flight; the rest wait in a queue, first come first served;
 * - the handle's state (Fetching, Valid, Failed, times, errors) is updated around each call.
 * A kind implements StartFetch: make the call, store the data on the handle, report success or failure.
 */
class RALLYHEREINTEGRATION_API FRH_PlayerDataFetcher : public TSharedFromThis<FRH_PlayerDataFetcher>
{
public:
	/**
	 * @param InDirectory The owning directory.
	 * @param InStateKind The kind whose state on the handle this fetcher keeps (a single bit).
	 * @param InServedKinds Every kind this fetcher satisfies (includes InStateKind).
	 */
	FRH_PlayerDataFetcher(URH_PlayerDirectory* InDirectory, ERH_PlayerDataKinds InStateKind, ERH_PlayerDataKinds InServedKinds);
	virtual ~FRH_PlayerDataFetcher();

	/** The kind whose state this fetcher keeps */
	ERH_PlayerDataKinds GetStateKind() const { return StateKind; }
	/** Every kind this fetcher satisfies */
	ERH_PlayerDataKinds GetServedKinds() const { return ServedKinds; }

	/**
	 * Requests the data for a player. The future completes when the data is current per Options, or the fetch failed.
	 * @param Player The player's handle.
	 * @param RequestedKinds The kinds the caller asked for that this fetcher serves; reported in the result.
	 * @param Options MaxAge and bForce are honoured here.
	 * @param AuthContext The credentials to use (already resolved: Options.AuthContext or the directory's).
	 */
	TFuture<FRH_PlayerFetchResult> Request(URH_PlayerInfoV2* Player, ERH_PlayerDataKinds RequestedKinds, const FRH_PlayerRequestOptions& Options, const FAuthContextPtr& AuthContext);

	/** True if a call for the player (for any viewer) is in flight or queued */
	bool IsPending(const FGuid& PlayerUuid) const;
	/** True if a call for the player for a viewer is in flight or queued (the viewer is ignored by viewer-independent kinds) */
	bool IsPendingForViewer(const FGuid& PlayerUuid, const FGuid& ViewerUuid) const;
	/** Number of calls in flight */
	int32 GetNumInFlight() const { return NumInFlight; }
	/** Number of players waiting for a free slot */
	int32 GetNumQueued() const { return Queue.Num(); }

	/** Fails every pending request; called when the directory shuts down. */
	virtual void Shutdown();

	/**
	 * True if the data depends on who asks (content or access): requests are then cached, merged and timed per viewer
	 * (RH_PlayerData::GetViewerUuid of the credentials), and the kind keeps a state per viewer.
	 */
	virtual bool IsViewerDependent() const { return false; }

	/** The viewer key used for a request with these credentials: zero unless IsViewerDependent. */
	FGuid GetViewerKey(const FAuthContextPtr& AuthContext) const;

protected:
	/** The state that decides whether a request is fresh enough; the handle's state of the kind by default. */
	virtual const FRH_PlayerDataState& GetRequestState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid) const;
	/** Records the start of a call; marks the handle's kinds as fetching by default. */
	virtual void BeginState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid);
	/** Records the outcome of a call; records it on the handle's kinds by default. */
	virtual void CompleteState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid, bool bSuccess, const FRH_ErrorInfo& ErrorInfo, const FString& ErrorMessage);

	/**
	 * Starts the call for a player. The returned future must complete (RH::CallAPI and RH::Then guarantee this, even
	 * if the call cannot be started). Store the data on the handle before completing with success; the base class
	 * records the outcome in the handle's state afterwards. Kinds in the result are ignored (the base sets them).
	 */
	virtual TFuture<FRH_PlayerFetchResult> StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext) = 0;

	/** Most calls in flight at once; from the directory's config by default. */
	virtual int32 GetMaxConcurrent() const;

	/** The owning directory, or null if it is gone */
	URH_PlayerDirectory* GetDirectory() const { return Directory.Get(); }

	/** Helper for StartFetch: a future already completed with Result. */
	static TFuture<FRH_PlayerFetchResult> MakeReadyResult(FRH_PlayerFetchResult&& Result);

private:
	using FWaiter = TPair<TSharedRef<RH::FutureDetail::TPromiseGuard<FRH_PlayerFetchResult>>, ERH_PlayerDataKinds>;

	struct FEntryKey
	{
		FGuid PlayerUuid;
		/** Zero for viewer-independent kinds */
		FGuid ViewerUuid;

		bool operator==(const FEntryKey& Other) const { return PlayerUuid == Other.PlayerUuid && ViewerUuid == Other.ViewerUuid; }
		friend uint32 GetTypeHash(const FEntryKey& Key) { return HashCombine(GetTypeHash(Key.PlayerUuid), GetTypeHash(Key.ViewerUuid)); }
	};

	struct FEntry
	{
		TArray<FWaiter> Waiters;
		FAuthContextPtr AuthContext;
		bool bInFlight = false;
	};

	void Start(const FEntryKey& Key);
	void OnFetchComplete(const FEntryKey& Key, FRH_PlayerFetchResult Result);
	void PumpQueue();
	static void Fulfil(TArray<FWaiter>& Waiters, const FRH_PlayerFetchResult& Result);

	TWeakObjectPtr<URH_PlayerDirectory> Directory;
	ERH_PlayerDataKinds StateKind;
	ERH_PlayerDataKinds ServedKinds;

	TMap<FEntryKey, FEntry> Entries;
	TArray<FEntryKey> Queue;
	int32 NumInFlight = 0;
};

/**
 * @brief Presence (GetPlayerPresencePublicByUuid). Sends the held ETag as If-None-Match; a 304 keeps the value.
 */
class RALLYHEREINTEGRATION_API FRH_PlayerPresenceFetcher : public FRH_PlayerDataFetcher
{
public:
	explicit FRH_PlayerPresenceFetcher(URH_PlayerDirectory* InDirectory);

protected:
	virtual TFuture<FRH_PlayerFetchResult> StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext) override;
};

/**
 * @brief Linked platforms and display name (GetPlayerLinks). Also records platform id to player links in the directory.
 */
class RALLYHEREINTEGRATION_API FRH_PlayerLinkedPlatformsFetcher : public FRH_PlayerDataFetcher
{
public:
	explicit FRH_PlayerLinkedPlatformsFetcher(URH_PlayerDirectory* InDirectory);

protected:
	virtual TFuture<FRH_PlayerFetchResult> StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext) override;
};

/**
 * @brief Inventory (GetPlayerInventoryUuid, v2 by player UUID): the full inventory. Creates the handle's
 * URH_PlayerInventoryV2 and fills it; orders and per-item re-reads are made by the inventory itself.
 */
class RALLYHEREINTEGRATION_API FRH_PlayerInventoryFetcher : public FRH_PlayerDataFetcher
{
public:
	explicit FRH_PlayerInventoryFetcher(URH_PlayerDirectory* InDirectory);

protected:
	virtual TFuture<FRH_PlayerFetchResult> StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext) override;
};

/**
 * @brief Sessions (GetPlayerSessionsByUuid). Sends the held ETag as If-None-Match; a 304 keeps the value.
 */
class RALLYHEREINTEGRATION_API FRH_PlayerSessionsFetcher : public FRH_PlayerDataFetcher
{
public:
	explicit FRH_PlayerSessionsFetcher(URH_PlayerDirectory* InDirectory);

protected:
	virtual TFuture<FRH_PlayerFetchResult> StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext) override;
};

/**
 * @brief Recently played with (GetPlayerRecentlyPlayedWith). Sends the held ETag as If-None-Match; a 304 keeps the value.
 */
class RALLYHEREINTEGRATION_API FRH_PlayerRecentlyPlayedFetcher : public FRH_PlayerDataFetcher
{
public:
	explicit FRH_PlayerRecentlyPlayedFetcher(URH_PlayerDirectory* InDirectory);

protected:
	virtual TFuture<FRH_PlayerFetchResult> StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext) override;
};

/**
 * @brief Deserter statuses (GetAllPlayerDeserters).
 */
class RALLYHEREINTEGRATION_API FRH_PlayerDeserterFetcher : public FRH_PlayerDataFetcher
{
public:
	explicit FRH_PlayerDeserterFetcher(URH_PlayerDirectory* InDirectory);

protected:
	virtual TFuture<FRH_PlayerFetchResult> StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext) override;
};

/**
 * @brief Rankings (GetAllPlayerUuidRanksV2).
 */
class RALLYHEREINTEGRATION_API FRH_PlayerRankingsFetcher : public FRH_PlayerDataFetcher
{
public:
	explicit FRH_PlayerRankingsFetcher(URH_PlayerDirectory* InDirectory);

protected:
	virtual TFuture<FRH_PlayerFetchResult> StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext) override;
};

/**
 * @brief Settings: creates the handle's URH_PlayerSettingsV2 and refreshes, for the viewer, every setting type in the
 * directory's SettingsTypeIds plus every type (or key) already read. Viewer-dependent (settings can be private).
 */
class RALLYHEREINTEGRATION_API FRH_PlayerSettingsFetcher : public FRH_PlayerDataFetcher
{
public:
	explicit FRH_PlayerSettingsFetcher(URH_PlayerDirectory* InDirectory);

	virtual bool IsViewerDependent() const override { return true; }

protected:
	virtual TFuture<FRH_PlayerFetchResult> StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext) override;
	virtual const FRH_PlayerDataState& GetRequestState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid) const override;
	virtual void BeginState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid) override;
	virtual void CompleteState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid, bool bSuccess, const FRH_ErrorInfo& ErrorInfo, const FString& ErrorMessage) override;
};

/**
 * @brief Match history: creates the handle's URH_PlayerMatchesV2 and polls pages (GetPlayersMatches) within the page
 * limits of URH_IntegrationSettings (PlayerMatchesPageSize, PlayerMatchesMaxPageCount, PlayerMatchesMaxAge), as V1.
 */
class RALLYHEREINTEGRATION_API FRH_PlayerMatchesFetcher : public FRH_PlayerDataFetcher
{
public:
	explicit FRH_PlayerMatchesFetcher(URH_PlayerDirectory* InDirectory);

protected:
	virtual TFuture<FRH_PlayerFetchResult> StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext) override;
};

/**
 * @brief Reports: creates the handle's URH_PlayerReportsV2 and reads, for the viewer, the first page of reports the
 * player sent. Viewer-dependent (only the player and privileged credentials may read them).
 */
class RALLYHEREINTEGRATION_API FRH_PlayerReportsFetcher : public FRH_PlayerDataFetcher
{
public:
	explicit FRH_PlayerReportsFetcher(URH_PlayerDirectory* InDirectory);

	virtual bool IsViewerDependent() const override { return true; }

protected:
	virtual TFuture<FRH_PlayerFetchResult> StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext) override;
	virtual const FRH_PlayerDataState& GetRequestState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid) const override;
	virtual void BeginState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid) override;
	virtual void CompleteState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid, bool bSuccess, const FRH_ErrorInfo& ErrorInfo, const FString& ErrorMessage) override;
};

/** @} */
