// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"
#include "Containers/Ticker.h"
#include "UObject/Object.h"
#include "RH_Common.h"
#include "RH_PlayerDataTypes.h"
#include "Common/RH_Future.h"
#include "InventoryAPI.h"
#include "InventoryRecord.h"
#include "InventoryPageMeta.h"
#include "PlayerOrder.h"
#include "PlayerOrderCreateInput.h"
#include "PlayerOrderEntryCreateInput.h"
#include "InventoryContextResponse.h"
#include "ItemInventory.h"
#include "PlayerOrderEntryType.h"
#include "InventorySelector.h"
#include "InventoryOperation.h"
#include "XpQuantityTransform.h"
#include "Source.h"

#include "RH_PlayerInventoryV2.generated.h"

class URH_PlayerInfoV2;
class URH_PlayerDirectory;
class URH_CatalogSubsystem;

/** @addtogroup PlayerInfoV2
 *  @{
 */

/**
 * @brief One inventory record of a player: the item's UUID plus the API record (the API keys records by item outside
 * the record). ItemUuid is invalid if the catalog has no UUID for the record's item (yet).
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_InventoryRecordData
{
	GENERATED_BODY()

	/** @brief The item the record is for. */
	UPROPERTY(BlueprintReadOnly, Category = "Inventory V2")
	FGuid ItemUuid;

	/** @brief The record as the API sent it. */
	UPROPERTY(BlueprintReadOnly, Category = "Inventory V2")
	FRHAPI_InventoryRecord Record;

	/** @brief The record's unique id. */
	const FGuid& GetInventoryId() const { return Record.InventoryId; }
	/** @brief The count held by the record. */
	int32 GetCount() const { return Record.Count; }
	/** @brief The bucket of the record (None if the API did not send one). */
	ERHAPI_InventoryBucket GetBucket() const
	{
		const ERHAPI_InventoryBucket* Bucket = Record.GetBucketOrNull();
		return Bucket != nullptr ? *Bucket : ERHAPI_InventoryBucket::None;
	}
	/** @brief True if the record expires; OutExpires is then set. */
	bool GetExpires(FDateTime& OutExpires) const
	{
		const FDateTime* Expires = Record.GetExpiresOrNull();
		if (Expires != nullptr)
		{
			OutExpires = *Expires;
		}
		return Expires != nullptr;
	}
	/** @brief True if the record has an expiry that is in the past at Now. */
	bool IsExpired(const FDateTime& Now) const
	{
		const FDateTime* Expires = Record.GetExpiresOrNull();
		return Expires != nullptr && *Expires < Now;
	}
};

