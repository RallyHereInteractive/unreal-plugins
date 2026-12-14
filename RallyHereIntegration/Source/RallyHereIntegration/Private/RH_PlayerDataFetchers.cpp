// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_PlayerDataFetchers.h"
#include "RH_PlayerDirectory.h"
#include "RH_PlayerInfoV2.h"
#include "RH_PlayerInventoryV2.h"
#include "RH_PlayerSettingsV2.h"
#include "RH_PlayerMatchesV2.h"
#include "RH_PlayerReportsV2.h"
#include "RH_IntegrationSettings.h"
#include "RallyHereIntegrationModule.h"
#include "RallyHereAPIAuthContext.h"
#include "PresenceAPI.h"
#include "UsersAPI.h"
#include "SessionsAPI.h"
#include "MatchAPI.h"
#include "DeserterAPI.h"
#include "RankAPI.h"
#include "Interfaces/IHttpResponse.h"

FRH_PlayerDataFetcher::FRH_PlayerDataFetcher(URH_PlayerDirectory* InDirectory, ERH_PlayerDataKinds InStateKind, ERH_PlayerDataKinds InServedKinds)
	: Directory(InDirectory)
	, StateKind(RH_PlayerData::FirstKind(InStateKind))
	, ServedKinds(InServedKinds | RH_PlayerData::FirstKind(InStateKind))
{
}

FRH_PlayerDataFetcher::~FRH_PlayerDataFetcher()
{
	// any waiter still pending completes as a failure when its promise guard is destroyed
}

TFuture<FRH_PlayerFetchResult> FRH_PlayerDataFetcher::MakeReadyResult(FRH_PlayerFetchResult&& Result)
{
	return MakeFulfilledPromise<FRH_PlayerFetchResult>(MoveTemp(Result)).GetFuture();
}

FGuid FRH_PlayerDataFetcher::GetViewerKey(const FAuthContextPtr& AuthContext) const
{
	return IsViewerDependent() ? RH_PlayerData::GetViewerUuid(AuthContext) : FGuid();
}

bool FRH_PlayerDataFetcher::IsPending(const FGuid& PlayerUuid) const
{
	for (const TPair<FEntryKey, FEntry>& Pair : Entries)
	{
		if (Pair.Key.PlayerUuid == PlayerUuid)
		{
			return true;
		}
	}
	return false;
}

bool FRH_PlayerDataFetcher::IsPendingForViewer(const FGuid& PlayerUuid, const FGuid& ViewerUuid) const
{
	FEntryKey Key;
	Key.PlayerUuid = PlayerUuid;
	Key.ViewerUuid = IsViewerDependent() ? ViewerUuid : FGuid();
	return Entries.Contains(Key);
}

const FRH_PlayerDataState& FRH_PlayerDataFetcher::GetRequestState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid) const
{
	return Player->GetState(StateKind);
}

void FRH_PlayerDataFetcher::BeginState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid)
{
	Player->BeginFetch(ServedKinds);
}

void FRH_PlayerDataFetcher::CompleteState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid, bool bSuccess, const FRH_ErrorInfo& ErrorInfo, const FString& ErrorMessage)
{
	Player->CompleteFetch(ServedKinds, bSuccess, ErrorInfo, ErrorMessage);
}

int32 FRH_PlayerDataFetcher::GetMaxConcurrent() const
{
	const URH_PlayerDirectory* Dir = GetDirectory();
	return Dir != nullptr ? FMath::Max(1, Dir->GetMaxConcurrentRequests(StateKind)) : 1;
}

