// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0
#include "RH_EntitlementSubsystem.h"
#include "RH_EntitlementHelpers.h"

#include "Engine/LocalPlayer.h"
#include "Engine/GameInstance.h"
#include "OnlineSubsystem.h"
#include "RH_GameInstanceBootstrappers.h"
#include "RH_LocalPlayerSubsystem.h"
#include "RH_PlayerInfoSubsystem.h"
// Inventory V2 and Notifications V2
#include "RH_GameInstanceSubsystem.h"
#include "RH_IntegrationSettings.h"
#include "RH_PlayerDirectory.h"
#include "RH_PlayerInfoV2.h"
#include "RH_PlayerInventoryV2.h"
#include "RH_PlayerNotificationsV2.h"
#include "RH_GamesightHelper.h"
#include "Internationalization/Culture.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/FastDecimalFormat.h"

void URH_EntitlementSubsystem::Initialize()
{
	UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));
	Super::Initialize();
}

void URH_EntitlementSubsystem::Deinitialize()
{
	UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));
	UnbindPlayerDirectory(); // drop V2 bindings
	Super::Deinitialize();
}

void URH_EntitlementSubsystem::OnUserChanged(const FGuid& OldPlayerUuid, URH_PlayerInfo* OldLocalPlayerInfo)
{
	UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));
	Super::OnUserChanged(OldPlayerUuid, OldLocalPlayerInfo);

	// clear out old notification binding
	if (OldLocalPlayerInfo != nullptr)
	{
		OldLocalPlayerInfo->GetPlayerNotifications()->OnNotificationStreamedByAPI.FindOrAdd(TEXT("inventory")).RemoveAll(this);
	}

	// add new notification binding
	if (GetLocalPlayerSubsystem()->GetPlayerNotifications() != nullptr)
	{
		GetLocalPlayerSubsystem()->GetPlayerNotifications()->OnNotificationStreamedByAPI.FindOrAdd(TEXT("inventory")).AddUObject(this, &URH_EntitlementSubsystem::HandleNotification);
	}

	// Follow the new user's V2 inventory and notifications
	UnbindPlayerDirectory();
	BindPlayerDirectory();
}

// Listen to Inventory V2 orders and Notifications V2 when the player directory is enabled
void URH_EntitlementSubsystem::BindPlayerDirectory()
{
	const URH_GameInstanceSubsystem* GISubsystem = GetGameInstanceSubsystem();
	URH_PlayerDirectory* Directory = GISubsystem != nullptr ? GISubsystem->GetPlayerDirectory() : nullptr;
	const URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
	if (Directory == nullptr || LPSS == nullptr)
	{
		return;
	}

	BoundDirectory = Directory;
	NotificationRoutedV2Handle = Directory->OnNotificationRouted.AddUObject(this, &URH_EntitlementSubsystem::HandleNotificationRoutedV2);

	const FGuid PlayerUuid = LPSS->GetPlayerUuid();
	URH_PlayerInfoV2* Player = PlayerUuid.IsValid() ? Directory->GetOrCreatePlayer(PlayerUuid) : nullptr;
	URH_PlayerInventoryV2* Inventory = Player != nullptr ? Player->GetOrCreateInventory() : nullptr;
	if (Inventory != nullptr)
	{
		BoundInventoryV2 = Inventory;
		OrderCompletedV2Handle = Inventory->OnOrderCompleted.AddUObject(this, &URH_EntitlementSubsystem::HandleOrderCompletedV2);
	}
}

void URH_EntitlementSubsystem::UnbindPlayerDirectory()
{
	if (URH_PlayerInventoryV2* Inventory = BoundInventoryV2.Get())
	{
		Inventory->OnOrderCompleted.Remove(OrderCompletedV2Handle);
	}
	BoundInventoryV2.Reset();
	OrderCompletedV2Handle.Reset();

	if (URH_PlayerDirectory* Directory = BoundDirectory.Get())
	{
		Directory->OnNotificationRouted.Remove(NotificationRoutedV2Handle);
	}
	BoundDirectory.Reset();
	NotificationRoutedV2Handle.Reset();
}

void URH_EntitlementSubsystem::HandleOrderCompletedV2(URH_PlayerInfoV2* Player, const FRH_InventoryOrderResult& Result)
{
	const URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
	if (Player == nullptr || LPSS == nullptr || Player->GetPlayerUuid() != LPSS->GetPlayerUuid())
	{
		return;
	}

	// V1 inventory sends these itself for the orders it sees; with V1 PlayerInfo on, leave them to it
	if (GetDefault<URH_IntegrationSettings>()->bPlayerInfoSubsystemEnabled)
	{
		return;
	}

	TArray<FOnlineStoreOfferRef> StoreOffers;
	GetCachedStoreOffers(StoreOffers);
	if (StoreOffers.IsEmpty())
	{
		return;
	}

	for (const FRHAPI_PlayerOrderEntry& Entry : Result.Order.Entries)
	{
		SendGamesightPurchaseEvent(Entry, StoreOffers);
	}
}