/**
 * @brief A price of an order entry, by item UUID (translated to the integer item id when the order is sent).
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_InventoryOrderPrice
{
	GENERATED_BODY()

	/** @brief The item paid with (a currency). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Inventory V2")
	FGuid PriceItemUuid;

	/** @brief The expected unit price; the server checks it. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Inventory V2")
	int32 Price = 0;
};

/**
 * @brief One entry of an order, by UUID. Mirrors V1's URH_PlayerOrderEntry; UUIDs are translated to integer ids
 * just before the order is sent, and an unknown UUID fails the order.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_InventoryOrderEntry
{
	GENERATED_BODY()

	/** @brief How the entry is filled. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Inventory V2")
	ERHAPI_PlayerOrderEntryType FillType = ERHAPI_PlayerOrderEntryType::PurchaseLoot;

	/** @brief The loot to fill. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Inventory V2")
	FGuid LootUuid;

	/** @brief How many times to fill the loot. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Inventory V2")
	int32 Quantity = 1;

	/** @brief An id the client gives the entry for its own records. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Inventory V2")
	FString ExternalTransactionId;

	/** @brief PurchaseLoot: the expected prices; the server checks them. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Inventory V2")
	TArray<FRH_InventoryOrderPrice> Prices;

	/** @brief PurchaseLoot: a coupon item applied for a discount (invalid: none). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Inventory V2")
	FGuid CouponItemUuid;

	/** @brief Custom data put on the granted inventory. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Inventory V2")
	TMap<FString, FString> CustomData;

	/** @brief CustomLoot: which inventory is selected for modification. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Inventory V2")
	ERHAPI_InventorySelector Selector = ERHAPI_InventorySelector::Own;

	/** @brief CustomLoot: how the selected inventory is modified. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Inventory V2")
	ERHAPI_InventoryOperation Operation = ERHAPI_InventoryOperation::Add;

	/** @brief CustomLoot: how the quantity is transformed. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Inventory V2")
	ERHAPI_XpQuantityTransform XpQuantityTransform = ERHAPI_XpQuantityTransform::None;

	/** @brief CustomLoot: hard upper limit of the quantity (zero: none). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Inventory V2")
	int32 HardQuantityMaximum = 0;

	/** @brief CustomLoot: the quantity is multiplied by the count of this item the player holds (invalid: none). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Inventory V2")
	FGuid QuantityMultInventoryItemUuid;

	/** @brief CustomLoot: time frame for the RentTimeframeLocked selector (zero: none). Time frames have no UUID yet. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Inventory V2")
	int32 TimeFrameId = 0;
};

/**
 * @brief The outcome of an order (CreateOrder, RedeemPromoCode, or an order found by notification or polling).
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_InventoryOrderResult
{
	GENERATED_BODY()

	/** @brief True if the order was accepted and every entry has a result (an entry's result can still be a failure). */
	UPROPERTY(BlueprintReadOnly, Category = "Inventory V2")
	bool bSuccess = false;

	/** @brief The order id (empty if the order was never created). */
	UPROPERTY(BlueprintReadOnly, Category = "Inventory V2")
	FString OrderId;

	/** @brief The player the order is for. */
	UPROPERTY(BlueprintReadOnly, Category = "Inventory V2")
	FGuid PlayerUuid;

	/** @brief The loot requested, in entry order (empty for orders not made through CreateOrder). */
	UPROPERTY(BlueprintReadOnly, Category = "Inventory V2")
	TArray<FGuid> LootUuids;

	/** @brief The promotion code redeemed, for RedeemPromoCode. */
	UPROPERTY(BlueprintReadOnly, Category = "Inventory V2")
	FString PromoCode;

	/** @brief The completed order as the API sent it (empty on failure). */
	UPROPERTY(BlueprintReadOnly, Category = "Inventory V2")
	FRHAPI_PlayerOrder Order;

	/** @brief The items whose inventory the order changed (mapped UUIDs only). */
	UPROPERTY(BlueprintReadOnly, Category = "Inventory V2")
	TArray<FGuid> ChangedItemUuids;

	/** @brief Error of the failed call, if the failure came from the API. */
	UPROPERTY(BlueprintReadOnly, Category = "Inventory V2")
	FRH_ErrorInfo ErrorInfo;

	/** @brief Description of the failure. */
	UPROPERTY(BlueprintReadOnly, Category = "Inventory V2")
	FString ErrorMessage;
};

/** Inventory of a player changed; ItemUuids are the items affected (mapped UUIDs only). */
DECLARE_MULTICAST_DELEGATE_TwoParams(FRH_OnInventoryV2ChangedNative, URH_PlayerInfoV2* /*Player*/, const TArray<FGuid>& /*ItemUuids*/);
/** Inventory of a player changed (Blueprint). */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FRH_OnInventoryV2ChangedDynamic, URH_PlayerInfoV2*, Player, const TArray<FGuid>&, ItemUuids);
/** An order of a player completed and was applied (once per order id). */
DECLARE_MULTICAST_DELEGATE_TwoParams(FRH_OnInventoryOrderCompletedNative, URH_PlayerInfoV2* /*Player*/, const FRH_InventoryOrderResult& /*Result*/);
/** An order of a player completed and was applied (Blueprint). */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FRH_OnInventoryOrderCompletedDynamic, URH_PlayerInfoV2*, Player, const FRH_InventoryOrderResult&, Result);
/** Completion of CreateOrder / RedeemPromoCode. Player is null if the handle is gone. */
DECLARE_DELEGATE_TwoParams(FRH_OnInventoryOrderCompleteDelegate, URH_PlayerInfoV2* /*Player*/, const FRH_InventoryOrderResult& /*Result*/);
/** Completion of CreateOrder / RedeemPromoCode (Blueprint). */
DECLARE_DYNAMIC_DELEGATE_TwoParams(FRH_OnInventoryOrderCompleteDynamicDelegate, URH_PlayerInfoV2*, Player, const FRH_InventoryOrderResult&, Result);

/**
 * @brief Inventory V2: the inventory of one player. A subobject of the player's handle (URH_PlayerInfoV2), created on
 * first use. Fetch it with URH_PlayerDirectory::Request / Watch and ERH_PlayerDataKinds::Inventory.
 *
 * The public interface is UUID only. Item, loot and vendor UUIDs are translated to the API's integer ids through the
 * catalog just before each call; an unknown UUID fails the call. Records of items the catalog has no UUID for are kept
 * (and reconciled) but are not reported until the catalog maps them.
 *
 * Calls use the credentials the directory resolves for the player (never LocalPlayers[0]).
 *
 * Order results: each inventory change's whole `before` record (count, expires, custom data, bucket) is compared with
 * the cache; a match applies `after`, a mismatch re-reads that item. An order is applied once, however often it arrives.
 */
