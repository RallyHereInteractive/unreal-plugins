// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "Misc/DateTime.h"
#include "Misc/Guid.h"
#include "Misc/Timespan.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Serialization/JsonWriter.h"
#include "RH_Common.h"
#include "Common/RH_AsyncWeb.h"

#include "RH_PlayerDataTypes.generated.h"

/** @defgroup PlayerInfoV2 RallyHere Player Info V2
 *  @{
 */

/**
 * @brief The kinds of data the player directory can hold for a player. Bit flags; combine them to request several.
 * Not BlueprintType (Blueprint enums must be uint8 and there are more than eight kinds): Blueprints see it as an int32
 * bitmask with BitmaskEnum = "/Script/RallyHereIntegration.ERH_PlayerDataKinds".
 */
UENUM(Meta = (Bitflags, UseEnumValuesAsMaskValuesInEditor = "true"))
enum class ERH_PlayerDataKinds : uint32
{
	None = 0 UMETA(Hidden),
	/** Online status, message, platform and custom data (FRHAPI_PlayerPresence) */
	Presence = 1 << 0,
	/** The platforms linked to the player's account (FRHAPI_PlayerLinkedPortalsResponse) */
	LinkedPlatforms = 1 << 1,
	/** The display name; derived from the linked platforms, so it is fetched with them */
	DisplayName = 1 << 2,
	Inventory = 1 << 3,
	Notifications = 1 << 4,
	Settings = 1 << 5,
	Sessions = 1 << 6,
	RecentlyPlayed = 1 << 7,
	Deserter = 1 << 8,
	Rankings = 1 << 9,
	Matches = 1 << 10,
	Reports = 1 << 11,
	/** Every kind */
	All = 0x0FFF UMETA(Hidden),
};
ENUM_CLASS_FLAGS(ERH_PlayerDataKinds);

class URH_PlayerInfoV2;

/** Fired at most once per frame per player, with every kind that changed (value or status) since the last time. */
DECLARE_MULTICAST_DELEGATE_TwoParams(FRH_OnPlayerDataChangedNative, URH_PlayerInfoV2* /*Player*/, ERH_PlayerDataKinds /*Kinds*/);
/** Fired at most once per frame per player; Kinds is an ERH_PlayerDataKinds bitmask. */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FRH_OnPlayerDataChangedDynamic, URH_PlayerInfoV2*, Player, int32, Kinds);

namespace RH_PlayerData
{
	/** Converts a Blueprint bitmask to kinds, dropping unknown bits */
	FORCEINLINE ERH_PlayerDataKinds KindsFromMask(int32 Mask) { return static_cast<ERH_PlayerDataKinds>(static_cast<uint32>(Mask)) & ERH_PlayerDataKinds::All; }
	/** Converts kinds to a Blueprint bitmask */
	FORCEINLINE int32 KindsToMask(ERH_PlayerDataKinds Kinds) { return static_cast<int32>(static_cast<uint32>(Kinds)); }
	/** The lowest kind set in Kinds, or None */
	FORCEINLINE ERH_PlayerDataKinds FirstKind(ERH_PlayerDataKinds Kinds)
	{
		const uint32 Bits = static_cast<uint32>(Kinds);
		return static_cast<ERH_PlayerDataKinds>(Bits & (~Bits + 1));
	}
	/** Calls Func(Kind) for every single kind set in Kinds */
	template<typename FuncType>
	void ForEachKind(ERH_PlayerDataKinds Kinds, FuncType&& Func)
	{
		uint32 Bits = static_cast<uint32>(Kinds & ERH_PlayerDataKinds::All);
		while (Bits != 0)
		{
			const uint32 Lowest = Bits & (~Bits + 1);
			Func(static_cast<ERH_PlayerDataKinds>(Lowest));
			Bits &= ~Lowest;
		}
	}
	/** Names of the kinds set, separated by '|', for logs */
	RALLYHEREINTEGRATION_API FString KindsToString(ERH_PlayerDataKinds Kinds);

	/**
	 * The viewer that credentials stand for: the player they are logged in as, or zero for credentials without a player
	 * (server or client credentials) and for null or logged-out credentials. Data whose content or access depends on
	 * who asks (settings, reports) is cached per viewer.
	 */
	RALLYHEREINTEGRATION_API FGuid GetViewerUuid(const TSharedPtr<RallyHereAPI::FAuthContext>& AuthContext);

	/** A generated API model as JSON, to compare models (they have no operator==) */
	template<typename ModelType>
	FString ModelToJsonString(const ModelType& Model)
	{
		FString Out;
		TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
		Model.WriteJson(Writer);
		Writer->Close();
		return Out;
	}