TFuture<FRH_PlayerFetchResult> FRH_PlayerDataFetcher::Request(URH_PlayerInfoV2* Player, ERH_PlayerDataKinds RequestedKinds, const FRH_PlayerRequestOptions& Options, const FAuthContextPtr& AuthContext)
{
	if (Player == nullptr)
	{
		return MakeReadyResult(FRH_PlayerFetchResult::MakeFailure(FGuid(), RequestedKinds, TEXT("No player")));
	}

	const FGuid PlayerUuid = Player->GetPlayerUuid();
	FEntryKey Key;
	Key.PlayerUuid = PlayerUuid;
	Key.ViewerUuid = GetViewerKey(AuthContext);

	// fresh enough: answer from the cache
	if (!Options.bForce && GetRequestState(Player, Key.ViewerUuid).IsFresh(Options.MaxAge))
	{
		return MakeReadyResult(FRH_PlayerFetchResult::MakeSuccess(PlayerUuid, RequestedKinds));
	}

	TSharedRef<RH::FutureDetail::TPromiseGuard<FRH_PlayerFetchResult>> Waiter = MakeShared<RH::FutureDetail::TPromiseGuard<FRH_PlayerFetchResult>>();
	TFuture<FRH_PlayerFetchResult> Future = Waiter->Promise.GetFuture();

	// already in flight or queued: join it
	if (FEntry* Existing = Entries.Find(Key))
	{
		Existing->Waiters.Emplace(Waiter, RequestedKinds);
		if (!Existing->AuthContext.IsValid())
		{
			Existing->AuthContext = AuthContext;
		}
		return Future;
	}

	if (!AuthContext.IsValid() || !AuthContext->IsLoggedIn())
	{
		static const FString NotLoggedIn(TEXT("Not logged in"));
		CompleteState(Player, Key.ViewerUuid, false, FRH_ErrorInfo(), NotLoggedIn);
		Waiter->Set(FRH_PlayerFetchResult::MakeFailure(PlayerUuid, RequestedKinds, NotLoggedIn));
		return Future;
	}

	FEntry& Entry = Entries.Add(Key);
	Entry.AuthContext = AuthContext;
	Entry.Waiters.Emplace(Waiter, RequestedKinds);

	if (NumInFlight < GetMaxConcurrent())
	{
		// may complete inline; Entry must not be used after this
		Start(Key);
	}
	else
	{
		Queue.Add(Key);
	}

	return Future;
}

void FRH_PlayerDataFetcher::Start(const FEntryKey& Key)
{
	FEntry* Entry = Entries.Find(Key);
	if (Entry == nullptr || Entry->bInFlight)
	{
		return;
	}

	const FGuid PlayerUuid = Key.PlayerUuid;
	URH_PlayerDirectory* Dir = GetDirectory();
	URH_PlayerInfoV2* Player = Dir != nullptr ? Dir->FindPlayer(PlayerUuid) : nullptr;
	if (Player == nullptr)
	{
		FEntry Removed;
		Entries.RemoveAndCopyValue(Key, Removed);
		Fulfil(Removed.Waiters, FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ServedKinds, TEXT("Player directory or player is gone")));
		return;
	}

	Entry->bInFlight = true;
	++NumInFlight;
	const FAuthContextPtr AuthContext = Entry->AuthContext;

	BeginState(Player, Key.ViewerUuid);

	TWeakPtr<FRH_PlayerDataFetcher> WeakFetcher = AsShared();
	StartFetch(Player, AuthContext).Then([WeakFetcher, Key](TFuture<FRH_PlayerFetchResult> Completed)
	{
		if (TSharedPtr<FRH_PlayerDataFetcher> Pinned = WeakFetcher.Pin())
		{
			Pinned->OnFetchComplete(Key, Completed.Consume());
		}
	});
}

void FRH_PlayerDataFetcher::OnFetchComplete(const FEntryKey& Key, FRH_PlayerFetchResult Result)
{
	const FGuid PlayerUuid = Key.PlayerUuid;
	FEntry Entry;
	if (!Entries.RemoveAndCopyValue(Key, Entry))
	{
		return;
	}
	if (Entry.bInFlight)
	{
		--NumInFlight;
	}

	Result.PlayerUuid = PlayerUuid;
	if (!Result.bSuccess && Result.ErrorMessage.IsEmpty())
	{
		Result.ErrorMessage = FString::Printf(TEXT("%s request failed"), *RH_PlayerData::KindsToString(StateKind));
	}

	if (URH_PlayerDirectory* Dir = GetDirectory())
	{
		if (URH_PlayerInfoV2* Player = Dir->FindPlayer(PlayerUuid))
		{
			CompleteState(Player, Key.ViewerUuid, Result.bSuccess, Result.ErrorInfo, Result.ErrorMessage);
		}
	}

	PumpQueue();

	// last: continuations run inline and may make new requests
	Fulfil(Entry.Waiters, Result);
}