UCLASS(BlueprintType, Transient)
class RALLYHEREINTEGRATION_API URH_PlayerInventoryV2 : public UObject
{
	GENERATED_BODY()

public:
	typedef RallyHereAPI::Traits_GetPlayerInventoryUuid TGetInventory;
	typedef RallyHereAPI::Traits_CreateNewPlayerUuidOrder TCreateOrder;
	typedef RallyHereAPI::Traits_GetPlayerUuidOrderById TGetOrderById;
	typedef RallyHereAPI::Traits_GetPlayerUuidOrders TGetOrders;

	virtual void BeginDestroy() override;

	/** @brief Called once by the handle after creation. */
	void Initialize();

	/** @brief The handle this inventory belongs to. */
	UFUNCTION(BlueprintPure, Category = "Inventory V2")
	URH_PlayerInfoV2* GetPlayer() const;

	/** @brief The player's UUID. */
	FGuid GetPlayerUuid() const;

	/** @brief State of the inventory (the handle's Inventory state). */
	UFUNCTION(BlueprintPure, Category = "Inventory V2")
	const FRH_PlayerDataState& GetState() const;

	// Queries (no copy of the whole inventory)

	/**
	 * @brief Count of an item: the records usable on the player's logged-in platform (bucket rules of the item's
	 * catalog entry) that have not expired. Zero if the item is unknown.
	 */
	UFUNCTION(BlueprintPure, Category = "Inventory V2")
	int32 GetCount(const FGuid& ItemUuid) const;

	/** @brief True if GetCount(ItemUuid) > 0. */
	UFUNCTION(BlueprintPure, Category = "Inventory V2")
	bool HasItem(const FGuid& ItemUuid) const { return GetCount(ItemUuid) > 0; }

	/** @brief True if a usable record without expiry and with a count above zero holds the item (V1 "owned"). */
	UFUNCTION(BlueprintPure, Category = "Inventory V2")
	bool IsOwnedPermanently(const FGuid& ItemUuid) const;

	/** @brief True if a usable record with a future expiry and a count above zero holds the item (V1 "rented"). */
	UFUNCTION(BlueprintPure, Category = "Inventory V2")
	bool IsRented(const FGuid& ItemUuid) const;

	/** @brief Every record of an item (all buckets, expired included). */
	UFUNCTION(BlueprintPure, Category = "Inventory V2")
	TArray<FRH_InventoryRecordData> GetRecords(const FGuid& ItemUuid) const;

	/** @brief The record with an inventory id, if held. */
	UFUNCTION(BlueprintPure, Category = "Inventory V2")
	bool FindRecord(const FGuid& InventoryId, FRH_InventoryRecordData& OutRecord) const;

	/** @brief The items with at least one record (mapped UUIDs only). */
	UFUNCTION(BlueprintPure, Category = "Inventory V2")
	TArray<FGuid> GetItemUuids() const;

	/** @brief UTC server time of the last full inventory read, if any (orders are polled from there). */
	TOptional<FDateTime> GetLastFullInventoryTime() const { return LastFullInventoryTime; }

	// Orders

	/**
	 * @brief Creates an order. Completes when every entry has a result (the order may be processed asynchronously and
	 * is then polled), or on failure. Fails at once if a UUID has no integer id in the catalog.
	 */
	TFuture<FRH_InventoryOrderResult> CreateOrderAsync(const TArray<FRH_InventoryOrderEntry>& Entries, ERHAPI_Source Source = ERHAPI_Source::Client, bool bIsTransaction = false);
	/** @brief As CreateOrderAsync, with a delegate. */
	void CreateOrder(const TArray<FRH_InventoryOrderEntry>& Entries, ERHAPI_Source Source, bool bIsTransaction, const FRH_OnInventoryOrderCompleteDelegate& OnComplete);
	/** @brief Creates an order and calls OnComplete when every entry has a result, or on failure. */
	UFUNCTION(BlueprintCallable, Category = "Inventory V2", Meta = (DisplayName = "Create Order", AutoCreateRefTerm = "OnComplete"))
	void BLUEPRINT_CreateOrder(const TArray<FRH_InventoryOrderEntry>& Entries, ERHAPI_Source Source, bool bIsTransaction, const FRH_OnInventoryOrderCompleteDynamicDelegate& OnComplete);

