// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "Async/TaskGraphInterfaces.h"
#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "InventoryAPI.h"
#include "RH_Common.h"
#include "RH_Properties.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "RallyHereIntegrationModule.h"
#include "RH_SubsystemPluginBase.h"
#include "Tickable.h"

#include "RH_CatalogSubsystem.generated.h"

UDELEGATE()
DECLARE_DYNAMIC_DELEGATE_OneParam(FRH_CatalogCallDynamicDelegate, bool, bSuccess);
RH_LEGACY_DELEGATE(DECLARE_DELEGATE_OneParam(FRH_CatalogCallDelegate, bool);)
DECLARE_RH_CONFORMING_DELEGATE_BLOCK(FRH_CatalogCallBlock, FRH_CatalogCallDelegate, FRH_CatalogCallDynamicDelegate, FRH_LegacyBlockShape_NoErrorInfo)
DECLARE_DELEGATE_OneParam(FRH_CatalogItemUpdatedDelegate, URH_CatalogItem*);
// Fired when the catalog's integer id <-> UUID indexes change or first become ready
DECLARE_MULTICAST_DELEGATE(FRH_OnCatalogIdMapUpdated);

/** @defgroup Catalog RallyHere Catalog
 *  @{
 */

 /**
 * @brief Vendor Request struct used to encapsulate a request to get a vendors and the callback delegate
 */
USTRUCT(BlueprintType)
struct FRHVendorGetRequest
{
	GENERATED_BODY()

public:
	/**
	* @brief Delegate callback when all vendors have been fetched.
	*/
	FRH_CatalogCallBlock Delegate;

	/**
	* @brief Array of outstanding vendor requests to complete this vendor get.
	*/
	UPROPERTY(BlueprintReadWrite, Transient, Category = "Catalog Subsystem | Vendor Get Request")
	TArray<int32> VendorIds;

	UPROPERTY(BlueprintReadWrite, Transient, Category = "Catalog Subsystem | Vendor Get Request")
	bool bRecurseSubvendors;
	UPROPERTY(BlueprintReadWrite, Transient, Category = "Catalog Subsystem | Vendor Get Request")
	bool bSkipCachedVendors;
	
	/**
	* @brief Default Constructor.
	*/
	FRHVendorGetRequest()
		: Delegate(FRH_CatalogCallBlock())
		, bRecurseSubvendors(true)
		, bSkipCachedVendors(true)
	{
	}

	/**
	* @brief Constructor with vendor Id List.
	* @param [in] InVendorIds List of vendor Ids to get.
	*/
	FRHVendorGetRequest(const TArray<int32>& InVendorIds)
		: Delegate(FRH_CatalogCallBlock())
		, bRecurseSubvendors(true)
		, bSkipCachedVendors(true)
	{
		VendorIds.Append(InVendorIds);
	}

	/**
	* @brief Constructor with vendor Id List and callback delegate.
	* @param [in] InDelegate Delegate to call when vendor fetch completes.
	* @param [in] InVendorIds List of vendor Ids to get.
	*/
	FRHVendorGetRequest(const FRH_CatalogCallBlock& InDelegate, const TArray<int32>& InVendorIds)
		: Delegate(InDelegate)
		, bRecurseSubvendors(true)
		, bSkipCachedVendors(true)
	{
		VendorIds.Append(InVendorIds);
	}
};


/**
* @brief Vendor Request struct used to encapsulate a request to get a vendors and the callback delegate
*/
USTRUCT(BlueprintType)
struct FRH_VendorRequestState
{
	GENERATED_BODY()

public:
	TWeakObjectPtr<class URH_CatalogSubsystem> Catalog;
	
	/**
	* @brief Array of outstanding vendor requests to complete this vendor get.
	*/
	UPROPERTY(BlueprintReadWrite, Transient, Category = "Catalog Subsystem | Vendor Get Request")
	FRHVendorGetRequest Request;

	/** @brief A list of vendors received since this request was made */
	TArray<int32> VendorsReceived;
	
	/**
	* @brief Default Constructor.
	*/
	FRH_VendorRequestState()
		: Request()
	{
	}

	/**
	* @brief Constructor with a request and a subsystem
	* @param [in] InCatalog The Catalog Subsystem to use.
	* @param [in] InRequest The request to use.
	*/
	FRH_VendorRequestState(class URH_CatalogSubsystem* InCatalog, const FRHVendorGetRequest& InRequest)
		: Catalog(InCatalog)
		, Request(InRequest)
	{
	}

	/**
	 * @brief Notify that a vendor has been received.
	 * @param [in] VendorId The VendorID received
	 * @param [in] Vendor The Vendor data received
	 */
	void NotifyVendorReceived(int32 VendorId, const FRHAPI_Vendor& Vendor)
	{
		VendorsReceived.Add(VendorId);
	}
	/**
	 * @brief Notify that a vendor has failed to be received.
	 * @param [in] VendorId The VendorID that failed
	 * @return Whether the vendor was awaited and the request should be failed
	 */
	bool NotifyVendorFailure(int32 VendorId)
	{
		if (GetAwaitedVendorIds().Contains(VendorId))
		{
			return true;
		}

		return false;
	}

	/**
	 * @brief Get a list of all currently known vendors associated with this request
	 */
	TArray<int32> GetAllKnownVendorIds() const;
	/**
	 * @brief Get a list of all currently known vendors this request is waiting on
	 */
	TArray<int32> GetAwaitedVendorIds() const;
	/**
	 * @brief Check if all vendors have been received, and fire delegate if so
	 * @param OutAwaitedVendors List of vendors that are still awaited
	 * @return If all vendors have been received
	 */
	bool IsComplete(TArray<int32>& OutAwaitedVendors) const
	{
		OutAwaitedVendors = GetAwaitedVendorIds();
		return OutAwaitedVendors.Num() == 0;
	}
};

// Two-way integer id <-> UUID index for one catalog type (V2 is UUID only, the API is integer only)
/**
 * @brief Two-way index between a catalog type's integer id and its UUID. Entries without a valid UUID are not indexed.
 */
