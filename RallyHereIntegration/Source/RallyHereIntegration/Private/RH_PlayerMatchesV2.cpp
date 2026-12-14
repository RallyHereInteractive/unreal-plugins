// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_PlayerMatchesV2.h"
#include "RH_PlayerInfoV2.h"
#include "RH_PlayerDirectory.h"
#include "RH_IntegrationSettings.h"
#include "RallyHereIntegrationModule.h"
#include "RallyHereAPIAuthContext.h"
#include "PagedPlayerMatchResponse.h"
#include "MatchValuesOnly.h"

namespace RH_PlayerMatchesV2_Private
{
	/** The time a match is dated by: created, else ended; unset if neither is known */
	TOptional<FDateTime> GetMatchTime(const FRHAPI_MatchPlayerWithMatch& PlayerMatch)
	{
		const FRHAPI_MatchValuesOnly& Match = PlayerMatch.Match;
		if (const FDateTime* Created = Match.GetCreatedTimestampOrNull())
		{
			return *Created;
		}
		if (const FDateTime* Ended = Match.GetEndTimestampOrNull())
		{
			return *Ended;
		}
		return TOptional<FDateTime>();
	}
}

URH_PlayerInfoV2* URH_PlayerMatchesV2::GetPlayer() const
{
	return Cast<URH_PlayerInfoV2>(GetOuter());
}

FGuid URH_PlayerMatchesV2::GetPlayerUuid() const
{
	const URH_PlayerInfoV2* Player = GetPlayer();
	return Player != nullptr ? Player->GetPlayerUuid() : FGuid();
}

URH_PlayerDirectory* URH_PlayerMatchesV2::GetDirectory() const
{
	const URH_PlayerInfoV2* Player = GetPlayer();
	return Player != nullptr ? Player->GetDirectory() : nullptr;
}

const FRH_PlayerDataState& URH_PlayerMatchesV2::GetState() const
{
	if (const URH_PlayerInfoV2* Player = GetPlayer())
	{
		return Player->GetState(ERH_PlayerDataKinds::Matches);
	}
	static const FRH_PlayerDataState UnknownState;
	return UnknownState;
}

TArray<FRHAPI_MatchPlayerWithMatch> URH_PlayerMatchesV2::GetMatches() const
{
	TArray<FRHAPI_MatchPlayerWithMatch> Out;
	MatchesById.GenerateValueArray(Out);
	Out.Sort([](const FRHAPI_MatchPlayerWithMatch& A, const FRHAPI_MatchPlayerWithMatch& B)
	{
		const TOptional<FDateTime> TimeA = RH_PlayerMatchesV2_Private::GetMatchTime(A);
		const TOptional<FDateTime> TimeB = RH_PlayerMatchesV2_Private::GetMatchTime(B);
		// undated matches last
		if (TimeA.IsSet() != TimeB.IsSet())
		{
			return TimeA.IsSet();
		}
		return TimeA.IsSet() && TimeA.GetValue() > TimeB.GetValue();
	});
	return Out;
}

bool URH_PlayerMatchesV2::FindMatch(const FString& MatchId, FRHAPI_MatchPlayerWithMatch& OutMatch) const
{
	if (const FRHAPI_MatchPlayerWithMatch* Found = MatchesById.Find(MatchId))
	{
		OutMatch = *Found;
		return true;
	}
	return false;
}

void URH_PlayerMatchesV2::MergeMatches(const TArray<FRHAPI_MatchPlayerWithMatch>& InMatches)
{
	bool bChanged = false;

	for (const FRHAPI_MatchPlayerWithMatch& PlayerMatch : InMatches)
	{
		const FString& MatchId = PlayerMatch.Match.GetMatchId();
		if (MatchId.IsEmpty())
		{
			continue;
		}

		const FRHAPI_MatchPlayerWithMatch* Existing = MatchesById.Find(MatchId);
		if (Existing == nullptr || !RH_PlayerData::ModelsEqual(*Existing, PlayerMatch))
		{
			MatchesById.Add(MatchId, PlayerMatch);
			bChanged = true;
		}
	}

	if (bChanged)
	{
		if (URH_PlayerInfoV2* Player = GetPlayer())
		{
			Player->QueueChanged(ERH_PlayerDataKinds::Matches);
		}
	}
}

TFuture<FRH_PlayerMatchesPageResult> URH_PlayerMatchesV2::ReadPage(const FAuthContextPtr& AuthContext, const FString& Cursor, int32 PageSize)
{
	const FGuid PlayerUuid = GetPlayerUuid();
	if (!AuthContext.IsValid() || !AuthContext->IsLoggedIn())
	{
		FRH_PlayerMatchesPageResult Failure;
		Failure.PlayerUuid = PlayerUuid;
		Failure.ErrorMessage = TEXT("Not logged in");
		return MakeFulfilledPromise<FRH_PlayerMatchesPageResult>(MoveTemp(Failure)).GetFuture();
	}

	TGetMatches::Request Request;
	Request.PlayerUuid = PlayerUuid;
	Request.AuthContext = AuthContext;
	if (!Cursor.IsEmpty())
	{
		Request.Cursor = Cursor;
	}
	if (PageSize > 0)
	{
		Request.PageSize = PageSize;
	}

	const int32 Priority = GetDefault<URH_IntegrationSettings>()->MatchesGetOtherPriority;
	return RH::Then(RH::CallAPI<TGetMatches>(RH_APIs::GetMatchAPI(), Request, Priority), this,
		[this, PlayerUuid](RH::TAPIResponse<TGetMatches> Response) -> FRH_PlayerMatchesPageResult
		{
			FRH_PlayerMatchesPageResult Result;
			Result.PlayerUuid = PlayerUuid;
			if (!Response.IsValid())
			{
				Result.ErrorMessage = TEXT("Matches request could not be sent");
				return Result;
			}
			if (!Response->IsSuccessful())
			{
				Result.ErrorInfo = FRH_ErrorInfo(*Response);
				Result.ErrorMessage = FString::Printf(TEXT("Matches request failed with code %d"), static_cast<int32>(Response->GetHttpResponseCode()));
				return Result;
			}

			const FRHAPI_PagedPlayerMatchResponse* Content = Response->TryGetDefaultContentAsPointer();
			if (Content == nullptr)
			{
				Result.ErrorInfo = FRH_ErrorInfo(*Response);
				Result.ErrorMessage = TEXT("Matches response had no content");
				return Result;
			}

			if (const TArray<FRHAPI_MatchPlayerWithMatch>* PageMatches = Content->GetPlayerMatchesOrNull())
			{
				Result.Matches = *PageMatches;
			}
			if (const FString* PageCursor = Content->GetCursorOrNull())
			{
				Result.NextCursor = *PageCursor;
			}
			Result.bSuccess = true;
			MergeMatches(Result.Matches);
			return Result;
		});
}