	/** True if two generated API models write the same JSON */
	template<typename ModelType>
	bool ModelsEqual(const ModelType& A, const ModelType& B)
	{
		return ModelToJsonString(A) == ModelToJsonString(B);
	}
}

/**
 * @brief Where a kind of player data stands.
 */
UENUM(BlueprintType)
enum class ERH_PlayerDataStatus : uint8
{
	/** Never requested */
	Unknown,
	/** First request in flight; no value yet */
	Fetching,
	/** The last request succeeded */
	Valid,
	/** The last request failed; any earlier good value is kept (see bHasValue) */
	Failed,
};

/**
 * @brief The state of one kind of data for one player.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerDataState
{
	GENERATED_BODY()

	/** @brief Outcome of the last request. A refresh of a value that is already held does not go back to Fetching; see bRefreshing. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	ERH_PlayerDataStatus Status = ERH_PlayerDataStatus::Unknown;

	/** @brief True once a good value has been received; it is kept through later failures. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	bool bHasValue = false;

	/** @brief True while a request is in flight. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	bool bRefreshing = false;

	/** @brief UTC time of the last successful request (a not-modified answer counts). Zero if never. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FDateTime LastUpdated = FDateTime(0);

	/** @brief UTC time the last request was started. Zero if never. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FDateTime LastAttempted = FDateTime(0);

	/** @brief Error of the last failed request; cleared on success. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRH_ErrorInfo LastError;

	/** @brief Description of the last failure (for failures without an HTTP response, such as not logged in). */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FString LastErrorMessage;

	/** @brief True if a notification said the value changed since it was fetched; the next request fetches it whatever its age. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	bool bStale = false;

	/** @brief True if a good value is held, is not stale and was updated no longer than MaxAge ago. A zero MaxAge accepts any age. */
	bool IsFresh(const FTimespan& MaxAge) const
	{
		if (!bHasValue || bStale || Status != ERH_PlayerDataStatus::Valid)
		{
			return false;
		}
		if (MaxAge <= FTimespan::Zero())
		{
			return true;
		}
		return FDateTime::UtcNow() - LastUpdated <= MaxAge;
	}

	/** @brief Records the start of a request; true if the status changed (Unknown to Fetching). */
	bool BeginRequest(const FDateTime& Now)
	{
		LastAttempted = Now;
		bRefreshing = true;
		if (Status == ERH_PlayerDataStatus::Unknown)
		{
			Status = ERH_PlayerDataStatus::Fetching;
			return true;
		}
		return false;
	}

	/** @brief Records the outcome of a request; true if the status changed. A failure keeps the value (fail forward). */
	bool CompleteRequest(bool bSuccess, const FRH_ErrorInfo& ErrorInfo, const FString& ErrorMessage, const FDateTime& Now)
	{
		const ERH_PlayerDataStatus OldStatus = Status;
		bRefreshing = false;
		if (bSuccess)
		{
			Status = ERH_PlayerDataStatus::Valid;
			bHasValue = true;
			bStale = false;
			LastUpdated = Now;
			LastError = FRH_ErrorInfo();
			LastErrorMessage.Reset();
		}
		else
		{
			Status = ERH_PlayerDataStatus::Failed;
			LastError = ErrorInfo;
			LastErrorMessage = ErrorMessage;
		}
		return Status != OldStatus;
	}
};

/**
 * @brief Options for a request to the player directory.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerRequestOptions
{
	GENERATED_BODY()

	/** @brief Data updated no longer than this ago is served from the cache. Zero: any held value is used (fetch only if none). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Player Info V2")
	FTimespan MaxAge = FTimespan::Zero();

	/** @brief Fetch even if the cached value is fresh. A request already in flight is joined rather than repeated. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Player Info V2")
	bool bForce = false;

	/** @brief Credentials to use (C++ only, for example a split-screen player). Null: the game instance's. */
	TSharedPtr<RallyHereAPI::FAuthContext> AuthContext;
};