void URH_EntitlementSubsystem::HandleNotificationRoutedV2(URH_PlayerInfoV2* Player, const FRHAPI_Notification& Notification, const FRH_NotificationRoute& Route)
{
	const URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
	if (LPSS == nullptr || Route.Api != TEXT("inventory") || Route.ResourceType != TEXT("entitlement"))
	{
		return;
	}

	const FGuid PlayerUuid = Route.PlayerUuid.IsValid() ? Route.PlayerUuid : (Player != nullptr ? Player->GetPlayerUuid() : FGuid());
	if (PlayerUuid == LPSS->GetPlayerUuid())
	{
		// an inventory entitlement notification for us; as in V1 there is nothing to do with it yet
		UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s] Entitlement notification %s"), ANSI_TO_TCHAR(__FUNCTION__), *Route.ResourceId);
	}
}

void URH_EntitlementSubsystem::SendGamesightPurchaseEvent(const FRHAPI_PlayerOrderEntry& Entry, const TArray<FOnlineStoreOfferRef>& StoreOffers)
{
	const FString* Sku = Entry.GetExternalItemSkuOrNull();
	if (Sku == nullptr || Sku->IsEmpty())
	{
		return;
	}

	URH_LocalPlayerSubsystem* LPSS = GetRH_LocalPlayerSubsystem();
	ULocalPlayer* LocalPlayer = LPSS != nullptr ? LPSS->GetLocalPlayer() : nullptr;
	UGameInstance* GameInstance = LocalPlayer != nullptr ? LocalPlayer->GetGameInstance() : nullptr;
	if (GameInstance == nullptr)
	{
		return;
	}

	for (const FOnlineStoreOfferRef& Offer : StoreOffers)
	{
		if (Offer->OfferId != *Sku)
		{
			continue;
		}

		if (URHGamesightHelper* GamesightHelper = NewObject<URHGamesightHelper>(this))
		{
			GamesightHelper->Initialize(GameInstance, LocalPlayer);
			FGamesightEventParameters Params;
			Params.TransactionID = Entry.GetExternalTranId();
			Params.EventNameSuffix = *Sku;
			Params.StringFields.Add(FString("revenue_currency"), FString(Offer->CurrencyCode));

			// Gamesight wants the price as a float: FText::AsCurrencyBase without the conversion back to a string (as V1 inventory)
			const FCulture& Culture = *FInternationalization::Get().GetCurrentLocale();
			const FDecimalNumberFormattingRules& FormattingRules = Culture.GetCurrencyFormattingRules(Offer->CurrencyCode);
			const int32 DecimalPlaces = FormattingRules.CultureDefaultFormattingOptions.MaximumFractionalDigits;
			const double Price = static_cast<double>(Offer->NumericPrice) / static_cast<double>(FastDecimalFormat::Pow10(DecimalPlaces));

			Params.DoubleFields.Add(FString("revenue_amount"), Price);
			GamesightHelper->SendEvent(EGamesightEvent::ESE_RealMoneyPurchase, Params);
		}
		return;
	}
}


void URH_EntitlementSubsystem::HandleNotification(const FRHAPI_Notification& Notification, const FString& APIName, const TArray<FString>& APIParams)
{
	UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));
	if (APIName == TEXT("inventory"))	// double checking, but this should be implied
	{
		// extract the session ID from the URL
		// the first API param should be the API version
		// the second API param should be the object type
		if (APIParams.Num() >= 3 && APIParams[0] == TEXT("v2") && APIParams[1] == TEXT("player"))
		{
			// the third API param should be the player UUID
			FGuid PlayerUuid;
			if (FGuid::Parse(APIParams[2], PlayerUuid) && PlayerUuid == GetLocalPlayerSubsystem()->GetPlayerUuid())
			{
				// this is an inventory notification for us!
				if (APIParams.Num() >= 4 && APIParams[3] == "entitlement")
				{
					// TODO
				}
			}
		}
	}
}