struct RALLYHEREINTEGRATION_API FRH_CatalogIdUuidIndex
{
	/**
	 * @brief Sets the UUID of an id, replacing any earlier one. A null or invalid UUID removes the id.
	 * @param [in] Id The integer id.
	 * @param [in] Uuid The UUID of the entry, or nullptr if it has none.
	 * @param [in] TypeName Name of the catalog type, for logging.
	 * @return True if the index changed.
	 */
	bool Set(int32 Id, const FGuid* Uuid, const TCHAR* TypeName);
	/** @brief Removes an id and its UUID. Returns true if the index changed. */
	bool Remove(int32 Id);
	/** @brief Removes every entry. Returns true if the index changed. */
	bool Reset();
	/** @brief Gets the UUID of an id, if known. */
	TOptional<FGuid> FindUuid(int32 Id) const
	{
		if (const FGuid* Found = IdToUuid.Find(Id))
		{
			return *Found;
		}
		return TOptional<FGuid>();
	}
	/** @brief Gets the id of a UUID, if known. */
	TOptional<int32> FindId(const FGuid& Uuid) const
	{
		if (Uuid.IsValid())
		{
			if (const int32* Found = UuidToId.Find(Uuid))
			{
				return *Found;
			}
		}
		return TOptional<int32>();
	}
	/** @brief Number of indexed ids. */
	int32 Num() const { return IdToUuid.Num(); }

private:
	TMap<int32, FGuid> IdToUuid;
	TMap<FGuid, int32> UuidToId;
};

/**
 * @brief class used to define a Catalog Item.
 */
UCLASS(BlueprintType)
class RALLYHEREINTEGRATION_API URH_CatalogItem : public UObject
{
	GENERATED_BODY()
public:
	/**
	 * @brief Gets the Item Id.
	 */
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem | Catalog Item")
	int32 GetItemId() const { return ItemId; }
	/**
	 * @brief Gets the Item Type.
	 */
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem | Catalog Item")
	ERHAPI_ItemType GetType() const { return Type; }
	/**
	 * @brief Gets the Item Id of the referenced item.
	 */
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem | Catalog Item")
	int32 GetRefItemId() const { return RefItemId; }
	/**
	 * @brief Gets item availability flags.
	 */
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem | Catalog Item")
	int32 GetAvailabilityFlags() const { return AvailabilityFlags; }
	/**
	 * @brief Gets the entitled loot id.
	 */
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem | Catalog Item")
	int32 GetEntitledLootId() const { return EntitledLootId; }
	/**
	 * @brief Gets the Xp Table associated with the item.
	 */
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem | Catalog Item")
	int32 GetLevelXpTableId() const { return LevelXpTableId; }
	/**
	 * @brief Gets the Vendor that grants rewards based on inventory count of the item.
	 */
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem | Catalog Item")
	int32 GetLevelVendorId() const { return LevelVendorId; }
	/**
	 * @brief Gets the Item Id of the currency type this can discount.
	 */
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem | Catalog Item")
	int32 GetCouponDiscountCurrencyItemId() const { return CouponDiscountCurrencyItemId; }
	/**
	 * @brief Gets the precentage of the discount this item applies.
	 */
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem | Catalog Item")
	float GetCouponDiscountPercentage() const { return CouponDiscountPercentage; }
	/**
	 * @brief Gets if it will be consumed when used.
	 */
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem | Catalog Item")
	bool GetCouponConsumeOnUse() const { return CouponConsumeOnUse; }
	/**
	 * @brief Gets the set of rules of what platforms this item is available on.
	 */
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem | Catalog Item")
	const FString& GetItemInventoryBucketUseRulesetId() const { return ItemInventoryBucketUseRuleSetId; }
	/**
	 * @brief Gets the list of loot ids this coupon can be applied to.
	 */
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem | Catalog Item")
	const TArray<int32>& GetCouponDiscountLoot() const { return CouponDiscountLoot; }
	/**
	 * @brief The identifier for the versioning of the item.
	 */
	UPROPERTY(Transient)
	FString ETag;
	/**
	 * @brief Copy of the underlying Catalog item.
	 */
	UPROPERTY(Transient)
	FRHAPI_Item APIItem;
	/**
	 * @brief Sets up the fata in the Catalog Item.
	 * @param CatalogItem The API layer item to initialize from.
	 * @param InItemId The Item Id.
	 */
	void InitializeFromCatalogItem(const FRHAPI_Item& CatalogItem, int32 InItemId)
	{
		ItemId = InItemId;

		int32 inId = 0;

		CatalogItem.GetType(Type);
		CatalogItem.GetRefItemId(inId);
		RefItemId = inId;
		CatalogItem.GetAvailabilityFlags(AvailabilityFlags);
		inId = 0;
		CatalogItem.GetEntitledLootId(inId);
		EntitledLootId = inId;
		CatalogItem.GetLevelXpTableId(LevelXpTableId);
		CatalogItem.GetLevelVendorId(LevelVendorId);
		inId = 0;
		CatalogItem.GetCouponDiscountCurrencyItemId(inId);
		CouponDiscountCurrencyItemId = inId;
		CatalogItem.GetCouponDiscountPercentage(CouponDiscountPercentage);
		CatalogItem.GetCouponConsumeOnUse(CouponConsumeOnUse);
		CatalogItem.GetInventoryBucketUseRuleSetId(ItemInventoryBucketUseRuleSetId);

		if (const auto InCouponDiscountLoot = CatalogItem.GetCouponDiscountLootOrNull())
		{
			CouponDiscountLoot.Append(*InCouponDiscountLoot);
		}
		APIItem = CatalogItem;
	}

	/**
	 * @brief Clears all the data for the item.
	 */
	void Clear()
	{
		ItemId = int32();
		ETag = FString();
		Type = ERHAPI_ItemType::Unit;
		RefItemId = int32();
		AvailabilityFlags = 0;
		EntitledLootId = int32();
		LevelXpTableId = 0;
		LevelVendorId = 0;
		CouponDiscountCurrencyItemId = int32();
		CouponDiscountPercentage = 0.0;
		CouponConsumeOnUse = false;
		ItemInventoryBucketUseRuleSetId ={};
		CouponDiscountLoot.Empty();
	}

protected:
	/** @brief The Item Id. */
	UPROPERTY(Transient)
	int32 ItemId;
	/** @brief The Item Type. */
	UPROPERTY(Transient)
	ERHAPI_ItemType Type;
	/** @brief The Ref Item Id. */
	UPROPERTY(Transient)
	int32 RefItemId;
	/** @brief The Availability Flags. */
	UPROPERTY(Transient)
	int32 AvailabilityFlags;
	/** @brief The Entitled Loot Id. */
	UPROPERTY(Transient)
	int32 EntitledLootId;
	/** @brief The Associated Xp Table Id. */
	UPROPERTY(Transient)
	int32 LevelXpTableId;
	/** @brief The Associated Loot Table if an Xp Table is used. */
	UPROPERTY(Transient)
	int32 LevelVendorId;
	/** @brief The Item Id this can be used to discount purchases with when used as a coupon. */
	UPROPERTY(Transient)
	int32 CouponDiscountCurrencyItemId;
	/** @brief The percentage of discount this gives when used as a coupon. */
	UPROPERTY(Transient)
	float CouponDiscountPercentage;
	/** @brief If set, then when used as a coupon, remove this from inventory. */
	UPROPERTY(Transient)
	bool CouponConsumeOnUse;
	/** @brief The inventory use ruleset this item uses. */
	UPROPERTY(Transient)
	FString ItemInventoryBucketUseRuleSetId;
	/** @brief List of Loot Table Items this item can be used as a coupon for. */
	UPROPERTY(Transient)
	TArray<int32> CouponDiscountLoot;
};

