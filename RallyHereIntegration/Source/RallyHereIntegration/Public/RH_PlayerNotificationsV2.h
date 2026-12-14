// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "Containers/Ticker.h"
#include "Notification.h"
#include "Notifications.h"
#include "RH_Common.h"

#include "RH_PlayerNotificationsV2.generated.h"

class URH_PlayerInfoV2;
class URH_PlayerDirectory;
class URH_PlayerNotifications;
class FRH_NotificationStreamingLongPollHelper;

/** @addtogroup PlayerInfoV2
 *  @{
 */

/**
 * @brief A notification's rh_url, parsed once. Shapes seen in the SDK:
 * - /inventory/v2/player/{uuid}/order/{order_id}   (Api inventory, Version v2, ResourceType order, ResourceId order id)
 * - /inventory/v2/player/{uuid}/entitlement/...
 * - /friends/v2/player/{uuid}/...                   /blocked/v2/player/{uuid}/...
 * - /presence/v1/player/uuid/{uuid}                 (PlayerUuid set, no ResourceType)
 * - /session/v1/session/{session_id}                (no player; ResourceType session, ResourceId session id)
 * - /users/v1/login, /users/v1/logout               (ResourceType login / logout)
 * Unknown shapes still fill Api and Segments.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_NotificationRoute
{
	GENERATED_BODY()

	/** @brief The API the url belongs to (first path segment), for example "inventory". Empty if the url could not be parsed. */
	UPROPERTY(BlueprintReadOnly, Category = "Notifications V2")
	FString Api;

	/** @brief The API version segment ("v1", "v2"), if the url has one. */
	UPROPERTY(BlueprintReadOnly, Category = "Notifications V2")
	FString Version;

	/** @brief The player the url names (after "player" or "player/uuid"), if any. */
	UPROPERTY(BlueprintReadOnly, Category = "Notifications V2")
	FGuid PlayerUuid;

	/** @brief The resource type after the player (or after the version if there is no player), for example "order". */
	UPROPERTY(BlueprintReadOnly, Category = "Notifications V2")
	FString ResourceType;

	/** @brief The segment after ResourceType, for example the order id. */
	UPROPERTY(BlueprintReadOnly, Category = "Notifications V2")
	FString ResourceId;

	/** @brief Every path segment after Api, as V1's APIParams. */
	UPROPERTY(BlueprintReadOnly, Category = "Notifications V2")
	TArray<FString> Segments;

	/** @brief True if the url was parsed (Api is set). */
	bool IsValid() const { return !Api.IsEmpty(); }

	/** @brief Parses a notification url; BaseUrl is stripped if the url starts with it. */
	static FRH_NotificationRoute Parse(const FString& Url, const FString& BaseUrl);
	/** @brief Parses a notification's rh_url against the integration's base url. */
	static FRH_NotificationRoute FromNotification(const FRHAPI_Notification& Notification);
};

/** A streamed notification with its parsed route */
DECLARE_MULTICAST_DELEGATE_ThreeParams(FRH_OnNotificationRoutedNative, URH_PlayerInfoV2* /*Player*/, const FRHAPI_Notification& /*Notification*/, const FRH_NotificationRoute& /*Route*/);
/** A streamed notification with its parsed route (Blueprint) */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(FRH_OnNotificationRoutedDynamic, URH_PlayerInfoV2*, Player, const FRHAPI_Notification&, Notification, const FRH_NotificationRoute&, Route);

/**
 * @brief Notifications V2: the notification stream of one player. A subobject of the player's handle, created only
 * where streaming happens (each logged-in local player; see URH_PlayerDirectory::StartNotificationStreaming).
 *
 * Every notification's route is parsed once (FRH_NotificationRoute). The directory maps routes to kinds of player
 * data and marks them stale or refreshes them; raw subscribers use OnNotification or OnRouted(Api).
 *
 * The stream either long-polls on its own (the same API V1 uses) or, when V1 notifications already stream for the
 * player, relays V1's stream so the player is not polled twice.
 */
UCLASS(BlueprintType, Transient)
class RALLYHEREINTEGRATION_API URH_PlayerNotificationsV2 : public UObject
{
	GENERATED_BODY()

public:
	URH_PlayerNotificationsV2(const FObjectInitializer& ObjectInitializer);