void FRH_PlayerDataFetcher::PumpQueue()
{
	while (Queue.Num() > 0 && NumInFlight < GetMaxConcurrent())
	{
		const FEntryKey Next = Queue[0];
		Queue.RemoveAt(0);
		Start(Next);
	}
}

void FRH_PlayerDataFetcher::Fulfil(TArray<FWaiter>& Waiters, const FRH_PlayerFetchResult& Result)
{
	for (FWaiter& Waiter : Waiters)
	{
		FRH_PlayerFetchResult Copy = Result;
		Copy.SetKinds(Waiter.Value);
		Waiter.Key->Set(MoveTemp(Copy));
	}
	Waiters.Reset();
}

void FRH_PlayerDataFetcher::Shutdown()
{
	TMap<FEntryKey, FEntry> Pending = MoveTemp(Entries);
	Entries.Reset();
	Queue.Reset();
	NumInFlight = 0;

	for (TPair<FEntryKey, FEntry>& Pair : Pending)
	{
		Fulfil(Pair.Value.Waiters, FRH_PlayerFetchResult::MakeFailure(Pair.Key.PlayerUuid, ServedKinds, TEXT("Player directory shut down")));
	}
}

///

FRH_PlayerPresenceFetcher::FRH_PlayerPresenceFetcher(URH_PlayerDirectory* InDirectory)
	: FRH_PlayerDataFetcher(InDirectory, ERH_PlayerDataKinds::Presence, ERH_PlayerDataKinds::Presence)
{
}

TFuture<FRH_PlayerFetchResult> FRH_PlayerPresenceFetcher::StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext)
{
	using TGetPresence = RallyHereAPI::Traits_GetPlayerPresencePublicByUuid;

	URH_PlayerDirectory* Dir = GetDirectory();
	const FGuid PlayerUuid = Player->GetPlayerUuid();
	if (Dir == nullptr)
	{
		return MakeReadyResult(FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::None, TEXT("Player directory is gone")));
	}

	TGetPresence::Request Request;
	Request.PlayerUuid = PlayerUuid;
	Request.AuthContext = AuthContext;
	const FRH_PlayerPresenceData& Data = Player->GetPresenceData();
	if (Data.State.bHasValue && !Data.ETag.IsEmpty())
	{
		// unchanged presence answers 304 and keeps the held value
		FRH_ObjectVersionCheck::ApplyDefaultGetBehavior(Request, Data.ETag);
	}

	const int32 Priority = GetDefault<URH_IntegrationSettings>()->PresenceGetOtherPriority;
	TWeakObjectPtr<URH_PlayerInfoV2> WeakPlayer(Player);

	return RH::Then(RH::CallAPI<TGetPresence>(RH_APIs::GetPresenceAPI(), Request, Priority), Dir,
		[WeakPlayer, PlayerUuid](RH::TAPIResponse<TGetPresence> Response) -> FRH_PlayerFetchResult
		{
			if (!Response.IsValid())
			{
				return FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::None, TEXT("Presence request could not be sent"));
			}
			if (Response->IsSuccessful())
			{
				const FRHAPI_PlayerPresence* Content = Response->TryGetDefaultContentAsPointer();
				if (Content == nullptr)
				{
					return FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::None, TEXT("Presence response had no content"), FRH_ErrorInfo(*Response));
				}
				if (URH_PlayerInfoV2* Pinned = WeakPlayer.Get())
				{
					Pinned->SetPresence(*Content, Response->TryGetDefaultHeaderAsOptional_ETag().Get(FString()));
				}
				return FRH_PlayerFetchResult::MakeSuccess(PlayerUuid, ERH_PlayerDataKinds::None);
			}
			if (Response->GetHttpResponseCode() == EHttpResponseCodes::NotModified)
			{
				return FRH_PlayerFetchResult::MakeSuccess(PlayerUuid, ERH_PlayerDataKinds::None);
			}
			return FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::None,
				FString::Printf(TEXT("Presence request failed with code %d"), static_cast<int32>(Response->GetHttpResponseCode())), FRH_ErrorInfo(*Response));
		});
}

