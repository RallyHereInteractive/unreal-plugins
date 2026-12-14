// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"
#include "UObject/Object.h"
#include "RH_Common.h"
#include "RH_PlayerDataTypes.h"
#include "Common/RH_Future.h"
#include "Common/RH_AsyncWeb.h"
#include "SettingsAPI.h"
#include "SettingData.h"
#include "SetSinglePlayerSettingRequest.h"

#include "RH_PlayerSettingsV2.generated.h"

class URH_PlayerInfoV2;
class URH_PlayerDirectory;

/** @addtogroup PlayerInfoV2
 *  @{
 */

/**
 * @brief The settings of one setting type held for a player, as one viewer sees them.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerSettingsTypeData
{
	GENERATED_BODY()

	/** @brief Settings held, by key. A key read and not found is absent. */
	UPROPERTY(BlueprintReadOnly, Category = "Settings V2")
	TMap<FString, FRHAPI_SettingData> Settings;

	/** @brief UTC time every key of the type was last read together (zero if the type was only read by key). */
	UPROPERTY(BlueprintReadOnly, Category = "Settings V2")
	FDateTime LastFullRead = FDateTime(0);

	/** @brief UTC time each key was last read or written on its own (or as part of a key list). */
	UPROPERTY(BlueprintReadOnly, Category = "Settings V2")
	TMap<FString, FDateTime> KeyLastRead;
};

/**
 * @brief The settings of a player as one viewer sees them. Settings can be private, so what can be read depends on
 * who asks; each viewer (the player whose credentials read them, zero for credentials without a player) has its own.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerSettingsView
{
	GENERATED_BODY()

	/** @brief The viewer (zero: credentials without a player, such as a server's). */
	UPROPERTY(BlueprintReadOnly, Category = "Settings V2")
	FGuid ViewerUuid;

	/** @brief State of the Settings kind (directory requests and watches) for this viewer. */
	UPROPERTY(BlueprintReadOnly, Category = "Settings V2")
	FRH_PlayerDataState State;

	/** @brief Settings by setting type. */
	UPROPERTY(BlueprintReadOnly, Category = "Settings V2")
	TMap<FString, FRH_PlayerSettingsTypeData> Types;
};

/**
 * @brief The outcome of a settings read or write.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerSettingsResult
{
	GENERATED_BODY()

	/** @brief True if the call succeeded (or the cache was fresh enough). A read of a key that is not set succeeds without it. */
	UPROPERTY(BlueprintReadOnly, Category = "Settings V2")
	bool bSuccess = false;

	/** @brief The player whose settings these are. */
	UPROPERTY(BlueprintReadOnly, Category = "Settings V2")
	FGuid PlayerUuid;

	/** @brief The viewer the call was made as (zero: credentials without a player). */
	UPROPERTY(BlueprintReadOnly, Category = "Settings V2")
	FGuid ViewerUuid;

	/** @brief The setting type. */
	UPROPERTY(BlueprintReadOnly, Category = "Settings V2")
	FString SettingTypeId;

	/** @brief Reads: the settings found, by key. Writes: the settings the server reports as updated. Empty for deletes. */
	UPROPERTY(BlueprintReadOnly, Category = "Settings V2")
	TMap<FString, FRHAPI_SettingData> Settings;

	/** @brief Error of the failed call, if the failure came from the API. */
	UPROPERTY(BlueprintReadOnly, Category = "Settings V2")
	FRH_ErrorInfo ErrorInfo;

	/** @brief Description of the failure. */
	UPROPERTY(BlueprintReadOnly, Category = "Settings V2")
	FString ErrorMessage;
};

/** Completion of a URH_PlayerSettingsV2 read or write */
DECLARE_DELEGATE_OneParam(FRH_OnPlayerSettingsCompleteDelegate, const FRH_PlayerSettingsResult& /*Result*/);
/** Completion of a URH_PlayerSettingsV2 read or write (Blueprint) */
DECLARE_DYNAMIC_DELEGATE_OneParam(FRH_OnPlayerSettingsCompleteDynamicDelegate, const FRH_PlayerSettingsResult&, Result);
/** Settings held for a player changed for a viewer (read, written or deleted keys whose value changed). */
DECLARE_MULTICAST_DELEGATE_FourParams(FRH_OnPlayerSettingsChangedNative, URH_PlayerInfoV2* /*Player*/, const FGuid& /*ViewerUuid*/, const FString& /*SettingTypeId*/, const TArray<FString>& /*Keys*/);
/** Settings held for a player changed for a viewer (Blueprint). */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_FourParams(FRH_OnPlayerSettingsChangedDynamic, URH_PlayerInfoV2*, Player, const FGuid&, ViewerUuid, const FString&, SettingTypeId, const TArray<FString>&, Keys);