TFuture<FRH_PlayerMatchesPageResult> URH_PlayerMatchesV2::GetMatchesPageAsync(const FString& Cursor, int32 PageSize, const FRH_PlayerRequestOptions& Options)
{
	const URH_PlayerDirectory* Directory = GetDirectory();
	const FAuthContextPtr AuthContext = Directory != nullptr ? Directory->ResolveAuthContextForPlayer(GetPlayerUuid(), Options) : Options.AuthContext;

	return RH::Then(ReadPage(AuthContext, Cursor, PageSize), this, [this, Cursor](FRH_PlayerMatchesPageResult Result) -> FRH_PlayerMatchesPageResult
	{
		// reading on from where the history stops moves it on
		if (Result.bSuccess && !Cursor.IsEmpty() && Cursor == NextCursor)
		{
			NextCursor = Result.NextCursor;
			bReadOlderPages = true;
		}
		return Result;
	});
}

void URH_PlayerMatchesV2::GetMatchesPage(const FString& Cursor, int32 PageSize, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerMatchesPageCompleteDelegate& OnComplete)
{
	RH::Then(GetMatchesPageAsync(Cursor, PageSize, Options), this, [OnComplete](const FRH_PlayerMatchesPageResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	});
}

void URH_PlayerMatchesV2::BLUEPRINT_GetMatchesPage(const FString& Cursor, int32 PageSize, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerMatchesPageCompleteDynamicDelegate& OnComplete)
{
	GetMatchesPage(Cursor, PageSize, Options, FRH_OnPlayerMatchesPageCompleteDelegate::CreateLambda([OnComplete](const FRH_PlayerMatchesPageResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	}));
}

TFuture<FRH_PlayerFetchResult> URH_PlayerMatchesV2::PollMatches(const FAuthContextPtr& AuthContext)
{
	const URH_IntegrationSettings* IntegrationSettings = GetDefault<URH_IntegrationSettings>();

	TSharedRef<FPollContext> Context = MakeShared<FPollContext>();
	Context->AuthContext = AuthContext;
	Context->PageSize = IntegrationSettings->PlayerMatchesPageSize;
	Context->MaxPageCount = IntegrationSettings->PlayerMatchesMaxPageCount;
	Context->MaxAge = IntegrationSettings->PlayerMatchesMaxAge;

	return PollNextPage(Context);
}

TFuture<FRH_PlayerFetchResult> URH_PlayerMatchesV2::PollNextPage(const TSharedRef<FPollContext>& Context)
{
	return RH::Then(ReadPage(Context->AuthContext, Context->Cursor, Context->PageSize), this,
		[this, Context](FRH_PlayerMatchesPageResult Page) -> TFuture<FRH_PlayerFetchResult>
		{
			const FGuid PlayerUuid = GetPlayerUuid();
			if (!Page.bSuccess)
			{
				// pages already read stay merged (fail forward)
				return MakeFulfilledPromise<FRH_PlayerFetchResult>(FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::Matches, Page.ErrorMessage, Page.ErrorInfo)).GetFuture();
			}

			++Context->PageCount;
			Context->Cursor = Page.NextCursor;
			for (const FRHAPI_MatchPlayerWithMatch& PlayerMatch : Page.Matches)
			{
				const TOptional<FDateTime> Time = RH_PlayerMatchesV2_Private::GetMatchTime(PlayerMatch);
				if (Time.IsSet())
				{
					Context->OldestAge = FMath::Max(Context->OldestAge, FDateTime::UtcNow() - Time.GetValue());
				}
			}

			// the limits of V1's URH_PlayerMatches: last page, max age reached, page count reached
			const bool bLastPage = Context->Cursor.IsEmpty();
			const bool bAgeReached = !Context->MaxAge.IsZero() && Context->OldestAge > Context->MaxAge;
			const bool bCountReached = Context->MaxPageCount > 0 && Context->PageCount >= Context->MaxPageCount;
			if (!bLastPage && !bAgeReached && !bCountReached)
			{
				return PollNextPage(Context);
			}

			if (!bReadOlderPages)
			{
				NextCursor = Context->Cursor;
			}
			return MakeFulfilledPromise<FRH_PlayerFetchResult>(FRH_PlayerFetchResult::MakeSuccess(PlayerUuid, ERH_PlayerDataKinds::Matches)).GetFuture();
		});
}
