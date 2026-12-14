// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"
#include "UObject/Object.h"
#include "RH_Common.h"
#include "RH_PlayerDataTypes.h"
#include "Common/RH_Future.h"
#include "MatchAPI.h"
#include "MatchPlayerWithMatch.h"

#include "RH_PlayerMatchesV2.generated.h"

class URH_PlayerInfoV2;
class URH_PlayerDirectory;

/** @addtogroup PlayerInfoV2
 *  @{
 */

/**
 * @brief One page of a player's match history.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerMatchesPageResult
{
	GENERATED_BODY()

	/** @brief True if the page was read. */
	UPROPERTY(BlueprintReadOnly, Category = "Matches V2")
	bool bSuccess = false;

	/** @brief The player. */
	UPROPERTY(BlueprintReadOnly, Category = "Matches V2")
	FGuid PlayerUuid;

	/** @brief The matches of the page, as the API sent them. */
	UPROPERTY(BlueprintReadOnly, Category = "Matches V2")
	TArray<FRHAPI_MatchPlayerWithMatch> Matches;

	/** @brief Cursor of the next page; empty if this was the last page. */
	UPROPERTY(BlueprintReadOnly, Category = "Matches V2")
	FString NextCursor;

	/** @brief Error of the failed call, if the failure came from the API. */
	UPROPERTY(BlueprintReadOnly, Category = "Matches V2")
	FRH_ErrorInfo ErrorInfo;

	/** @brief Description of the failure. */
	UPROPERTY(BlueprintReadOnly, Category = "Matches V2")
	FString ErrorMessage;
};

/** Completion of URH_PlayerMatchesV2::GetMatchesPage */
DECLARE_DELEGATE_OneParam(FRH_OnPlayerMatchesPageCompleteDelegate, const FRH_PlayerMatchesPageResult& /*Result*/);
/** Completion of URH_PlayerMatchesV2::GetMatchesPage (Blueprint) */
DECLARE_DYNAMIC_DELEGATE_OneParam(FRH_OnPlayerMatchesPageCompleteDynamicDelegate, const FRH_PlayerMatchesPageResult&, Result);

/**
 * @brief Matches V2: the match history of one player (GetPlayersMatches). A subobject of the player's handle
 * (URH_PlayerInfoV2), created on first use. Request or watch ERH_PlayerDataKinds::Matches to poll it: a poll reads pages
 * until the limits of URH_IntegrationSettings (PlayerMatchesPageSize, PlayerMatchesMaxPageCount, PlayerMatchesMaxAge)
 * are reached, as V1's URH_PlayerMatches does. Older pages are read with GetMatchesPage from GetNextCursor.
 * Matches are merged by match id and never removed. Calls use the credentials the directory resolves for the player.
 */
UCLASS(BlueprintType, Transient)
class RALLYHEREINTEGRATION_API URH_PlayerMatchesV2 : public UObject
{
	GENERATED_BODY()

public:
	typedef RallyHereAPI::Traits_GetPlayersMatches TGetMatches;

	/** @brief The handle this match history belongs to. */
	UFUNCTION(BlueprintPure, Category = "Matches V2")
	URH_PlayerInfoV2* GetPlayer() const;

	/** @brief The player's UUID. */
	FGuid GetPlayerUuid() const;

	/** @brief State of the match history (the handle's Matches state). */
	UFUNCTION(BlueprintPure, Category = "Matches V2")
	const FRH_PlayerDataState& GetState() const;

	// Queries

	/** @brief Every match held, newest first (by created time, else end time). */
	UFUNCTION(BlueprintPure, Category = "Matches V2")
	TArray<FRHAPI_MatchPlayerWithMatch> GetMatches() const;

	/** @brief Every match held, by match id. */
	const TMap<FString, FRHAPI_MatchPlayerWithMatch>& GetMatchesById() const { return MatchesById; }

	/** @brief The match with an id, if held. */
	UFUNCTION(BlueprintPure, Category = "Matches V2")
	bool FindMatch(const FString& MatchId, FRHAPI_MatchPlayerWithMatch& OutMatch) const;

	/** @brief Cursor of the first page not read yet (where the last poll stopped); empty if every page was read. */
	UFUNCTION(BlueprintPure, Category = "Matches V2")
	const FString& GetNextCursor() const { return NextCursor; }

	/** @brief True if older pages exist that were not read (GetNextCursor is set). */
	UFUNCTION(BlueprintPure, Category = "Matches V2")
	bool HasMorePages() const { return !NextCursor.IsEmpty(); }

	// Paging

	/**
	 * @brief Reads one page and merges it into the history. An empty cursor reads the newest page. Reading from
	 * GetNextCursor moves it on. Options.AuthContext overrides the credentials.
	 */
	TFuture<FRH_PlayerMatchesPageResult> GetMatchesPageAsync(const FString& Cursor, int32 PageSize = 0, const FRH_PlayerRequestOptions& Options = FRH_PlayerRequestOptions());
	/** @brief As GetMatchesPageAsync, with a delegate. */
	void GetMatchesPage(const FString& Cursor, int32 PageSize, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerMatchesPageCompleteDelegate& OnComplete);
	/** @brief Reads one page of the match history and merges it in. An empty cursor reads the newest page. */
	UFUNCTION(BlueprintCallable, Category = "Matches V2", Meta = (DisplayName = "Get Matches Page", AutoCreateRefTerm = "Options,OnComplete"))
	void BLUEPRINT_GetMatchesPage(const FString& Cursor, int32 PageSize, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerMatchesPageCompleteDynamicDelegate& OnComplete);

	// For the fetcher (C++ only)

	/** @brief Polls pages from the newest within the configured limits; the fetcher records the state on the handle. */
	TFuture<FRH_PlayerFetchResult> PollMatches(const FAuthContextPtr& AuthContext);

protected:
	/** @brief Progress of a multi-page poll. */
	struct FPollContext
	{
		FAuthContextPtr AuthContext;
		FString Cursor;
		FTimespan OldestAge = FTimespan::Zero();
		int32 PageCount = 0;
		int32 PageSize = 0;
		int32 MaxPageCount = 0;
		FTimespan MaxAge = FTimespan::Zero();
	};

	URH_PlayerDirectory* GetDirectory() const;

	/** @brief Reads one page; the future has the raw page result. */
	TFuture<FRH_PlayerMatchesPageResult> ReadPage(const FAuthContextPtr& AuthContext, const FString& Cursor, int32 PageSize);
	/** @brief Reads the next page of a poll and continues until a limit or the last page. */
	TFuture<FRH_PlayerFetchResult> PollNextPage(const TSharedRef<FPollContext>& Context);
	/** @brief Merges matches by match id; queues a change if any differ. */
	void MergeMatches(const TArray<FRHAPI_MatchPlayerWithMatch>& InMatches);

	/** @brief Matches by match id. */
	UPROPERTY(VisibleInstanceOnly, Category = "Matches V2")
	TMap<FString, FRHAPI_MatchPlayerWithMatch> MatchesById;

	/** @brief Cursor of the first page not read yet. */
	UPROPERTY(VisibleInstanceOnly, Category = "Matches V2")
	FString NextCursor;

	/** @brief True once pages older than a poll reaches were read; polls then leave NextCursor alone. */
	bool bReadOlderPages = false;
};

/** @} */