///

FRH_PlayerLinkedPlatformsFetcher::FRH_PlayerLinkedPlatformsFetcher(URH_PlayerDirectory* InDirectory)
	: FRH_PlayerDataFetcher(InDirectory, ERH_PlayerDataKinds::LinkedPlatforms, ERH_PlayerDataKinds::LinkedPlatforms | ERH_PlayerDataKinds::DisplayName)
{
}

TFuture<FRH_PlayerFetchResult> FRH_PlayerLinkedPlatformsFetcher::StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext)
{
	using TGetLinks = RallyHereAPI::Traits_GetPlayerLinks;

	URH_PlayerDirectory* Dir = GetDirectory();
	const FGuid PlayerUuid = Player->GetPlayerUuid();
	if (Dir == nullptr)
	{
		return MakeReadyResult(FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::None, TEXT("Player directory is gone")));
	}

	TGetLinks::Request Request;
	Request.PlayerUuid = PlayerUuid;
	Request.AuthContext = AuthContext;

	const int32 Priority = GetDefault<URH_IntegrationSettings>()->UsersGetLinkedPlatformsPriority;
	TWeakObjectPtr<URH_PlayerInfoV2> WeakPlayer(Player);
	TWeakObjectPtr<URH_PlayerDirectory> WeakDirectory(Dir);

	return RH::Then(RH::CallAPI<TGetLinks>(RH_APIs::GetUsersAPI(), Request, Priority), Dir,
		[WeakPlayer, WeakDirectory, PlayerUuid](RH::TAPIResponse<TGetLinks> Response) -> FRH_PlayerFetchResult
		{
			if (!Response.IsValid())
			{
				return FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::None, TEXT("Linked platforms request could not be sent"));
			}
			if (!Response->IsSuccessful())
			{
				return FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::None,
					FString::Printf(TEXT("Linked platforms request failed with code %d"), static_cast<int32>(Response->GetHttpResponseCode())), FRH_ErrorInfo(*Response));
			}

			const FRHAPI_PlayerLinkedPortalsResponse* Content = Response->TryGetDefaultContentAsPointer();
			if (Content == nullptr)
			{
				return FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::None, TEXT("Linked platforms response had no content"), FRH_ErrorInfo(*Response));
			}

			if (URH_PlayerDirectory* PinnedDirectory = WeakDirectory.Get())
			{
				for (const FRHAPI_PortalUserResponse& Portal : Content->GetLinkedPortals())
				{
					const FString* PortalUserId = Portal.GetPortalUserIdOrNull();
					if (PortalUserId != nullptr && !PortalUserId->IsEmpty())
					{
						const FGuid LinkedUuid = Portal.PlayerUuid.IsValid() ? Portal.PlayerUuid : PlayerUuid;
						PinnedDirectory->AddPlatformLink(FRH_PlayerPlatformId(*PortalUserId, Portal.Platform), LinkedUuid);
					}
				}
			}

			if (URH_PlayerInfoV2* Pinned = WeakPlayer.Get())
			{
				Pinned->SetLinkedPlatforms(*Content);
			}
			return FRH_PlayerFetchResult::MakeSuccess(PlayerUuid, ERH_PlayerDataKinds::None);
		});
}

///

FRH_PlayerInventoryFetcher::FRH_PlayerInventoryFetcher(URH_PlayerDirectory* InDirectory)
	: FRH_PlayerDataFetcher(InDirectory, ERH_PlayerDataKinds::Inventory, ERH_PlayerDataKinds::Inventory)
{
}