/**
 * @brief Class used to help track and interact with the catalog to get Items, Vendors, and their data.
 */
UCLASS(Config = RallyHereIntegration, BlueprintType)
class RALLYHEREINTEGRATION_API URH_CatalogSubsystem : public URH_GameInstanceSubsystemPlugin, public FTickableGameObject
{
	GENERATED_BODY()

public:
	/** @brief Type Define for Get Catalog calls. */
	typedef RallyHereAPI::Traits_GetCatalogAll TGetCatalogAll;
	/** @brief Type Define for Get Catalog Xp calls. */
	typedef RallyHereAPI::Traits_GetCatalogXpAll TGetCatalogXpAll;
	/** @brief Type Define for Get Catalog Inventory Bucket Use Rule Set calls. */
	typedef RallyHereAPI::Traits_GetCatalogInventoryBucketUseRuleSetsAll TGetCatalogInventoryBucketUseRuleSetsAll;
	/** @brief Type Define for Get Catalog Price Point calls. */
	typedef RallyHereAPI::Traits_GetCatalogPricePointsAll TGetCatalogPricePointsAll;
	/** @brief Type Define for Get Catalog Time Frame calls. */
	typedef RallyHereAPI::Traits_GetCatalogTimeFramesAll TGetCatalogTimeFramesAll;
	/** @brief Type Define for Get Catalog Vendor calls. */
	typedef RallyHereAPI::Traits_GetCatalogVendor TGetCatalogVendor;
	/** @brief Type Define for Get Catalog Vendor All calls. */
	typedef RallyHereAPI::Traits_GetCatalogVendorsAll TGetCatalogVendorsAll;
	/** @brief Type Define for Get Catalog Item calls. */
	typedef RallyHereAPI::Traits_GetCatalogItem TGetCatalogItem;
	/** @brief Type Define for Get Catalog Loot calls. */
	typedef RallyHereAPI::Traits_GetCatalogLoot TGetCatalogLoot;

