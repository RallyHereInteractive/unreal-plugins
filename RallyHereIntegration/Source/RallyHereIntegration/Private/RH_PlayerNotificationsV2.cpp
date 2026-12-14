// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_PlayerNotificationsV2.h"
#include "RH_PlayerInfoV2.h"
#include "RH_PlayerDirectory.h"
#include "RH_PlayerNotifications.h"
#include "RH_NotificationHelpers.h"
#include "RallyHereIntegrationModule.h"
#include "RallyHereAPIAuthContext.h"
#include "Common/RH_AsyncWeb.h"

FRH_NotificationRoute FRH_NotificationRoute::Parse(const FString& Url, const FString& BaseUrl)
{
	FRH_NotificationRoute Route;
	if (Url.IsEmpty() || !RH_BreakApartURL(Url, BaseUrl, Route.Api, Route.Segments))
	{
		Route.Api.Reset();
		Route.Segments.Reset();
		return Route;
	}

	const TArray<FString>& Segments = Route.Segments;
	int32 Index = 0;

	// version: v1, v2, ...
	if (Segments.IsValidIndex(Index) && Segments[Index].Len() >= 2 && (Segments[Index][0] == TCHAR('v') || Segments[Index][0] == TCHAR('V')) && Segments[Index].RightChop(1).IsNumeric())
	{
		Route.Version = Segments[Index];
		++Index;
	}

	// player: player/{uuid} or player/uuid/{uuid}
	if (Segments.IsValidIndex(Index) && Segments[Index] == TEXT("player"))
	{
		int32 UuidIndex = Index + 1;
		if (Segments.IsValidIndex(UuidIndex) && Segments[UuidIndex] == TEXT("uuid"))
		{
			++UuidIndex;
		}

		FGuid PlayerUuid;
		if (Segments.IsValidIndex(UuidIndex) && FGuid::Parse(Segments[UuidIndex], PlayerUuid))
		{
			Route.PlayerUuid = PlayerUuid;
			Index = UuidIndex + 1;
		}
	}

	if (Segments.IsValidIndex(Index))
	{
		Route.ResourceType = Segments[Index];
	}
	if (Segments.IsValidIndex(Index + 1))
	{
		Route.ResourceId = Segments[Index + 1];
	}

	return Route;
}

FRH_NotificationRoute FRH_NotificationRoute::FromNotification(const FRHAPI_Notification& Notification)
{
	FString Url;
	if (!Notification.GetRhUrl(Url))
	{
		return FRH_NotificationRoute();
	}
	return Parse(Url, FRallyHereIntegrationModule::Get().GetBaseURL());
}

///

URH_PlayerNotificationsV2::URH_PlayerNotificationsV2(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, HistorySize(50)
	, MaxRetryDelaySeconds(30.0f)
{
}

void URH_PlayerNotificationsV2::BeginDestroy()
{
	StopStreaming(true);
	Super::BeginDestroy();
}

URH_PlayerInfoV2* URH_PlayerNotificationsV2::GetPlayer() const
{
	return Cast<URH_PlayerInfoV2>(GetOuter());
}

FGuid URH_PlayerNotificationsV2::GetPlayerUuid() const
{
	const URH_PlayerInfoV2* Player = GetPlayer();
	return Player != nullptr ? Player->GetPlayerUuid() : FGuid();
}

void URH_PlayerNotificationsV2::StartStreaming(const FAuthContextPtr& InAuthContext, URH_PlayerNotifications* InV1Source)
{
	UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s] %s (relay V1: %s)"), ANSI_TO_TCHAR(__FUNCTION__), *GetPlayerUuid().ToString(EGuidFormats::DigitsWithHyphensLower), InV1Source != nullptr ? TEXT("yes") : TEXT("no"));

	if (bIsStreaming)
	{
		StopStreaming(false);
	}

	AuthContext = InAuthContext;
	bIsStreaming = true;
	NextRetryDelay = 0.0f;

	if (InV1Source != nullptr)
	{
		V1Source = InV1Source;
		V1SourceHandle = InV1Source->OnNotificationStreamed.AddUObject(this, &URH_PlayerNotificationsV2::OnV1NotificationStreamed);
		return;
	}

	StartLongPoll();
}

void URH_PlayerNotificationsV2::StopStreaming(bool bClearHistory)
{
	bIsStreaming = false;

	if (URH_PlayerNotifications* Source = V1Source.Get())
	{
		Source->OnNotificationStreamed.Remove(V1SourceHandle);
	}
	V1Source.Reset();
	V1SourceHandle.Reset();

	if (LongPollHelper.IsValid())
	{
		LongPollHelper->Cancel(TEXT("Stop notification streaming requested"));
		LongPollHelper.Reset();
	}

	CancelRetry();

	if (bClearHistory)
	{
		History.Reset();
		StreamingCursor.Reset();
	}
}

void URH_PlayerNotificationsV2::CancelRetry()
{
	if (RetryTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(RetryTickerHandle);
		RetryTickerHandle.Reset();
	}
}