TFuture<FRH_PlayerFetchResult> FRH_PlayerInventoryFetcher::StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext)
{
	URH_PlayerInventoryV2* Inventory = Player->GetOrCreateInventory();
	if (Inventory == nullptr)
	{
		return MakeReadyResult(FRH_PlayerFetchResult::MakeFailure(Player->GetPlayerUuid(), ERH_PlayerDataKinds::None, TEXT("Inventory could not be created")));
	}
	// a full read; the inventory applies it straight from the response
	return Inventory->ReadInventory(AuthContext, TArray<int32>());
}

///

namespace RH_PlayerDataFetchers_Private
{
	/**
	 * Calls a read of the generated API and records the outcome as a fetch result. Apply stores a successful response
	 * on the handle and returns false if it had no content. A 304 (unchanged, after If-None-Match) is a success.
	 */
	template<typename TraitsType, typename ApplyType>
	TFuture<FRH_PlayerFetchResult> CallAndApply(URH_PlayerDirectory* Directory, const TSharedRef<typename TraitsType::API>& API, const typename TraitsType::Request& Request,
		int32 Priority, const FGuid& PlayerUuid, const FString& What, ApplyType&& Apply)
	{
		return RH::Then(RH::CallAPI<TraitsType>(API, Request, Priority), Directory,
			[PlayerUuid, What, ApplyFunc = Forward<ApplyType>(Apply)](RH::TAPIResponse<TraitsType> Response) mutable -> FRH_PlayerFetchResult
			{
				if (!Response.IsValid())
				{
					return FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::None, FString::Printf(TEXT("%s request could not be sent"), *What));
				}
				if (Response->IsSuccessful())
				{
					if (!ApplyFunc(*Response))
					{
						return FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::None, FString::Printf(TEXT("%s response had no content"), *What), FRH_ErrorInfo(*Response));
					}
					return FRH_PlayerFetchResult::MakeSuccess(PlayerUuid, ERH_PlayerDataKinds::None);
				}
				if (Response->GetHttpResponseCode() == EHttpResponseCodes::NotModified)
				{
					return FRH_PlayerFetchResult::MakeSuccess(PlayerUuid, ERH_PlayerDataKinds::None);
				}
				return FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::None,
					FString::Printf(TEXT("%s request failed with code %d"), *What, static_cast<int32>(Response->GetHttpResponseCode())), FRH_ErrorInfo(*Response));
			});
	}

	TFuture<FRH_PlayerFetchResult> DirectoryGone(const FGuid& PlayerUuid)
	{
		return MakeFulfilledPromise<FRH_PlayerFetchResult>(FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::None, TEXT("Player directory is gone"))).GetFuture();
	}

	const FRH_PlayerDataState& UnknownState()
	{
		static const FRH_PlayerDataState State;
		return State;
	}
}

///

FRH_PlayerSessionsFetcher::FRH_PlayerSessionsFetcher(URH_PlayerDirectory* InDirectory)
	: FRH_PlayerDataFetcher(InDirectory, ERH_PlayerDataKinds::Sessions, ERH_PlayerDataKinds::Sessions)
{
}