/**
 * @brief Settings V2: the settings of one player (Settings API, by player UUID). A subobject of the player's handle
 * (URH_PlayerInfoV2), created on first use. Mirrors V1's URH_PlayerSettings: per-key and per-type reads, writes with
 * ETag version checks (If-Match), deletes.
 *
 * Cached per viewer: the credentials used decide what can be read, so each viewer has its own cache and state. Calls
 * use Options.AuthContext if set, else the credentials the directory resolves for the player (the player's own when
 * registered, else the game instance's); never LocalPlayers[0]. Reads without a viewer argument read the cache of the
 * viewer those default credentials stand for.
 *
 * Requesting or watching ERH_PlayerDataKinds::Settings refreshes, for the viewer, the directory's SettingsTypeIds plus
 * every type and key already read.
 */
UCLASS(BlueprintType, Transient)
class RALLYHEREINTEGRATION_API URH_PlayerSettingsV2 : public UObject
{
	GENERATED_BODY()

public:
	typedef RallyHereAPI::Traits_GetSinglePlayerUuidSetting TGetSetting;
	typedef RallyHereAPI::Traits_GetAllPlayerUuidSettingsForSettingType TGetSettings;
	typedef RallyHereAPI::Traits_SetSinglePlayerUuidSetting TSetSetting;
	typedef RallyHereAPI::Traits_DeleteSinglePlayerUuidSetting TDeleteSetting;

	/** @brief The handle these settings belong to. */
	UFUNCTION(BlueprintPure, Category = "Settings V2")
	URH_PlayerInfoV2* GetPlayer() const;

	/** @brief The player's UUID. */
	FGuid GetPlayerUuid() const;

	/** @brief The viewer of the default credentials (those the directory resolves for this player). */
	UFUNCTION(BlueprintPure, Category = "Settings V2")
	FGuid GetDefaultViewerUuid() const;

	/** @brief State of the Settings kind for the default viewer. */
	UFUNCTION(BlueprintPure, Category = "Settings V2")
	const FRH_PlayerDataState& GetState() const;

	/** @brief State of the Settings kind for a viewer (Unknown if that viewer never requested it). */
	const FRH_PlayerDataState& GetStateForViewer(const FGuid& ViewerUuid) const;

	/** @brief Every viewer's cache, for the debug tool. */
	const TMap<FGuid, FRH_PlayerSettingsView>& GetViews() const { return Views; }

	/** @brief A viewer's cache, or null. */
	const FRH_PlayerSettingsView* FindView(const FGuid& ViewerUuid) const { return Views.Find(ViewerUuid); }

	// Cached reads (no call)

	/** @brief A held setting for the default viewer. */
	UFUNCTION(BlueprintPure, Category = "Settings V2")
	bool GetCachedSetting(const FString& SettingTypeId, const FString& Key, FRHAPI_SettingData& OutSetting) const;

	/** @brief A held setting for a viewer. */
	bool GetCachedSettingForViewer(const FGuid& ViewerUuid, const FString& SettingTypeId, const FString& Key, FRHAPI_SettingData& OutSetting) const;

	/** @brief Every held setting of a type for the default viewer, by key. */
	UFUNCTION(BlueprintPure, Category = "Settings V2")
	TMap<FString, FRHAPI_SettingData> GetCachedSettings(const FString& SettingTypeId) const;

	/**
	 * @brief A version check that makes a write fail if the setting changed since it was read: If-Match with the held
	 * setting's ETag (default viewer). Empty (no check) if the setting is not held or has no ETag.
	 */
	UFUNCTION(BlueprintPure, Category = "Settings V2")
	FRH_ObjectVersionCheck MakeIfMatch(const FString& SettingTypeId, const FString& Key) const;

	// Reads