void URH_PlayerNotificationsV2::StartLongPoll()
{
	RetryTickerHandle.Reset();

	if (!bIsStreaming)
	{
		return;
	}

	const FAuthContextPtr PinnedAuthContext = AuthContext.Pin();
	if (!PinnedAuthContext.IsValid() || !PinnedAuthContext->IsLoggedIn())
	{
		UE_LOG(LogRallyHereIntegration, Log, TEXT("[%s] Credentials are gone or logged out; notification streaming stops"), ANSI_TO_TCHAR(__FUNCTION__));
		StopStreaming(false);
		return;
	}

	LongPollHelper = MakeShared<FRH_NotificationStreamingLongPollHelper>(PinnedAuthContext, GetPlayerUuid(), StreamingCursor,
		FRH_OnNotificationsStreamedHelperDelegate::CreateUObject(this, &URH_PlayerNotificationsV2::OnLongPollComplete));
	LongPollHelper->Start();
}

void URH_PlayerNotificationsV2::ScheduleLongPoll(bool bPreviousPollSucceeded)
{
	if (!bIsStreaming)
	{
		return;
	}

	if (bPreviousPollSucceeded)
	{
		NextRetryDelay = 0.0f;
		StartLongPoll();
		return;
	}

	// 2 second base increase, doubling, capped
	NextRetryDelay = FMath::Min(2.0f + NextRetryDelay * 2.0f, FMath::Max(2.0f, MaxRetryDelaySeconds));
	CancelRetry();
	RetryTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateWeakLambda(this, [this](float)
	{
		StartLongPoll();
		return false;
	}), NextRetryDelay);
}

void URH_PlayerNotificationsV2::OnLongPollComplete(bool bSuccess, const FString& CursorAfter, float RequestDuration, const FRHAPI_Notifications& NotificationsWrapper)
{
	LongPollHelper.Reset();

	if (!bIsStreaming)
	{
		return;
	}

	if (bSuccess)
	{
		if (const TArray<FRHAPI_Notification>* Notifications = NotificationsWrapper.GetNotificationsOrNull())
		{
			for (const FRHAPI_Notification& Notification : *Notifications)
			{
				DispatchNotification(Notification);
				if (!bIsStreaming)
				{
					// a listener stopped the stream
					return;
				}
			}
		}
		StreamingCursor = CursorAfter;
	}

	ScheduleLongPoll(bSuccess);
}

void URH_PlayerNotificationsV2::OnV1NotificationStreamed(const FRHAPI_Notification& Notification, const FString& APIName, const TArray<FString>& APIParams)
{
	if (bIsStreaming)
	{
		DispatchNotification(Notification);
	}
}

FRH_OnNotificationRoutedNative& URH_PlayerNotificationsV2::OnRouted(const FString& Api)
{
	if (const TSharedRef<FRH_OnNotificationRoutedNative>* Existing = RoutedByApi.Find(Api))
	{
		return Existing->Get();
	}
	return RoutedByApi.Add(Api, MakeShared<FRH_OnNotificationRoutedNative>()).Get();
}

void URH_PlayerNotificationsV2::DispatchNotification(const FRHAPI_Notification& Notification)
{
	if (HistorySize > 0)
	{
		History.Add(Notification);
		if (History.Num() > HistorySize)
		{
			History.RemoveAt(0, History.Num() - HistorySize);
		}
	}

	const FRH_NotificationRoute Route = FRH_NotificationRoute::FromNotification(Notification);
	URH_PlayerInfoV2* Player = GetPlayer();

	UE_LOG(LogRallyHereIntegration, VeryVerbose, TEXT("[%s] api=%s version=%s player=%s type=%s id=%s"), ANSI_TO_TCHAR(__FUNCTION__),
		*Route.Api, *Route.Version, *Route.PlayerUuid.ToString(EGuidFormats::DigitsWithHyphensLower), *Route.ResourceType, *Route.ResourceId);

	// the directory first, so data listeners see refreshed state requests already started
	if (Player != nullptr)
	{
		if (URH_PlayerDirectory* Directory = Player->GetDirectory())
		{
			Directory->HandleNotificationRoute(Player, Notification, Route);
		}
	}

	{
		SCOPED_NAMED_EVENT(RallyHere_BroadcastNotificationV2, FColor::Purple);
		OnNotification.Broadcast(Player, Notification, Route);
		BLUEPRINT_OnNotification.Broadcast(Player, Notification, Route);
	}

	if (Route.IsValid())
	{
		if (const TSharedRef<FRH_OnNotificationRoutedNative>* Routed = RoutedByApi.Find(Route.Api))
		{
			SCOPED_NAMED_EVENT(RallyHere_BroadcastNotificationV2ByApi, FColor::Purple);
			// hold a reference: a listener may add routes (and rehash the map) while it runs
			const TSharedRef<FRH_OnNotificationRoutedNative> Listeners = *Routed;
			Listeners->Broadcast(Player, Notification, Route);
		}
	}
}