TFuture<FRH_PlayerFetchResult> FRH_PlayerSessionsFetcher::StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext)
{
	using TGetSessions = RallyHereAPI::Traits_GetPlayerSessionsByUuid;

	URH_PlayerDirectory* Dir = GetDirectory();
	const FGuid PlayerUuid = Player->GetPlayerUuid();
	if (Dir == nullptr)
	{
		return RH_PlayerDataFetchers_Private::DirectoryGone(PlayerUuid);
	}

	TGetSessions::Request Request;
	Request.PlayerUuid = PlayerUuid;
	Request.AuthContext = AuthContext;
	const FRH_PlayerSessionsData& Data = Player->GetSessionsData();
	if (Data.State.bHasValue && !Data.ETag.IsEmpty())
	{
		// unchanged sessions answer 304 and keep the held value
		FRH_ObjectVersionCheck::ApplyDefaultGetBehavior(Request, Data.ETag);
	}

	TWeakObjectPtr<URH_PlayerInfoV2> WeakPlayer(Player);
	return RH_PlayerDataFetchers_Private::CallAndApply<TGetSessions>(Dir, RH_APIs::GetSessionsAPI(), Request,
		GetDefault<URH_IntegrationSettings>()->SessionsGetOtherPriority, PlayerUuid, TEXT("Sessions"),
		[WeakPlayer](const TGetSessions::Response& Response) -> bool
		{
			const FRHAPI_PlayerSessions* Content = Response.TryGetDefaultContentAsPointer();
			if (Content == nullptr)
			{
				return false;
			}
			if (URH_PlayerInfoV2* Pinned = WeakPlayer.Get())
			{
				Pinned->SetSessions(*Content, Response.TryGetDefaultHeaderAsOptional_ETag().Get(FString()));
			}
			return true;
		});
}

///

FRH_PlayerRecentlyPlayedFetcher::FRH_PlayerRecentlyPlayedFetcher(URH_PlayerDirectory* InDirectory)
	: FRH_PlayerDataFetcher(InDirectory, ERH_PlayerDataKinds::RecentlyPlayed, ERH_PlayerDataKinds::RecentlyPlayed)
{
}

TFuture<FRH_PlayerFetchResult> FRH_PlayerRecentlyPlayedFetcher::StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext)
{
	using TGetRecentlyPlayed = RallyHereAPI::Traits_GetPlayerRecentlyPlayedWith;

	URH_PlayerDirectory* Dir = GetDirectory();
	const FGuid PlayerUuid = Player->GetPlayerUuid();
	if (Dir == nullptr)
	{
		return RH_PlayerDataFetchers_Private::DirectoryGone(PlayerUuid);
	}

	const URH_IntegrationSettings* IntegrationSettings = GetDefault<URH_IntegrationSettings>();

	TGetRecentlyPlayed::Request Request;
	Request.PlayerUuid = PlayerUuid;
	Request.AuthContext = AuthContext;
	if (IntegrationSettings->PlayerMatchRecentlyPlayedWithPageSize > 0)
	{
		Request.PageSize = IntegrationSettings->PlayerMatchRecentlyPlayedWithPageSize;
	}
	const FRH_PlayerRecentlyPlayedData& Data = Player->GetRecentlyPlayedData();
	if (Data.State.bHasValue && !Data.ETag.IsEmpty())
	{
		FRH_ObjectVersionCheck::ApplyDefaultGetBehavior(Request, Data.ETag);
	}

	TWeakObjectPtr<URH_PlayerInfoV2> WeakPlayer(Player);
	return RH_PlayerDataFetchers_Private::CallAndApply<TGetRecentlyPlayed>(Dir, RH_APIs::GetMatchAPI(), Request,
		IntegrationSettings->MatchRecentlyPlayedWith, PlayerUuid, TEXT("Recently played"),
		[WeakPlayer](const TGetRecentlyPlayed::Response& Response) -> bool
		{
			const FRHAPI_RecentlyPlayedWithResponse* Content = Response.TryGetDefaultContentAsPointer();
			if (Content == nullptr)
			{
				return false;
			}
			if (URH_PlayerInfoV2* Pinned = WeakPlayer.Get())
			{
				Pinned->SetRecentlyPlayed(*Content, Response.TryGetDefaultHeaderAsOptional_ETag().Get(FString()));
			}
			return true;
		});
}

///

FRH_PlayerDeserterFetcher::FRH_PlayerDeserterFetcher(URH_PlayerDirectory* InDirectory)
	: FRH_PlayerDataFetcher(InDirectory, ERH_PlayerDataKinds::Deserter, ERH_PlayerDataKinds::Deserter)
{
}