	virtual void BeginDestroy() override;

	/** @brief The handle this stream belongs to. */
	UFUNCTION(BlueprintPure, Category = "Notifications V2")
	URH_PlayerInfoV2* GetPlayer() const;

	/** @brief The player's UUID. */
	FGuid GetPlayerUuid() const;

	/**
	 * @brief Starts streaming with the given credentials (must be the player's own). Restarts if already streaming.
	 * @param InAuthContext The player's credentials.
	 * @param V1Source If set, V1's stream for the same player is relayed instead of polling a second time.
	 */
	void StartStreaming(const FAuthContextPtr& InAuthContext, URH_PlayerNotifications* V1Source = nullptr);

	/** @brief Stops streaming. @param bClearHistory Also forget the cursor and the history. */
	void StopStreaming(bool bClearHistory = true);

	/** @brief True while streaming (own long poll or relay). */
	UFUNCTION(BlueprintPure, Category = "Notifications V2")
	bool IsStreaming() const { return bIsStreaming; }

	/** @brief True if the stream relays V1's instead of polling itself. */
	UFUNCTION(BlueprintPure, Category = "Notifications V2")
	bool IsRelayingV1() const { return V1Source.IsValid(); }

	/** @brief The credentials the stream uses. */
	FAuthContextPtr GetAuthContext() const { return AuthContext.Pin(); }

	/** @brief Cursor of the last notification received by the own long poll. */
	UFUNCTION(BlueprintPure, Category = "Notifications V2")
	const FString& GetStreamingCursor() const { return StreamingCursor; }

	/** @brief The last notifications received, oldest first (at most HistorySize). */
	UFUNCTION(BlueprintPure, Category = "Notifications V2")
	const TArray<FRHAPI_Notification>& GetHistory() const { return History; }

	/** @brief Every notification, with its route. */
	FRH_OnNotificationRoutedNative OnNotification;

	/** @brief Every notification, with its route (Blueprint). */
	UPROPERTY(BlueprintAssignable, Category = "Notifications V2", Meta = (DisplayName = "On Notification"))
	FRH_OnNotificationRoutedDynamic BLUEPRINT_OnNotification;

	/** @brief Raw subscription by API name (Route.Api, for example "inventory"); C++ only. */
	FRH_OnNotificationRoutedNative& OnRouted(const FString& Api);

	/** @brief Number of notifications kept in the history. */
	UPROPERTY(EditAnywhere, Category = "Notifications V2")
	int32 HistorySize;

	/** @brief Most seconds to wait before retrying a failed long poll (the wait doubles from 2 s up to this). */
	UPROPERTY(EditAnywhere, Category = "Notifications V2")
	float MaxRetryDelaySeconds;

	/** @brief Dispatches one notification as if streamed (relay, tests). */
	void DispatchNotification(const FRHAPI_Notification& Notification);

protected:
	void StartLongPoll();
	void ScheduleLongPoll(bool bPreviousPollSucceeded);
	void OnLongPollComplete(bool bSuccess, const FString& CursorAfter, float RequestDuration, const FRHAPI_Notifications& Notifications);
	void OnV1NotificationStreamed(const FRHAPI_Notification& Notification, const FString& APIName, const TArray<FString>& APIParams);
	void CancelRetry();

	bool bIsStreaming = false;
	TWeakPtr<RallyHereAPI::FAuthContext> AuthContext;
	TWeakObjectPtr<URH_PlayerNotifications> V1Source;
	FDelegateHandle V1SourceHandle;

	TSharedPtr<FRH_NotificationStreamingLongPollHelper> LongPollHelper;
	FTSTicker::FDelegateHandle RetryTickerHandle;
	float NextRetryDelay = 0.0f;

	UPROPERTY(VisibleInstanceOnly, Category = "Notifications V2")
	FString StreamingCursor;

	UPROPERTY(VisibleInstanceOnly, Category = "Notifications V2")
	TArray<FRHAPI_Notification> History;

	/** Listeners by API name; shared so a broadcast survives a listener adding routes */
	TMap<FString, TSharedRef<FRH_OnNotificationRoutedNative>> RoutedByApi;
};

/** @} */