/**
 * @brief The outcome of fetching one or more kinds for one player.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerFetchResult
{
	GENERATED_BODY()

	/** @brief The player. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FGuid PlayerUuid;

	/** @brief The kinds this result covers (ERH_PlayerDataKinds bits). */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2", Meta = (Bitmask, BitmaskEnum = "/Script/RallyHereIntegration.ERH_PlayerDataKinds"))
	int32 Kinds = 0;

	/** @brief Whether the fetch succeeded (or the cache was fresh enough). */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	bool bSuccess = false;

	/** @brief Error of the failed call, if the failure came from the API. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRH_ErrorInfo ErrorInfo;

	/** @brief Description of the failure. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FString ErrorMessage;

	ERH_PlayerDataKinds GetKinds() const { return RH_PlayerData::KindsFromMask(Kinds); }
	void SetKinds(ERH_PlayerDataKinds InKinds) { Kinds = RH_PlayerData::KindsToMask(InKinds); }

	static FRH_PlayerFetchResult MakeSuccess(const FGuid& InPlayerUuid, ERH_PlayerDataKinds InKinds)
	{
		FRH_PlayerFetchResult Result;
		Result.PlayerUuid = InPlayerUuid;
		Result.SetKinds(InKinds);
		Result.bSuccess = true;
		return Result;
	}

	static FRH_PlayerFetchResult MakeFailure(const FGuid& InPlayerUuid, ERH_PlayerDataKinds InKinds, const FString& InMessage, const FRH_ErrorInfo& InErrorInfo = FRH_ErrorInfo())
	{
		FRH_PlayerFetchResult Result;
		Result.PlayerUuid = InPlayerUuid;
		Result.SetKinds(InKinds);
		Result.bSuccess = false;
		Result.ErrorInfo = InErrorInfo;
		Result.ErrorMessage = InMessage;
		return Result;
	}
};

/**
 * @brief The outcome of a directory request for several players and kinds. Completes once, after every part.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerRequestResult
{
	GENERATED_BODY()

	/** @brief True if every player and kind succeeded. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	bool bSuccess = false;

	/** @brief The players requested (invalid ids included, in request order, without duplicates). */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	TArray<FGuid> Players;

	/** @brief One entry per player and group of kinds that failed. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	TArray<FRH_PlayerFetchResult> Failures;

	/** @brief The kinds that failed for a player. */
	ERH_PlayerDataKinds GetFailedKinds(const FGuid& PlayerUuid) const
	{
		ERH_PlayerDataKinds Kinds = ERH_PlayerDataKinds::None;
		for (const FRH_PlayerFetchResult& Failure : Failures)
		{
			if (Failure.PlayerUuid == PlayerUuid)
			{
				Kinds |= Failure.GetKinds();
			}
		}
		return Kinds;
	}
};

/**
 * @brief One player found by a lookup, with what matched.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerLookupMatch
{
	GENERATED_BODY()

	/** @brief The player found. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FGuid PlayerUuid;

	/** @brief The display name that matched (empty for a platform id match). */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FString DisplayName;

	/** @brief The platform id that matched (invalid for a display name match). */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRH_PlayerPlatformId PlatformId;
};

/**
 * @brief The outcome of a player lookup by display names and platform ids.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerLookupResult
{
	GENERATED_BODY()

	/** @brief True if every lookup call succeeded (a call that finds nobody still succeeds). */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	bool bSuccess = false;

	/** @brief Every match. A player can appear more than once (for example by name and by platform id). */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	TArray<FRH_PlayerLookupMatch> Matches;

	/** @brief Error of the last failed call. */
	UPROPERTY(BlueprintReadOnly, Category = "Player Info V2")
	FRH_ErrorInfo ErrorInfo;

	/** @brief The distinct players found, in match order. */
	TArray<FGuid> GetPlayers() const
	{
		TArray<FGuid> Out;
		for (const FRH_PlayerLookupMatch& Match : Matches)
		{
			Out.AddUnique(Match.PlayerUuid);
		}
		return Out;
	}
};

/**
 * @brief Identifies an owner-less (C++) watch so it can be removed. Zero is not a watch.
 */
struct RALLYHEREINTEGRATION_API FRH_PlayerWatchToken
{
	uint64 Id = 0;

	bool IsValid() const { return Id != 0; }
	void Reset() { Id = 0; }
	bool operator==(const FRH_PlayerWatchToken& Other) const { return Id == Other.Id; }
};

/**
 * @brief One watch: an owner (or token) wants some kinds of one player kept current. Listed for the debug tool.
 */
struct RALLYHEREINTEGRATION_API FRH_PlayerWatch
{
	/** The owner; the watch is dropped once it is gone. Unset for token watches. */
	TWeakObjectPtr<const UObject> Owner;
	/** Set for owner-less watches */
	FRH_PlayerWatchToken Token;
	/** The player watched */
	FGuid PlayerUuid;
	/** The kinds watched */
	ERH_PlayerDataKinds Kinds = ERH_PlayerDataKinds::None;
	/** Options for the refreshes (credentials) */
	FRH_PlayerRequestOptions Options;
	/** True if the watch was made with an owner */
	bool bHasOwner = false;

	/** True if the watch's owner is gone */
	bool IsOwnerGone() const { return bHasOwner && !Owner.IsValid(); }
};

/** @} */