TFuture<FRH_PlayerFetchResult> FRH_PlayerDeserterFetcher::StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext)
{
	using TGetDeserter = RallyHereAPI::Traits_GetAllPlayerDeserters;

	URH_PlayerDirectory* Dir = GetDirectory();
	const FGuid PlayerUuid = Player->GetPlayerUuid();
	if (Dir == nullptr)
	{
		return RH_PlayerDataFetchers_Private::DirectoryGone(PlayerUuid);
	}

	TGetDeserter::Request Request;
	Request.PlayerUuid = PlayerUuid;
	Request.AuthContext = AuthContext;

	TWeakObjectPtr<URH_PlayerInfoV2> WeakPlayer(Player);
	return RH_PlayerDataFetchers_Private::CallAndApply<TGetDeserter>(Dir, RH_APIs::GetDeserterAPI(), Request,
		GetDefault<URH_IntegrationSettings>()->DeserterGetPriority, PlayerUuid, TEXT("Deserter"),
		[WeakPlayer](const TGetDeserter::Response& Response) -> bool
		{
			const FRHAPI_AllPlayerDeserterStatuses* Content = Response.TryGetDefaultContentAsPointer();
			if (Content == nullptr)
			{
				return false;
			}
			if (URH_PlayerInfoV2* Pinned = WeakPlayer.Get())
			{
				Pinned->SetDeserter(*Content);
			}
			return true;
		});
}

///

FRH_PlayerRankingsFetcher::FRH_PlayerRankingsFetcher(URH_PlayerDirectory* InDirectory)
	: FRH_PlayerDataFetcher(InDirectory, ERH_PlayerDataKinds::Rankings, ERH_PlayerDataKinds::Rankings)
{
}

TFuture<FRH_PlayerFetchResult> FRH_PlayerRankingsFetcher::StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext)
{
	using TGetRankings = RallyHereAPI::Traits_GetAllPlayerUuidRanksV2;

	URH_PlayerDirectory* Dir = GetDirectory();
	const FGuid PlayerUuid = Player->GetPlayerUuid();
	if (Dir == nullptr)
	{
		return RH_PlayerDataFetchers_Private::DirectoryGone(PlayerUuid);
	}

	TGetRankings::Request Request;
	Request.PlayerUuid = PlayerUuid;
	Request.AuthContext = AuthContext;

	TWeakObjectPtr<URH_PlayerInfoV2> WeakPlayer(Player);
	return RH_PlayerDataFetchers_Private::CallAndApply<TGetRankings>(Dir, RH_APIs::GetRankAPI(), Request,
		GetDefault<URH_IntegrationSettings>()->RankingGetPriority, PlayerUuid, TEXT("Rankings"),
		[WeakPlayer](const TGetRankings::Response& Response) -> bool
		{
			const FRHAPI_PlayerRankRequestResponseV2* Content = Response.TryGetDefaultContentAsPointer();
			if (Content == nullptr)
			{
				return false;
			}
			if (URH_PlayerInfoV2* Pinned = WeakPlayer.Get())
			{
				Pinned->SetRankings(*Content);
			}
			return true;
		});
}

///

FRH_PlayerSettingsFetcher::FRH_PlayerSettingsFetcher(URH_PlayerDirectory* InDirectory)
	: FRH_PlayerDataFetcher(InDirectory, ERH_PlayerDataKinds::Settings, ERH_PlayerDataKinds::Settings)
{
}

TFuture<FRH_PlayerFetchResult> FRH_PlayerSettingsFetcher::StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext)
{
	URH_PlayerSettingsV2* PlayerSettings = Player->GetOrCreateSettings();
	if (PlayerSettings == nullptr)
	{
		return MakeReadyResult(FRH_PlayerFetchResult::MakeFailure(Player->GetPlayerUuid(), ERH_PlayerDataKinds::None, TEXT("Settings could not be created")));
	}
	return PlayerSettings->RefreshForFetch(AuthContext);
}

const FRH_PlayerDataState& FRH_PlayerSettingsFetcher::GetRequestState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid) const
{
	const URH_PlayerSettingsV2* PlayerSettings = Player->GetSettings();
	return PlayerSettings != nullptr ? PlayerSettings->GetStateForViewer(ViewerUuid) : RH_PlayerDataFetchers_Private::UnknownState();
}