	/**
	 * @brief Reads settings of a type: the given keys, or every key if Keys is empty. Served from the viewer's cache if
	 * fresh per Options (MaxAge, bForce); keys asked for and not found are absent from the result and the cache.
	 * Identical reads in flight are merged.
	 */
	TFuture<FRH_PlayerSettingsResult> GetSettingsAsync(const FString& SettingTypeId, const TArray<FString>& Keys, const FRH_PlayerRequestOptions& Options = FRH_PlayerRequestOptions());
	/** @brief As GetSettingsAsync, with a delegate. */
	void GetSettings(const FString& SettingTypeId, const TArray<FString>& Keys, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDelegate& OnComplete);
	/** @brief Reads settings of a type (every key if Keys is empty). */
	UFUNCTION(BlueprintCallable, Category = "Settings V2", Meta = (DisplayName = "Get Settings", AutoCreateRefTerm = "Keys,Options,OnComplete"))
	void BLUEPRINT_GetSettings(const FString& SettingTypeId, const TArray<FString>& Keys, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDynamicDelegate& OnComplete);

	/** @brief Reads one setting with the single-key call. A key that is not set succeeds without a value. */
	TFuture<FRH_PlayerSettingsResult> GetSettingAsync(const FString& SettingTypeId, const FString& Key, const FRH_PlayerRequestOptions& Options = FRH_PlayerRequestOptions());
	/** @brief As GetSettingAsync, with a delegate. */
	void GetSetting(const FString& SettingTypeId, const FString& Key, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDelegate& OnComplete);
	/** @brief Reads one setting. */
	UFUNCTION(BlueprintCallable, Category = "Settings V2", Meta = (DisplayName = "Get Setting", AutoCreateRefTerm = "Options,OnComplete"))
	void BLUEPRINT_GetSetting(const FString& SettingTypeId, const FString& Key, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDynamicDelegate& OnComplete);

	// Writes

	/**
	 * @brief Writes one setting. VersionCheck is applied as V1 does (If-Match from MakeIfMatch makes the write fail if
	 * the setting changed since it was read). The settings the server reports as updated replace the viewer's cache;
	 * other viewers' copies of those keys are re-read on their next request.
	 */
	TFuture<FRH_PlayerSettingsResult> SetSettingAsync(const FString& SettingTypeId, const FString& Key, const FRHAPI_SetSinglePlayerSettingRequest& Document, const FRH_ObjectVersionCheck& VersionCheck = FRH_ObjectVersionCheck(), const FRH_PlayerRequestOptions& Options = FRH_PlayerRequestOptions());
	/** @brief As SetSettingAsync, with a delegate. */
	void SetSetting(const FString& SettingTypeId, const FString& Key, const FRHAPI_SetSinglePlayerSettingRequest& Document, const FRH_ObjectVersionCheck& VersionCheck, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDelegate& OnComplete);
	/** @brief Writes one setting, with an optional version check. */
	UFUNCTION(BlueprintCallable, Category = "Settings V2", Meta = (DisplayName = "Set Setting", AutoCreateRefTerm = "VersionCheck,Options,OnComplete"))
	void BLUEPRINT_SetSetting(const FString& SettingTypeId, const FString& Key, const FRHAPI_SetSinglePlayerSettingRequest& Document, const FRH_ObjectVersionCheck& VersionCheck, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDynamicDelegate& OnComplete);

	/** @brief Deletes one setting. A setting that is already gone succeeds. */
	TFuture<FRH_PlayerSettingsResult> DeleteSettingAsync(const FString& SettingTypeId, const FString& Key, const FRH_ObjectVersionCheck& VersionCheck = FRH_ObjectVersionCheck(), const FRH_PlayerRequestOptions& Options = FRH_PlayerRequestOptions());
	/** @brief As DeleteSettingAsync, with a delegate. */
	void DeleteSetting(const FString& SettingTypeId, const FString& Key, const FRH_ObjectVersionCheck& VersionCheck, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDelegate& OnComplete);
	/** @brief Deletes one setting, with an optional version check. */
	UFUNCTION(BlueprintCallable, Category = "Settings V2", Meta = (DisplayName = "Delete Setting", AutoCreateRefTerm = "VersionCheck,Options,OnComplete"))
	void BLUEPRINT_DeleteSetting(const FString& SettingTypeId, const FString& Key, const FRH_ObjectVersionCheck& VersionCheck, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDynamicDelegate& OnComplete);