void URH_EntitlementSubsystem::SubmitEntitlementsForLoggedInOSS(const FRH_ProcessEntitlementCompletedDelegate& EntitlementProcessorCompleteDelegate, TOptional<ERHAPI_PlatformRegion> Region)
{
	FRH_EntitlementProcessorOSSPurchase::FEntitlementOSSData EntitlementOSSData(GetOSS(), GetRH_LocalPlayerSubsystem()->GetPlatformUserId());;
	
	auto Helper = MakeShared<FRH_EntitlementProcessorOSSPurchase>(
			GetAuthContext(),
			this,
			EntitlementOSSData,
			GetTimerManager(),
			EntitlementProcessorCompleteDelegate,
			Region,
			GetRH_LocalPlayerSubsystem()->GetAnalyticsProvider()
		);
	
	Helper->Start();
}

void URH_EntitlementSubsystem::SubmitEntitlementsForPlatform(ERHAPI_Platform Platform, const FRH_ProcessEntitlementCompletedDelegate& EntitlementProcessorCompleteDelegate, TOptional<ERHAPI_PlatformRegion> Region)
{
	auto ClientType = RH_GetClientTypeFromOSSName(GetEntitlementOSSName());

	auto Helper = MakeShared<FRH_EntitlementProcessor>(
			GetAuthContext(),
			this,
			GetTimerManager(),
			EntitlementProcessorCompleteDelegate,
			Region,
			Platform,
			ClientType,
			GetRH_LocalPlayerSubsystem()->GetAnalyticsProvider()
		);
	
	Helper->Start();
}

void URH_EntitlementSubsystem::QueryStoreOffersById(const TArray<FString>& OfferIds, const FRH_GenericSuccessBlock& Delegate)
{
	if (IOnlineStoreV2Ptr Store = GetStoreSubsystem())
	{
		Store->QueryOffersById(*GetRH_LocalPlayerSubsystem()->GetOSSUniqueId().GetUniqueNetId().Get(),
			OfferIds,
			FOnQueryOnlineStoreOffersComplete::CreateUObject(this, &URH_EntitlementSubsystem::OnQueryStoreOffersById, Delegate)
		);
	}
	else
	{
		Delegate.ExecuteIfBound(false);
	}
}

void URH_EntitlementSubsystem::OnQueryStoreOffersById(bool bSuccess, const TArray<FUniqueOfferId>& Offers, const FString& Error, const FRH_GenericSuccessBlock Delegate)
{
	if (!bSuccess)
	{
		UE_LOG(LogRallyHereIntegration, Error, TEXT("URH_EntitlementSubsystem::OnQueryStoreOffersById returned error %s"), *Error);
	}
	Delegate.ExecuteIfBound(bSuccess);
}

void URH_EntitlementSubsystem::GetCachedStoreOffers(TArray<FOnlineStoreOfferRef>& OutOffers)
{
	if (IOnlineStoreV2Ptr Store = GetStoreSubsystem())
	{
		Store->GetOffers(OutOffers);
	}
}

TMap<FString, FRHAPI_PlatformEntitlementProcessResult>* URH_EntitlementSubsystem::GetEntitlementResults()
{
	return &EntitlementProcessResultMap;
}

IOnlineSubsystem* URH_EntitlementSubsystem::GetOSS() const
{
	if (URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem())
	{
		if (LPSS->GetLocalPlayer() == nullptr)
		{
			return nullptr;
		}

		return LPSS->GetOSS(EntitlementOSSName);
	}

	return nullptr;
}

IOnlinePurchasePtr URH_EntitlementSubsystem::GetPurchaseSubsystem() const
{
	auto OSS = GetOSS();
	if (OSS != nullptr)
	{
		IOnlinePurchasePtr purchase = OSS->GetPurchaseInterface();
		return purchase;
	}

	return nullptr;
}

IOnlineStoreV2Ptr URH_EntitlementSubsystem::GetStoreSubsystem() const
{
	if (URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem())
	{
		if (LPSS->GetLocalPlayer() == nullptr)
		{
			return nullptr;
		}

		IOnlineSubsystem* oss = LPSS->GetOSS();
		if (oss == nullptr)
		{
			return nullptr;
		}

		return oss->GetStoreV2Interface();
	}

	return nullptr;
}

URH_LocalPlayerSubsystem* URH_EntitlementSubsystem::GetRH_LocalPlayerSubsystem() const
{
	return Cast<URH_LocalPlayerSubsystem>(GetOuter());
}

FTimerManager& URH_EntitlementSubsystem::GetTimerManager()
{
	return GetRH_LocalPlayerSubsystem()->GetLocalPlayer()->GetGameInstance()->GetTimerManager();
}

void URH_EntitlementSubsystem::SetEntitlementOSSName(const FName& InEntitlementOSSName)
{
	EntitlementOSSName = InEntitlementOSSName;
}

FName URH_EntitlementSubsystem::GetEntitlementOSSName()
{
	return EntitlementOSSName;
}

