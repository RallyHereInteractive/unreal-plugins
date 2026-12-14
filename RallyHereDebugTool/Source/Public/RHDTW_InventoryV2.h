// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "RH_DebugToolWindow.h"
#include "RH_PlayerInventoryV2.h"

class URH_PlayerDirectory;
class URH_PlayerInfoV2;

/**
 * @brief "Inventory V2": the inventory of one player handle of the player directory: state, records grouped by item
 * UUID, orders in flight, create order by loot UUID, redeem promo code and the recent completed orders.
 */
struct FRHDTW_InventoryV2 : public FRH_DebugToolWindow
{
	typedef FRH_DebugToolWindow Super;

	FRHDTW_InventoryV2();
	virtual ~FRHDTW_InventoryV2();

	virtual void Do() override;

protected:
	/** Player picker; returns the chosen handle (created if a UUID was entered) */
	URH_PlayerInfoV2* DoPlayerSelection(URH_PlayerDirectory* Directory);
	void DoInventory(URH_PlayerDirectory* Directory, URH_PlayerInfoV2* Player, URH_PlayerInventoryV2* Inventory);
	void DoRecords(URH_PlayerInventoryV2* Inventory);
	/** Inventory may be null; it is created when an order is sent */
	void DoOrders(URH_PlayerInfoV2* Player, URH_PlayerInventoryV2* Inventory);
	void DoOrderResults();

	/** Binds OnOrderCompleted of the inventory shown (and unbinds the previous one) */
	void BindInventory(URH_PlayerInventoryV2* Inventory);
	void UnbindInventory();

	void HandleOrderCompleted(URH_PlayerInfoV2* Player, const FRH_InventoryOrderResult& Result);
	void HandleOwnOrderComplete(URH_PlayerInfoV2* Player, const FRH_InventoryOrderResult& Result, int32 RequestId);
	void AddOrderResult(const FString& Source, const FRH_InventoryOrderResult& Result);

	struct FOrderResultEntry
	{
		FDateTime Time;
		FString Source;
		FRH_InventoryOrderResult Result;
	};

	/** The player shown */
	FGuid SelectedPlayerUuid;
	FString PlayerUuidInput;
	bool bForceRequest;

	/** Create order inputs */
	FString LootUuidInput;
	int32 OrderQuantity;
	ERHAPI_PlayerOrderEntryType OrderFillType;
	FString PromoCodeInput;

	/** Orders this window sent that have not completed, by request id */
	TMap<int32, FString> OwnOrdersInFlight;
	int32 LastRequestId;

	/** Recent completed orders (OnOrderCompleted and this window's own calls), newest last */
	TArray<FOrderResultEntry> OrderResults;

	TWeakObjectPtr<URH_PlayerInventoryV2> BoundInventory;
	FDelegateHandle OrderCompletedHandle;
};