	// Events

	/** @brief Fired when held settings change (values read, written or deleted that differ from the cache). */
	FRH_OnPlayerSettingsChangedNative OnSettingsChanged;
	/** @brief Fired when held settings change. */
	UPROPERTY(BlueprintAssignable, Category = "Settings V2", Meta = (DisplayName = "On Settings Changed"))
	FRH_OnPlayerSettingsChangedDynamic BLUEPRINT_OnSettingsChanged;

	// For the fetcher and the handle (C++ only)

	/** @brief The Settings kind's refresh for the viewer of AuthContext; the fetcher records the state. */
	TFuture<FRH_PlayerFetchResult> RefreshForFetch(const FAuthContextPtr& AuthContext);
	/** @brief Marks the Settings kind as being fetched for a viewer. */
	void BeginViewFetch(const FGuid& ViewerUuid);
	/** @brief Records the outcome of the Settings kind's fetch for a viewer. */
	void CompleteViewFetch(const FGuid& ViewerUuid, bool bSuccess, const FRH_ErrorInfo& ErrorInfo, const FString& ErrorMessage);
	/** @brief Marks every viewer's state stale (the handle's MarkStale). */
	void MarkAllViewsStale();

protected:
	using FResultGuard = RH::FutureDetail::TPromiseGuard<FRH_PlayerSettingsResult>;

	URH_PlayerDirectory* GetDirectory() const;
	/** @brief Options.AuthContext, else the credentials the directory resolves for the player. */
	FAuthContextPtr ResolveAuthContext(const FRH_PlayerRequestOptions& Options) const;

	/** @brief True (with the cached settings in OutResult) if the viewer's cache answers the read per MaxAge. */
	bool TryGetFresh(const FGuid& ViewerUuid, const FString& SettingTypeId, const TArray<FString>& Keys, const FTimespan& MaxAge, FRH_PlayerSettingsResult& OutResult) const;

	/** @brief Reads from the API (merging identical reads in flight) and applies the result to the viewer's cache. */
	TFuture<FRH_PlayerSettingsResult> ReadSettings(const FAuthContextPtr& AuthContext, const FString& SettingTypeId, const TArray<FString>& Keys, bool bSingleKey);
	TFuture<FRH_PlayerSettingsResult> CallGetSetting(const FAuthContextPtr& AuthContext, const FString& SettingTypeId, const FString& Key);
	TFuture<FRH_PlayerSettingsResult> CallGetSettings(const FAuthContextPtr& AuthContext, const FString& SettingTypeId, const TArray<FString>& Keys);

	/** @brief Applies a read: every key of the type (bAllKeys) or Keys only (keys missing from Content are removed). */
	void ApplyRead(const FGuid& ViewerUuid, const FString& SettingTypeId, bool bAllKeys, const TArray<FString>& Keys, const TMap<FString, FRHAPI_SettingData>& Content);
	/** @brief Applies settings the server reports as written, and has other viewers re-read them. */
	void ApplyWrite(const FGuid& ViewerUuid, const FString& SettingTypeId, const TMap<FString, FRHAPI_SettingData>& Content);
	/** @brief Applies a delete, and has other viewers re-read the key. */
	void ApplyDelete(const FGuid& ViewerUuid, const FString& SettingTypeId, const FString& Key);
	/** @brief Other viewers' copies of the keys go out of date: their next read fetches them. */
	void InvalidateOtherViews(const FGuid& ViewerUuid, const FString& SettingTypeId, const TArray<FString>& Keys);
	/** @brief Queues the handle's OnDataChanged and fires OnSettingsChanged. */
	void NotifyChanged(const FGuid& ViewerUuid, const FString& SettingTypeId, const TArray<FString>& Keys);

	/** @brief Settings by viewer. */
	UPROPERTY(VisibleInstanceOnly, Category = "Settings V2")
	TMap<FGuid, FRH_PlayerSettingsView> Views;

	/** @brief Reads in flight, by viewer, type, call and keys; waiters complete together. */
	TMap<FString, TArray<TSharedRef<FResultGuard>>> PendingReads;
};

/** @} */