	/**
	 * @brief Initialize the subsystem.
	 */
	virtual void Initialize() override;
	/**
	 * @brief Safely tears down the subsystem.
	 */
	virtual void Deinitialize() override;
	/**
	* @brief Gets the entire catalog at once.
	* @param [in] Delegate Callback when the API call is complete.
	*/
	void GetCatalogAll(const FRH_CatalogCallBlock& Delegate = FRH_CatalogCallBlock());
	/** @private */
	UFUNCTION(BlueprintCallable, Category = "Catalog Subsystem", meta = (DisplayName = "Get Catalog All", AutoCreateRefTerm = "Delegate"))
	void BLUEPRINT_GetCatalogAll(const FRH_CatalogCallDynamicDelegate& Delegate) { GetCatalogAll(Delegate); }
	/**
	* @brief Gets all of the xp tables in the catalog.
	* @param [in] Delegate Callback when the API call is complete.
	*/
	void GetCatalogXpAll(const FRH_CatalogCallBlock& Delegate = FRH_CatalogCallBlock());
	/** @private */
	UFUNCTION(BlueprintCallable, Category = "Catalog Subsystem", meta = (DisplayName = "Get Catalog Xp All", AutoCreateRefTerm = "Delegate"))
	void BLUEPRINT_GetCatalogXpAll(const FRH_CatalogCallDynamicDelegate& Delegate) { GetCatalogXpAll(Delegate); }
	/**
	* @brief Gets a specific item from the catalog.
	* @param [in] ItemId The item id of the item to get.
	* @param [in] Delegate Callback when the API call is complete.
	*/
	void GetCatalogItem(int32 ItemId, const FRH_CatalogCallBlock& Delegate = FRH_CatalogCallBlock());
	/** @private */
	UFUNCTION(BlueprintCallable, Category = "Catalog Subsystem", meta = (DisplayName = "Get Catalog Item", AutoCreateRefTerm = "Delegate"))
	void BLUEPRINT_GetCatalogItem(int32 ItemId, const FRH_CatalogCallDynamicDelegate& Delegate) { GetCatalogItem(ItemId, Delegate); }
	/**
	* @brief Gets a specific loot from the catalog.
	* @param [in] ItemId The loot id of the item to get.
	* @param [in] Delegate Callback when the API call is complete.
	*/
	void GetCatalogLoot(int32 LootId, const FRH_CatalogCallBlock& Delegate = FRH_CatalogCallBlock());
	/** @private */
	UFUNCTION(BlueprintCallable, Category = "Catalog Subsystem", meta = (DisplayName = "Get Catalog Loot", AutoCreateRefTerm = "Delegate"))
	void BLUEPRINT_GetCatalogLoot(int32 ItemId, const FRH_CatalogCallDynamicDelegate& Delegate) { GetCatalogLoot(ItemId, Delegate); }
	/**
	* @brief Gets all of the inventory bucket rulesets from the catalog.
	* @param [in] Delegate Callback when the API call is complete.
	*/
	void GetCatalogInventoryBucketUseRuleSetsAll(const FRH_CatalogCallBlock& Delegate = FRH_CatalogCallBlock());
	/** @private */
	UFUNCTION(BlueprintCallable, Category = "Catalog Subsystem", meta = (DisplayName = "Get Catalog Inventory Bucket Use Rulesets All", AutoCreateRefTerm = "Delegate"))
	void BLUEPRINT_GetCatalogInventoryBucketUseRuleSetsAll(const FRH_CatalogCallDynamicDelegate& Delegate) { GetCatalogInventoryBucketUseRuleSetsAll(Delegate); }
	/**
	* @brief Gets all of the price points from the catalog.
	* @param [in] Delegate Callback when the API call is complete.
	*/
	void GetCatalogPricePointsAll(const FRH_CatalogCallBlock& Delegate = FRH_CatalogCallBlock());
	/** @private */
	UFUNCTION(BlueprintCallable, Category = "Catalog Subsystem", meta = (DisplayName = "Get Catalog Price Points All", AutoCreateRefTerm = "Delegate"))
	void BLUEPRINT_GetCatalogPricePointsAll(const FRH_CatalogCallDynamicDelegate& Delegate) { GetCatalogPricePointsAll(Delegate); }
	/**
	* @brief Gets all of the time frames from the catalog.
	* @param [in] Delegate Callback when the API call is complete.
	*/
	void GetCatalogTimeFramesAll(const FRH_CatalogCallBlock& Delegate = FRH_CatalogCallBlock());
	/** @private */
	UFUNCTION(BlueprintCallable, Category = "Catalog Subsystem", meta = (DisplayName = "Get Catalog Time Frames All", AutoCreateRefTerm = "Delegate"))
	void BLUEPRINT_GetCatalogTimeFramesAll(const FRH_CatalogCallDynamicDelegate& Delegate) { GetCatalogTimeFramesAll(Delegate); }
	/**
	* @brief Gets the vendors requested as well as their sub vendors.
	* @param [in] VendorRequest The vendor request data for the call with list of vendors and callback on complete.
	* @param [in] bRecurseSubvendors Whether to recursively request subvendors, DEPRECATED
	*/
	void GetCatalogVendor(const FRHVendorGetRequest& VendorRequest);
	/** @private */
	UFUNCTION(BlueprintCallable, Category = "Catalog Subsystem", meta = (DisplayName = "Get Catalog Vendor", AutoCreateRefTerm = "Delegate"))
	void BLUEPRINT_GetCatalogVendor(const FRHVendorGetRequest& VendorRequest) { GetCatalogVendor(VendorRequest); }
	/**
	* @brief Gets the all catalog vendors.
	* @param [in] Delegate Callback when the API call is complete.
	*/
	void GetCatalogVendorsAll(const FRH_CatalogCallBlock& Delegate = FRH_CatalogCallBlock());
	/** @private */
	UFUNCTION(BlueprintCallable, Category = "Catalog Subsystem", meta = (DisplayName = "Get Catalog Vendors All", AutoCreateRefTerm = "Delegate"))
	void BLUEPRINT_GetCatalogVendorsAll(const FRH_CatalogCallDynamicDelegate& Delegate) { GetCatalogVendorsAll(Delegate); }
	/**
	* @brief Gets a cached Xp Table.
	* @param [in] XpTableId The xp table id of the xp table to get.
	* @param [out] XpTable The xp table to be returned.
	* @return If true, the Xp Table was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetXpTable(int32 XpTableId, FRHAPI_XpTable& XpTable) const;
	const FRHAPI_XpTable* GetXpTableById(int32 XpTableId) const { return XpTables.Find(XpTableId); }
	/**
	* @brief Gets a cached vendor item by its loot id.
	* @param [in] LootId The Loot Id used to look up the vendor item.
	* @param [out] LootItem The loot item to be returned.
	* @return If true, the loot item was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetVendorItemByLootId(int32 LootId, FRHAPI_Loot& LootItem) const
	{
		if (auto const& findItem = CatalogLootItems.Find(LootId))
		{
			LootItem = *findItem;
			return true;
		}
		return false;
	}
	/**
	* @brief Gets a cached loot by its loot id.
	* @param [in] LootId The Loot Id used to look up the vendor item.
	* @return LootItem The loot item if found, else null
	*/
	FRHAPI_Loot* GetLootByLootId(int32 LootId)
	{
		return CatalogLootItems.Find(LootId);
	}
	/**
	* @brief Gets a cached loot by its loot id.
	* @param [in] LootId The Loot Id used to look up the vendor item.
	* @return LootItem The loot item if found, else null
	*/
	const FRHAPI_Loot* GetLootByLootId(int32 LootId) const
	{
		return CatalogLootItems.Find(LootId);
	}
	/**
	* @brief Gets a cached catalog item by its item id.
	* @param [in] ItemId The Item Id used to look up the catalog item.
	* @return The catalog item if found, otherwise nullptr.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	URH_CatalogItem* GetCatalogItemByItemId(int32 ItemId) const
	{
		if (auto const& findItem = CatalogItems.Find(ItemId))
		{
			return *findItem;
		}
		return nullptr;
	}
	/**
	* @brief Gets a cached vendor by its vendor id.
	* @param [in] VendorId The Vendor Id used to look up the vendor.
	* @param [out] Vendor The vendor to be returned.
	* @return If true, the vendor was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetVendorById(int32 VendorId, FRHAPI_Vendor& Vendor) const
	{
		if (auto const& findVendor = CatalogVendors.Find(VendorId))
		{
			Vendor = *findVendor;
			return true;
		}
		return false;
	}
	/**
	* @brief Gets a cached price point by its price point guid.
	* @param [in] PricePointGuid The price point guid used to look up the vendor.
	* @param [out] PricePoint The price point to be returned.
	* @return If true, the price point was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetPricePointById(const FGuid& PricePointGuid, FRHAPI_PricePoint& PricePoint) const
	{
		if (PricePointGuid.IsValid())
		{
			if (auto const& findPricePoint = CatalogPricePoints.Find(PricePointGuid))
			{
				PricePoint = *findPricePoint;
				return true;
			}
		}
		return false;
	}
	/**
	* @brief Gets a cached time frame by its Time Frame Id.
	* @param [in] TimeFrameId The id used to look up the time frame.
	* @param [out] TimeFrame The time frame to be returned.
	* @return If true, the time frame was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetTimeFrameById(int32 TimeFrameId, FRHAPI_TimeFrame& TimeFrame) const
	{
		if (auto const& findPricePoint = TimeFrames.Find(TimeFrameId))
		{
			TimeFrame = *findPricePoint;
			return true;
		}
		return false;
	}
	/**
	* @brief Checks if the ruleset can use the platform for the bucket.
	* @param [in] InventoryBucketRulesetId The ruleset bucket to be used to evaluate the usage.
	* @param [in] TargetBucket The bucket that should be used to evaluate the usage.
	* @param [in] ItemInventoryBucket The bucket the item is in that is being evaluated.
	* @return If true, the item can be used for the specified bucket.
	*/
	bool CanRulesetUsePlatformForBucket(const FString& InventoryBucketRulesetId, ERHAPI_InventoryBucket TargetBucket, ERHAPI_InventoryBucket ItemInventoryBucket, bool* OutSuccess = nullptr) const;
	/**
	* @brief Gets the cached vendors.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	const TMap<int32, FRHAPI_Vendor>& GetVendors() const { return CatalogVendors; }
	/**
	* @brief Gets the cached catalog items
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	const TMap<int32, URH_CatalogItem*>& GetCatalogItems() const { return CatalogItems; }
	/**
	* @brief Gets the xp tables.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	const TMap<int32, FRHAPI_XpTable>& GetXpTables() const { return XpTables; }
	/**
	* @brief Gets the cached inventory bucket rule sets.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	const TMap<FString, FRHAPI_InventoryBucketUseRuleSet>& GetInventoryBucketUseRuleSets() const { return InventoryBucketUseRuleSets; }
	/**
	* @brief Gets the cached price points.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	const TMap<FGuid, FRHAPI_PricePoint>& GetPricePoints() const { return CatalogPricePoints; }
	/**
	* @brief Gets the cached time frames.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	const TMap<int32, FRHAPI_TimeFrame>& GetTimeFrames() const { return TimeFrames; }
	// UUID lookups and integer id <-> UUID translation for items, loot, vendors and XP tables.
	// Only entries that are in the catalog cache and carry a UUID can be found; a missing mapping returns false.
	/**
	* @brief Gets a cached catalog item by its item UUID.
	* @param [in] ItemUuid The item UUID.
	* @return The catalog item if found, otherwise nullptr.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	URH_CatalogItem* GetCatalogItemByUuid(const FGuid& ItemUuid) const;
	/**
	* @brief Gets a cached item by its item UUID.
	* @param [in] ItemUuid The item UUID.
	* @param [out] Item The item to be returned.
	* @return If true, the item was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetItemByUuid(const FGuid& ItemUuid, FRHAPI_Item& Item) const;
	/**
	* @brief Gets a cached loot by its loot UUID.
	* @param [in] LootUuid The loot UUID.
	* @param [out] Loot The loot to be returned.
	* @return If true, the loot was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetLootByUuid(const FGuid& LootUuid, FRHAPI_Loot& Loot) const;
	/** @brief Gets a cached loot by its loot UUID, or nullptr. */
	const FRHAPI_Loot* FindLootByUuid(const FGuid& LootUuid) const;
	/**
	* @brief Gets a cached vendor by its vendor UUID.
	* @param [in] VendorUuid The vendor UUID.
	* @param [out] Vendor The vendor to be returned.
	* @return If true, the vendor was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetVendorByUuid(const FGuid& VendorUuid, FRHAPI_Vendor& Vendor) const;
	/** @brief Gets a cached vendor by its vendor UUID, or nullptr. */
	const FRHAPI_Vendor* FindVendorByUuid(const FGuid& VendorUuid) const;
	/**
	* @brief Gets a cached XP table by its XP table UUID.
	* @param [in] XpTableUuid The XP table UUID.
	* @param [out] XpTable The XP table to be returned.
	* @return If true, the XP table was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetXpTableByUuid(const FGuid& XpTableUuid, FRHAPI_XpTable& XpTable) const;
	/** @brief Gets a cached XP table by its XP table UUID, or nullptr. */
	const FRHAPI_XpTable* FindXpTableByUuid(const FGuid& XpTableUuid) const;
	/**
	* @brief Translates an item UUID to its integer item id.
	* @param [in] ItemUuid The item UUID.
	* @param [out] ItemId The item id, or 0 if not found.
	* @return If true, the item id was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetItemIdForUuid(const FGuid& ItemUuid, int32& ItemId) const;
	/**
	* @brief Translates an integer item id to its item UUID.
	* @param [in] ItemId The item id.
	* @param [out] ItemUuid The item UUID, or an invalid guid if not found.
	* @return If true, the item UUID was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetItemUuidForId(int32 ItemId, FGuid& ItemUuid) const;
	/** @brief Translates an item UUID to its integer item id, if known. */
	TOptional<int32> FindItemIdForUuid(const FGuid& ItemUuid) const { return ItemUuidIndex.FindId(ItemUuid); }
	/** @brief Translates an integer item id to its item UUID, if known. */
	TOptional<FGuid> FindItemUuidForId(int32 ItemId) const { return ItemUuidIndex.FindUuid(ItemId); }
	/**
	* @brief Translates a loot UUID to its integer loot id.
	* @param [in] LootUuid The loot UUID.
	* @param [out] LootId The loot id, or 0 if not found.
	* @return If true, the loot id was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetLootIdForUuid(const FGuid& LootUuid, int32& LootId) const;
	/**
	* @brief Translates an integer loot id to its loot UUID.
	* @param [in] LootId The loot id.
	* @param [out] LootUuid The loot UUID, or an invalid guid if not found.
	* @return If true, the loot UUID was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetLootUuidForId(int32 LootId, FGuid& LootUuid) const;
	/** @brief Translates a loot UUID to its integer loot id, if known. */
	TOptional<int32> FindLootIdForUuid(const FGuid& LootUuid) const { return LootUuidIndex.FindId(LootUuid); }
	/** @brief Translates an integer loot id to its loot UUID, if known. */
	TOptional<FGuid> FindLootUuidForId(int32 LootId) const { return LootUuidIndex.FindUuid(LootId); }
	/**
	* @brief Translates a vendor UUID to its integer vendor id.
	* @param [in] VendorUuid The vendor UUID.
	* @param [out] VendorId The vendor id, or 0 if not found.
	* @return If true, the vendor id was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetVendorIdForUuid(const FGuid& VendorUuid, int32& VendorId) const;
	/**
	* @brief Translates an integer vendor id to its vendor UUID.
	* @param [in] VendorId The vendor id.
	* @param [out] VendorUuid The vendor UUID, or an invalid guid if not found.
	* @return If true, the vendor UUID was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetVendorUuidForId(int32 VendorId, FGuid& VendorUuid) const;
	/** @brief Translates a vendor UUID to its integer vendor id, if known. */
	TOptional<int32> FindVendorIdForUuid(const FGuid& VendorUuid) const { return VendorUuidIndex.FindId(VendorUuid); }
	/** @brief Translates an integer vendor id to its vendor UUID, if known. */
	TOptional<FGuid> FindVendorUuidForId(int32 VendorId) const { return VendorUuidIndex.FindUuid(VendorId); }
	/**
	* @brief Translates an XP table UUID to its integer XP table id.
	* @param [in] XpTableUuid The XP table UUID.
	* @param [out] XpTableId The XP table id, or 0 if not found.
	* @return If true, the XP table id was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetXpTableIdForUuid(const FGuid& XpTableUuid, int32& XpTableId) const;
	/**
	* @brief Translates an integer XP table id to its XP table UUID.
	* @param [in] XpTableId The XP table id.
	* @param [out] XpTableUuid The XP table UUID, or an invalid guid if not found.
	* @return If true, the XP table UUID was found.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool GetXpTableUuidForId(int32 XpTableId, FGuid& XpTableUuid) const;
	/** @brief Translates an XP table UUID to its integer XP table id, if known. */
	TOptional<int32> FindXpTableIdForUuid(const FGuid& XpTableUuid) const { return XpTableUuidIndex.FindId(XpTableUuid); }
	/** @brief Translates an integer XP table id to its XP table UUID, if known. */
	TOptional<FGuid> FindXpTableUuidForId(int32 XpTableId) const { return XpTableUuidIndex.FindUuid(XpTableId); }
	// Resolve FRH_ItemId / FRH_LootId (GUID + legacy integer side by side) to either side,
	// so content that has only one half filled works with both V1 (integer) and V2 (UUID) inventory
	/**
	* @brief Gets the item UUID of an item id: its GUID if valid, else the catalog's UUID for its legacy integer id.
	* @param [in] ItemId The item id.
	* @return The item UUID, or an invalid guid if the id has neither.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	FGuid ResolveItemUuid(const FRH_ItemId& ItemId) const;
	/**
	* @brief Gets the legacy integer id of an item id: its legacy id if set, else the catalog's integer id for its GUID.
	* @param [in] ItemId The item id.
	* @return The integer item id, or INDEX_NONE if the id has neither.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	int32 ResolveItemLegacyId(const FRH_ItemId& ItemId) const;
	/**
	* @brief Makes an item id from an item UUID, with the legacy integer id filled in when the catalog knows it.
	* @param [in] ItemUuid The item UUID.
	* @return The item id.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	FRH_ItemId MakeItemId(const FGuid& ItemUuid) const;
	/**
	* @brief Makes an item id from a legacy integer item id, with the UUID filled in when the catalog knows it.
	* @param [in] LegacyItemId The integer item id.
	* @return The item id.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	FRH_ItemId MakeItemIdFromLegacyId(int32 LegacyItemId) const;
	/**
	* @brief Gets the loot UUID of a loot id: its GUID if valid, else the catalog's UUID for its legacy integer id.
	* @param [in] LootId The loot id.
	* @return The loot UUID, or an invalid guid if the id has neither.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	FGuid ResolveLootUuid(const FRH_LootId& LootId) const;
	/**
	* @brief Gets the legacy integer id of a loot id: its legacy id if set, else the catalog's integer id for its GUID.
	* @param [in] LootId The loot id.
	* @return The integer loot id, or INDEX_NONE if the id has neither.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	int32 ResolveLootLegacyId(const FRH_LootId& LootId) const;
	/**
	* @brief Makes a loot id from a loot UUID, with the legacy integer id filled in when the catalog knows it.
	* @param [in] LootUuid The loot UUID.
	* @return The loot id.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	FRH_LootId MakeLootId(const FGuid& LootUuid) const;
	/**
	* @brief Makes a loot id from a legacy integer loot id, with the UUID filled in when the catalog knows it.
	* @param [in] LegacyLootId The integer loot id.
	* @return The loot id.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	FRH_LootId MakeLootIdFromLegacyId(int32 LegacyLootId) const;
	/**
	* @brief True once a full catalog (fetched, or imported from a dump at boot) has been applied, so the id <-> UUID map is built.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	bool IsCatalogIdMapReady() const { return bCatalogIdMapReady; }
	/**
	 * @brief Fires when the id <-> UUID map changes, and once when it first becomes ready (even if nothing in it changed).
	 * Fired before the completion callback of the call that caused it.
	 */
	FRH_OnCatalogIdMapUpdated OnCatalogIdMapUpdated;
	/**
	 * @brief Delegate that fires whenever a catalog item is added to the cashed catalog items.
	 */
	FRH_CatalogItemUpdatedDelegate OnCatalogItemAdded;
	