	/**
	 * @brief Creates an inventory session for the player, for inventory that is scoped to a platform session (session
	 * based grants). Completes true on success. Done once at login by URH_LocalPlayerSubsystem when
	 * bAutoCreateInventorySessionOnLogin is set.
	 */
	TFuture<bool> CreateInventorySessionAsync(TOptional<ERHAPI_InventoryPlatform> Platform);

	/** @brief Redeems a promotion code (an order with one PromotionCode entry). */
	TFuture<FRH_InventoryOrderResult> RedeemPromoCodeAsync(const FString& PromoCode);
	/** @brief As RedeemPromoCodeAsync, with a delegate. */
	void RedeemPromoCode(const FString& PromoCode, const FRH_OnInventoryOrderCompleteDelegate& OnComplete);
	/** @brief Redeems a promotion code. */
	UFUNCTION(BlueprintCallable, Category = "Inventory V2", Meta = (DisplayName = "Redeem Promo Code", AutoCreateRefTerm = "OnComplete"))
	void BLUEPRINT_RedeemPromoCode(const FString& PromoCode, const FRH_OnInventoryOrderCompleteDynamicDelegate& OnComplete);

	/** @brief Fetches an order by id and applies it if complete; if not, it is polled until it is. */
	void FetchOrder(const FString& OrderId);

	/** @brief True while an order is waiting for its results. */
	UFUNCTION(BlueprintPure, Category = "Inventory V2")
	bool HasPendingOrders() const { return PendingOrders.Num() > 0; }

	/** @brief Ids of the orders waiting for their results, from every caller. */
	UFUNCTION(BlueprintPure, Category = "Inventory V2")
	TArray<FString> GetPendingOrderIds() const { TArray<FString> Ids; PendingOrders.GetKeys(Ids); return Ids; }

	/** @brief Two records hold the same values (count, expires, custom data, bucket; same inventory id). */
	static bool RecordsMatch(const FRHAPI_InventoryRecord& A, const FRHAPI_InventoryRecord& B);

	/** @brief True if the order id was applied already. */
	bool WasOrderApplied(const FString& OrderId) const { return AppliedOrderIds.Contains(OrderId); }

	// Events

	/** @brief Fired when records of items change (full or partial read, order). */
	FRH_OnInventoryV2ChangedNative OnInventoryChanged;
	/** @brief Fired when records of items change (full or partial read, order). */
	UPROPERTY(BlueprintAssignable, Category = "Inventory V2", Meta = (DisplayName = "On Inventory Changed"))
	FRH_OnInventoryV2ChangedDynamic BLUEPRINT_OnInventoryChanged;

	/** @brief Fired once per order id when a completed order is applied, whoever made it. Entitlements and analytics listen here. */
	FRH_OnInventoryOrderCompletedNative OnOrderCompleted;
	/** @brief Fired once per order id when a completed order is applied, whoever made it. */
	UPROPERTY(BlueprintAssignable, Category = "Inventory V2", Meta = (DisplayName = "On Order Completed"))
	FRH_OnInventoryOrderCompletedDynamic BLUEPRINT_OnOrderCompleted;

	// For the directory and fetchers (C++ only)

	/**
	 * @brief Reads inventory: all of it (ItemIds empty) or only the given integer item ids. A full read replaces the
	 * cache; a partial read replaces only those items. The future reports success or failure; the caller (the fetcher)
	 * records the state on the handle for full reads.
	 */
	TFuture<FRH_PlayerFetchResult> ReadInventory(const FAuthContextPtr& AuthContext, const TArray<int32>& ItemIds);

	/** @brief A notification said the order changed or completed; fetches it unless it was applied already. */
	void HandleOrderNotification(const FString& OrderId);

	/**
	 * @brief Polls the order feed (orders since the last full read) if it is due, for watched inventories. Needs a
	 * full read first; requests one through the directory if there was none.
	 */
	void PollOrderFeedIfDue(const FDateTime& Now, float IntervalSeconds);

protected:
	struct FPendingOrder
	{
		TArray<TSharedRef<RH::FutureDetail::TPromiseGuard<FRH_InventoryOrderResult>>> Waiters;
		TArray<FGuid> LootUuids;
		FString PromoCode;
		FDateTime Started;
		bool bFetchInFlight = false;
	};

	struct FItemRecords
	{
		/** The item's UUID; invalid while the catalog has none */
		FGuid ItemUuid;
		TArray<FRH_InventoryRecordData> Records;
	};