void FRH_PlayerSettingsFetcher::BeginState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid)
{
	FRH_PlayerDataFetcher::BeginState(Player, ViewerUuid);
	if (URH_PlayerSettingsV2* PlayerSettings = Player->GetOrCreateSettings())
	{
		PlayerSettings->BeginViewFetch(ViewerUuid);
	}
}

void FRH_PlayerSettingsFetcher::CompleteState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid, bool bSuccess, const FRH_ErrorInfo& ErrorInfo, const FString& ErrorMessage)
{
	FRH_PlayerDataFetcher::CompleteState(Player, ViewerUuid, bSuccess, ErrorInfo, ErrorMessage);
	if (URH_PlayerSettingsV2* PlayerSettings = Player->GetOrCreateSettings())
	{
		PlayerSettings->CompleteViewFetch(ViewerUuid, bSuccess, ErrorInfo, ErrorMessage);
	}
}

///

FRH_PlayerMatchesFetcher::FRH_PlayerMatchesFetcher(URH_PlayerDirectory* InDirectory)
	: FRH_PlayerDataFetcher(InDirectory, ERH_PlayerDataKinds::Matches, ERH_PlayerDataKinds::Matches)
{
}

TFuture<FRH_PlayerFetchResult> FRH_PlayerMatchesFetcher::StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext)
{
	URH_PlayerMatchesV2* PlayerMatches = Player->GetOrCreateMatches();
	if (PlayerMatches == nullptr)
	{
		return MakeReadyResult(FRH_PlayerFetchResult::MakeFailure(Player->GetPlayerUuid(), ERH_PlayerDataKinds::None, TEXT("Matches could not be created")));
	}
	return PlayerMatches->PollMatches(AuthContext);
}

///

FRH_PlayerReportsFetcher::FRH_PlayerReportsFetcher(URH_PlayerDirectory* InDirectory)
	: FRH_PlayerDataFetcher(InDirectory, ERH_PlayerDataKinds::Reports, ERH_PlayerDataKinds::Reports)
{
}

TFuture<FRH_PlayerFetchResult> FRH_PlayerReportsFetcher::StartFetch(URH_PlayerInfoV2* Player, const FAuthContextPtr& AuthContext)
{
	URH_PlayerReportsV2* PlayerReports = Player->GetOrCreateReports();
	if (PlayerReports == nullptr)
	{
		return MakeReadyResult(FRH_PlayerFetchResult::MakeFailure(Player->GetPlayerUuid(), ERH_PlayerDataKinds::None, TEXT("Reports could not be created")));
	}
	return PlayerReports->RefreshForFetch(AuthContext);
}

const FRH_PlayerDataState& FRH_PlayerReportsFetcher::GetRequestState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid) const
{
	const URH_PlayerReportsV2* PlayerReports = Player->GetReports();
	return PlayerReports != nullptr ? PlayerReports->GetStateForViewer(ViewerUuid) : RH_PlayerDataFetchers_Private::UnknownState();
}

void FRH_PlayerReportsFetcher::BeginState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid)
{
	FRH_PlayerDataFetcher::BeginState(Player, ViewerUuid);
	if (URH_PlayerReportsV2* PlayerReports = Player->GetOrCreateReports())
	{
		PlayerReports->BeginViewFetch(ViewerUuid);
	}
}

void FRH_PlayerReportsFetcher::CompleteState(URH_PlayerInfoV2* Player, const FGuid& ViewerUuid, bool bSuccess, const FRH_ErrorInfo& ErrorInfo, const FString& ErrorMessage)
{
	FRH_PlayerDataFetcher::CompleteState(Player, ViewerUuid, bSuccess, ErrorInfo, ErrorMessage);
	if (URH_PlayerReportsV2* PlayerReports = Player->GetOrCreateReports())
	{
		PlayerReports->CompleteViewFetch(ViewerUuid, bSuccess, ErrorInfo, ErrorMessage);
	}
}