	virtual FString GetDefaultCatalogFileExportPath() const { return FPaths::ProjectConfigDir() / TEXT("catalog_data.json"); }
	/**
	 * @brief Retrieve all catalog data and save it to a file.
	 * @param [in] FilePath The file path to save the catalog data to. 
	 * @param [in] Delegate Callback when the API call is complete and the file is written. 
	 */
	void ExportCatalogToFile(const FString& FilePath = FString(), const FRH_GenericSuccessWithErrorBlock& Delegate = FRH_GenericSuccessWithErrorBlock()) const;
	/**
	 * @brief Retrieve all catalog data from a file and load it into the catalog.
	 * @param [in] FilePath The file path to load the catalog data from.
	 * @param [in] Delegate Callback when the API call is complete and the file is read.
	 */
	void ImportCatalogFromFile(const FString& FilePath = FString(), const FRH_CatalogCallBlock& Delegate = FRH_CatalogCallBlock());
	/**
	 * @brief Load the body of a "get catalog all" response from a JSON file into the catalog, as if it had just been received.
	 * @param [in] JsonFilePath The file holding the JSON body, exactly as the endpoint returned it (for example from "rhctl catalog export").
	 * @param [in] ETag The ETag header value that came with that body (kept apart from it; it cannot be derived from the body). Empty for none.
	 * @param [in] Delegate Callback when the body has been parsed and applied, or false when the file could not be read.
	 */
	void ImportCatalogFromJsonFile(const FString& JsonFilePath, const FString& ETag, const FRH_CatalogCallBlock& Delegate = FRH_CatalogCallBlock());
	
protected:
	/**
	 * @brief Makes an API call for a single vendor Id.
	 * @param [in] VendorId The Vendor to request.
	 */
	void GetCatalogVendorSingle(int32 VendorId, const FRH_GenericSuccessWithErrorBlock& Delegate = FRH_GenericSuccessWithErrorBlock());
	/**
	* @brief Handles the response to a successful Get Catalog Vendor call, updates local cache
	* @param [in] Resp Response given for the call
	* @param [in] VendorId The Vendor Id that was requested.
	*/
	virtual void OnGetCatalogVendorResponseUpdate(const TGetCatalogVendor::Response& Resp, int32 VendorId);
	/**
	* @brief Handles the response to a Get Catalog Vendor call, handles completion and processing of any followup requests.
	* @param [in] bSuccess If the call was successful.
	* @param [in] ErrorInfo The error information if the call failed.
	* @param [in] VendorId The Vendor Id that was requested.
	* @param [in] Delegate Delegate passed in for original call to respond to when call completes.
	*/
	virtual void OnGetCatalogVendorResponseComplete(bool bSuccess, const FRH_ErrorInfo& ErrorInfo, int32 VendorId, FRH_GenericSuccessWithErrorBlock Delegate);
	/**
	 * @brief Processes the current vendor request list, kicking off any new requests that are needed, and completing existing requests that are done.
	 */
	virtual void ProcessVendorRequests();
	/**
	* @brief Handles the response to a Get Catalog Vendor All call
	* @param [in] Resp Response given for the call
	* @param [in] Delegate Delegate passed in for original call to respond to when call completes.
	*/
	virtual void OnGetCatalogVendorsAllResponse(const TGetCatalogVendorsAll::Response& Resp, const FRH_CatalogCallBlock Delegate);
	/**
	* @brief Handles the response to a Get Catalog All call
	* @param [in] Resp Response given for the call
	* @param [in] Delegate Delegate passed in for original call to respond to when call completes.
	*/
	virtual void OnGetCatalogAllResponse(const TGetCatalogAll::Response& Resp, const FRH_CatalogCallBlock Delegate);
	/**
	* @brief Handles the response to a Get Catalog Xp All call
	* @param [in] Resp Response given for the call
	* @param [in] Delegate Delegate passed in for original call to respond to when call completes.
	*/
	virtual void OnGetCatalogXpAllResponse(const TGetCatalogXpAll::Response& Resp, const FRH_CatalogCallBlock Delegate);
	/**
	* @brief Handles the response to a Get Catalog Item call.
	* @param [in] Resp Response given for the call.
	* @param [in] ItemId The Item Id being requested.
	*/
	virtual void OnGetCatalogItemResponse(const TGetCatalogItem::Response& Resp, int32 ItemId);
	/**
	* @brief Handles the response to a Get Catalog Loot call.
	* @param [in] Resp Response given for the call.
	* @param [in] LootId The Loot Id being requested.
	*/
	virtual void OnGetCatalogLootResponse(const TGetCatalogLoot::Response& Resp, int32 LootId);
	/**
	* @brief Handles the response to a Get Catalog Inventory Bucked Use Rule Sets All call.
	* @param [in] Resp Response given for the call.
	* @param [in] Delegate Delegate passed in for original call to respond to when call completes.
	*/
	virtual void OnGetCatalogInventoryBucketUseRuleSetsAllResponse(const TGetCatalogInventoryBucketUseRuleSetsAll::Response& Resp, const FRH_CatalogCallBlock Delegate);
	/**
	* @brief Handles the response to a Get Catalog Price Points All call.
	* @param [in] Resp Response given for the call.
	* @param [in] Delegate Delegate passed in for original call to respond to when call completes.
	*/
	virtual void OnGetCatalogPricePointsAllResponse(const TGetCatalogPricePointsAll::Response& Resp, const FRH_CatalogCallBlock Delegate);
	/**
	* @brief Handles the response to a Get Catalog Time Frames All call
	* @param [in] Resp Response given for the call
	* @param [in] Delegate Delegate passed in for original call to respond to when call completes.
	*/
	virtual void OnGetCatalogTimeFramesAllResponse(const TGetCatalogTimeFramesAll::Response& Resp, const FRH_CatalogCallBlock Delegate);
	/** @brief Array of active vendor requests that are in flight and not responded ot yet. */
	UPROPERTY(Transient)
	TArray<FRH_VendorRequestState> VendorRequests;
	/** Map of all vendor requests that are in flight */
	TMap<int32, TWeakPtr<FRH_AsyncTaskHelper>> InFlightVendorRequests;
	/** @brief Xp Table Id to Xp Table Map. */
	UPROPERTY(Transient)
	TMap<int32, FRHAPI_XpTable> XpTables;
	/** @brief Vendor Id to Vendor Map */
	UPROPERTY(Transient)
	TMap<int32, FRHAPI_Vendor> CatalogVendors;
	/** @brief Item Id to Catalog Item Map */
	UPROPERTY(Transient)
	TMap<int32, URH_CatalogItem*> CatalogItems;
	/** @brief Loot Id to Catalog Vendor Item Map */
	UPROPERTY(Transient)
	TMap<int32, FRHAPI_Loot> CatalogLootItems;
	/** @brief Timeframe Id to Timeframe Map */
	UPROPERTY(Transient)
	TMap<int32, FRHAPI_TimeFrame> TimeFrames;
	/** @brief Price Point ID to Price Points */
	UPROPERTY(Transient)
	TMap<FGuid, FRHAPI_PricePoint> CatalogPricePoints;
	/** @brief Inventory Bucket to Inventory Bucket Use Ruleset Map */
	TMap<FString, FRHAPI_InventoryBucketUseRuleSet> InventoryBucketUseRuleSets;
	// Integer id <-> UUID indexes, kept in step with the integer-keyed maps above
	/** @brief Item id <-> item UUID. */
	FRH_CatalogIdUuidIndex ItemUuidIndex;
	/** @brief Loot id <-> loot UUID. */
	FRH_CatalogIdUuidIndex LootUuidIndex;
	/** @brief Vendor id <-> vendor UUID. */
	FRH_CatalogIdUuidIndex VendorUuidIndex;
	/** @brief XP table id <-> XP table UUID. */
	FRH_CatalogIdUuidIndex XpTableUuidIndex;
	/** @brief Set once a full catalog has been applied. */
	bool bCatalogIdMapReady = false;
	/** @brief Set when an index changed and OnCatalogIdMapUpdated has not been fired for it yet. */
	bool bCatalogIdMapDirty = false;
	/** @brief Indexes (or unindexes) one entry. */
	void IndexItemUuid(int32 ItemId, const FRHAPI_Item& Item);
	void IndexLootUuid(int32 LootId, const FRHAPI_Loot& Loot);
	void IndexVendorUuid(int32 VendorId, const FRHAPI_Vendor& Vendor);
	void IndexXpTableUuid(int32 XpTableId, const FRHAPI_XpTable& XpTable);
	/** @brief Fires OnCatalogIdMapUpdated if an index changed since the last time it fired. */
	void BroadcastCatalogIdMapUpdatedIfDirty();
	/** @brief Logs (Verbose) how many cached entries of each type have no UUID, so gaps in the catalog are visible. */
	void LogCatalogUuidGaps(const TCHAR* Context) const;