	/** @brief Credentials for calls about this player. */
	FAuthContextPtr GetAuthContext() const;
	URH_PlayerDirectory* GetDirectory() const;
	URH_CatalogSubsystem* GetCatalog() const;
	/** @brief The platform whose bucket rules apply: the owning credentials' if they are this player's, else presence. */
	ERHAPI_Platform GetBucketPlatform() const;

	/** @brief Integer item id of a UUID, or unset if the catalog has none. */
	TOptional<int32> ToItemId(const FGuid& ItemUuid) const;
	/** @brief UUID of an integer item id; invalid if unmapped (logged once per id). */
	FGuid ToItemUuid(int32 ItemId) const;
	/** @brief The usable, unexpired records of an item, visited. */
	template<typename FuncType>
	void ForEachUsableRecord(const FGuid& ItemUuid, FuncType&& Func) const;

	TFuture<FRH_InventoryOrderResult> SubmitOrder(TCreateOrder::Request&& Request, const TArray<FGuid>& LootUuids, const FString& PromoCode);
	void FillInstanceData(FRHAPI_PlayerOrderCreateInput& Input) const;
	/** @brief Writes the API entries; false with OutError if a UUID has no integer id. */
	bool WriteOrderEntries(const TArray<FRH_InventoryOrderEntry>& Entries, TArray<FRHAPI_PlayerOrderEntryCreateInput>& OutEntries, FString& OutError) const;

	/** @brief Applies a full read. */
	void ApplyFullInventory(const FRHAPI_InventoryContextResponse& Content, const TOptional<FDateTime>& ServerTime);
	/** @brief Applies a read limited to ItemIds. */
	void ApplyPartialInventory(const FRHAPI_InventoryContextResponse& Content, const TArray<int32>& ItemIds);
	/** @brief Replaces the records of one item from an API item inventory (null: none); true if they changed. */
	bool ReplaceItemRecords(int32 ItemId, const FRHAPI_ItemInventory* ItemInventory);

	/**
	 * @brief Handles an order from any source. Not complete (an entry without a result): returns false and keeps or
	 * starts polling it. Complete: applies it once (by order id), fires OnOrderCompleted once, completes any waiters.
	 */
	bool HandleOrder(const FRHAPI_PlayerOrder& Order);
	/** @brief Applies the inventory changes of a completed order; returns the integer items changed and those to re-read. */
	void ApplyOrderChanges(const FRHAPI_PlayerOrder& Order, TSet<int32>& OutChanged, TSet<int32>& OutReread);
	/** @brief Remembers an applied order id (bounded). */
	void MarkOrderApplied(const FString& OrderId);

	void AddPendingOrder(const FString& OrderId, const TSharedPtr<RH::FutureDetail::TPromiseGuard<FRH_InventoryOrderResult>>& Waiter, const TArray<FGuid>& LootUuids, const FString& PromoCode);
	void CompletePendingOrder(const FString& OrderId, const FRH_InventoryOrderResult& Result);
	void EnsurePendingTicker();
	bool OnPendingTick(float DeltaTime);

	void OnCatalogIdMapUpdated();

	/** @brief Queues the changed items for OnInventoryChanged and the handle's OnDataChanged. */
	void NotifyChanged(const TSet<int32>& ItemIds);

	/** @brief Records by integer item id (the API's key). Unmapped items are kept under an invalid UUID. */
	TMap<int32, FItemRecords> ItemRecords;

	/** @brief UTC server time of the last full read (the order feed starts there). */
	TOptional<FDateTime> LastFullInventoryTime;
	/** @brief Paging position of the order feed. */
	FRHAPI_InventoryPageMeta OrderFeedMeta;
	bool bOrderFeedHasMeta = false;
	bool bOrderFeedInFlight = false;
	FDateTime LastOrderFeedPoll = FDateTime(0);

	TMap<FString, FPendingOrder> PendingOrders;
	FTSTicker::FDelegateHandle PendingTickerHandle;

	/** @brief Applied order ids, oldest first (bounded); AppliedOrderIds mirrors it for lookups. */
	TArray<FString> AppliedOrderQueue;
	TSet<FString> AppliedOrderIds;

	/** @brief Integer item ids already logged as unmapped. */
	mutable TSet<int32> LoggedUnmappedItemIds;

	FDelegateHandle CatalogMapHandle;
	TWeakObjectPtr<URH_CatalogSubsystem> BoundCatalog;
};

/** @} */