	/** @brief ETag of last GetCatalogAll call response */
	TOptional<FString> GetCatalogAllETag;
	/** @brief ETag of last GetCatalogXpAll call response */
	TOptional<FString> GetCatalogXpAllETag;
	/** @brief ETag of last GetCatalogPricePointsAll call response */
	TOptional<FString> GetCatalogPricePointsAllETag;
	/** @brief ETag of last GetCatalogVendorsAll call response */
	TOptional<FString> GetCatalogVendorsAllETag;
	/** @brief ETag of last GetCatalogTimeFramesAll call response */
	TOptional<FString> GetCatalogTimeFramesAllETag;
	/** @brief ETag of last GetCatalogInventoryBucketUseRuleSetsAll call response */
	TOptional<FString> GetCatalogInventoryBucketUseRuleSetsAllETag;
	/**
	 * @brief Array of GetCatalogItemCalls yet to be sent to the API layer.
	 */
	TMap<int32, TArray<FRH_CatalogCallBlock>> PendingGetCatalogItemCalls;
	/**
	 * @brief Array of GetCatalogItemCalls yet being executed by the API layer at this time.
	 */
	TMap<int32, TArray<FRH_CatalogCallBlock>> SubmittedGetCatalogItemCalls;
	/**
	 * @brief Array of GetCatalogItemCalls yet to be sent to the API layer.
	 */
	TMap<int32, TArray<FRH_CatalogCallBlock>> PendingGetCatalogLootCalls;
	/**
	 * @brief Array of GetCatalogItemCalls yet being executed by the API layer at this time.
	 */
	TMap<int32, TArray<FRH_CatalogCallBlock>> SubmittedGetCatalogLootCalls;
	/**
	 * @brief Parses Xp Tables response into the Xp Table Map.
	 * @param [in] Content Xp Tables to parse.
	 */
	void ParseAllXpTables(const FRHAPI_XpTables& Content);
	/**
	 * @brief Parses Inventory Bucket Use Rule Sets response into the Inventory Bucket Use Ruleset Map.
	 * @param [in] Content Inventory Bucket Use Rule Sets to parse.
	 */
	void ParseAllInventoryBucketUseRuleSets(const FRHAPI_InventoryBucketUseRuleSets& Content);
	/**
	 * @brief Parse a Catalog item into the class for it and stores it in the Catalog Items Map.
	 * @param [in] CatalogItem Item to be parsed.
	 * @param [in] ItemId Item Id of the item being parsed.
	 * @return The Catalog Item as its class.
	 */
	URH_CatalogItem* ParseCatalogItem(const FRHAPI_Item& CatalogItem, int32 ItemId);
	/** @brief Initializes the subsystem with defaults for its cached data. */
	virtual void InitPropertiesWithDefaultValues();

	// FTickableGameObject interface
	/** @brief Kick off pending requests to the API layer. */
	virtual void Tick(float DeltaTime);
	/** @brief Determine if there are pending requests. */
	virtual bool IsTickable() const { return !PendingGetCatalogItemCalls.IsEmpty() || !PendingGetCatalogLootCalls.IsEmpty(); }
	/** Gets the catalog subsystem stat Id. */
	virtual TStatId GetStatId() const { RETURN_QUICK_DECLARE_CYCLE_STAT(URH_CatalogSubsystem, STATGROUP_TaskGraphTasks); }
};

/**
* @brief Catalog Blueprint Library with helper methods for API structs.
*/
UCLASS(Config = RallyHereIntegration, DefaultConfig)
class RALLYHEREINTEGRATION_API URH_CatalogBlueprintLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	* @brief Gets the price of an item at a given quantity for a given currency type.
	* @param [in] PriceBreakpoints The set of breakpoints being searched.
	* @param [in] CurrencyItemId The currency type being looked for.
	* @param [in] Quantity The quantity being looked for.
	* @param [out] Price The price of the item at the given quantity and currency type.
	* @return If true, a valid price has been found
	*/
	UE_DEPRECATED(5.0, "Please use GetUnitPrices that takes an array of currency ids")
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem", meta = (DisplayName = "Get Unit Price ", DeprecatedFunction, DeprecationMessage="Please use GetUnitPrice that takes an array of currency ids"))
	static bool GetUnitPrice(const TArray<FRHAPI_PriceBreakpoint>& PriceBreakpoints, int32 CurrencyItemId, int32 Quantity, int32& Price)
	{
		TArray<int32> CurrencyIds = { CurrencyItemId };
		TArray<FRHAPI_PriceBreakPointCurrency> PriceCurrencies = GetUnitPrices(PriceBreakpoints, CurrencyIds, Quantity);

		// this function should only be used in cases where there is only a single currency, or it could provide incorrect results
		ensure(PriceCurrencies.Num() <= 1);

		for (const auto& PriceCurrency : PriceCurrencies)
		{
			if (PriceCurrency.GetPriceItemId() == CurrencyItemId)
			{
				Price = PriceCurrency.GetPrice();
				return true;
			}
		}

		return false;
	}
	/**
	* @brief Gets the price of an item at a given quantity for a given set of currency types.
	* @param [in] PriceBreakpoints The set of breakpoints being searched.
	* @param [in] CurrencyIds The currency types being looked for (a price point must have all of the specified currencies).
	* @param [in] Quantity The quantity being looked for.
	* @return The array of price currencies for the given quantity if found, empty if not found
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem", meta = (DisplayName = "Get Unit Price "))
	static TArray<FRHAPI_PriceBreakPointCurrency> GetUnitPrices(const TArray<FRHAPI_PriceBreakpoint>& PriceBreakpoints, const TArray<int32>& CurrencyIds, int32 Quantity);
	/**
	* @brief Gets if the coupon item can be used to discount a vendor item.
	* @param [in] Coupon Item The item that is being used as a coupon.
	* @param [in] LootItem The item being checked if it can be discounted.
	* @return If true, the coupon can be used to discount the item.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	static bool IsCouponApplicableForItem(URH_CatalogItem* CouponItem, const FRHAPI_Loot& LootItem);
	/**
	* @brief Gets if the coupon item can be used to discount a vendor item.
	* @param [in] Coupon Item The item that is being used as a coupon.
	* @param [in] LootId The Loot id ot the vendor item being checked if it can be discounted.
	* @return If true, the coupon can be used to discount the item.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	static bool IsCouponApplicableForLootId(URH_CatalogItem* CouponItem, int32 LootId);
	/**
	* @brief Gets the modified price based on the discount precentage of the coupon.
	* @param [in] Coupon Item The item that is being used as a coupon.
	* @param [in] Price The price of the item being discounted.
	* @return The modified price, note this doesn't verify if the coupon is valid for the item.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	static int32 GetCouponDiscountedPrice(URH_CatalogItem* CouponItem, int32 Price);
	/**
	* @brief Gets the Xp required for a level of this Xp Table at a specific level.
	* @param [in] XpTable The Xp Table being searched.
	* @param [in] XpLevel The Level being searched for.
	* @return If found, the Xp required for the level, otherwise -1.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	static int64 GetXpAtLevel(const FRHAPI_XpTable& XpTable, int32 XpLevel);
	/**
	* @brief Gets the current level at a specific amount of Xp for this Xp Table.
	* @param [in] XpTable The Xp Table being searched.
	* @param [in] XpPoints The amount of Xp that is being used to determine the level.
	* @return If found, the level for the provided Xp, otherwise 0.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	static int32 GetLevelAtXp(const FRHAPI_XpTable& XpTable, int64 XpPoints);
	/**
	* @brief Gets a loot item of a vendor by its loot id.
	* @param [in] Vendor The Vendor being searched.
	* @param [in] LootId The Loot Id being searched for.
	* @param [out] LootItem The item if found.
	* @return If found, returns true.
	*/
	UFUNCTION(BlueprintPure, Category = "Catalog Subsystem")
	static bool GetVendorItemById(const FRHAPI_Vendor& Vendor, int32 LootId, FRHAPI_Loot& LootItem);
};

/** @} */