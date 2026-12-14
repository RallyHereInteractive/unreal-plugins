// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_PlayerInventoryV2.h"
#include "RH_PlayerInfoV2.h"
#include "RH_PlayerDirectory.h"
#include "RH_CatalogSubsystem.h"
#include "RH_GameInstanceSubsystem.h"
#include "RH_GameInstanceSessionSubsystem.h"
#include "RH_IntegrationSettings.h"
#include "RallyHereIntegrationModule.h"
#include "RallyHereAPIAuthContext.h"
#include "InventoryContextResponse.h"
#include "Inventory.h"
#include "ItemInventory.h"
#include "PlayerOrderCreateOutput.h"
#include "PlayerOrdersResponse.h"
#include "PurchasePrice.h"
#include "PurchasePriceCurrency.h"
#include "Interfaces/IHttpResponse.h"

namespace
{
	/** Applied order ids remembered for de-duplication */
	constexpr int32 MaxAppliedOrderIds = 512;

	bool CustomDataMatch(const FRHAPI_InventoryRecord& A, const FRHAPI_InventoryRecord& B)
	{
		// absent and empty custom data are the same
		const TMap<FString, FString>* DataA = A.GetCustomDataOrNull();
		const TMap<FString, FString>* DataB = B.GetCustomDataOrNull();
		const int32 NumA = DataA != nullptr ? DataA->Num() : 0;
		const int32 NumB = DataB != nullptr ? DataB->Num() : 0;
		if (NumA != NumB)
		{
			return false;
		}
		if (NumA == 0)
		{
			return true;
		}
		for (const TPair<FString, FString>& Pair : *DataA)
		{
			const FString* Value = DataB->Find(Pair.Key);
			if (Value == nullptr || *Value != Pair.Value)
			{
				return false;
			}
		}
		return true;
	}

	ERHAPI_InventoryBucket BucketOf(const FRHAPI_InventoryRecord& Record)
	{
		const ERHAPI_InventoryBucket* Bucket = Record.GetBucketOrNull();
		return Bucket != nullptr ? *Bucket : ERHAPI_InventoryBucket::None;
	}

	bool SameRecordSets(const TArray<FRH_InventoryRecordData>& A, const TArray<FRH_InventoryRecordData>& B);

	/** The integer item ids an order's inventory changes touch */
	TSet<int32> CollectOrderItemIds(const FRHAPI_PlayerOrder& Order)
	{
		TSet<int32> ItemIds;
		for (const FRHAPI_PlayerOrderEntry& Entry : Order.Entries)
		{
			const TArray<FRHAPI_PlayerOrderDetail>* Details = Entry.GetDetailsOrNull();
			if (Details == nullptr)
			{
				continue;
			}
			for (const FRHAPI_PlayerOrderDetail& Detail : *Details)
			{
				if (const FRHAPI_PlayerInventoryChange* Change = Detail.GetInvChangeOrNull())
				{
					if (const int32* BeforeItemId = Change->GetBeforeItemIdOrNull())
					{
						ItemIds.Add(*BeforeItemId);
					}
					if (const int32* AfterItemId = Change->GetAfterItemIdOrNull())
					{
						ItemIds.Add(*AfterItemId);
					}
				}
			}
		}
		return ItemIds;
	}

	TFuture<FRH_InventoryOrderResult> MakeReadyOrderResult(FRH_InventoryOrderResult&& Result)
	{
		return MakeFulfilledPromise<FRH_InventoryOrderResult>(MoveTemp(Result)).GetFuture();
	}
}

bool URH_PlayerInventoryV2::RecordsMatch(const FRHAPI_InventoryRecord& A, const FRHAPI_InventoryRecord& B)
{
	if (A.InventoryId != B.InventoryId || A.Count != B.Count || BucketOf(A) != BucketOf(B))
	{
		return false;
	}

	const FDateTime* ExpiresA = A.GetExpiresOrNull();
	const FDateTime* ExpiresB = B.GetExpiresOrNull();
	if ((ExpiresA == nullptr) != (ExpiresB == nullptr) || (ExpiresA != nullptr && *ExpiresA != *ExpiresB))
	{
		return false;
	}

	return CustomDataMatch(A, B);
}

namespace
{
	bool SameRecordSets(const TArray<FRH_InventoryRecordData>& A, const TArray<FRH_InventoryRecordData>& B)
	{
		if (A.Num() != B.Num())
		{
			return false;
		}
		for (const FRH_InventoryRecordData& RecordA : A)
		{
			const FRH_InventoryRecordData* RecordB = B.FindByPredicate([&RecordA](const FRH_InventoryRecordData& Candidate)
			{
				return Candidate.Record.InventoryId == RecordA.Record.InventoryId;
			});
			if (RecordB == nullptr || !URH_PlayerInventoryV2::RecordsMatch(RecordA.Record, RecordB->Record))
			{
				return false;
			}
		}
		return true;
	}
}

// Setup

void URH_PlayerInventoryV2::Initialize()
{
	if (URH_CatalogSubsystem* Catalog = GetCatalog())
	{
		BoundCatalog = Catalog;
		CatalogMapHandle = Catalog->OnCatalogIdMapUpdated.AddUObject(this, &URH_PlayerInventoryV2::OnCatalogIdMapUpdated);
	}
}

void URH_PlayerInventoryV2::BeginDestroy()
{
	if (PendingTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(PendingTickerHandle);
		PendingTickerHandle.Reset();
	}

	if (URH_CatalogSubsystem* Catalog = BoundCatalog.Get())
	{
		Catalog->OnCatalogIdMapUpdated.Remove(CatalogMapHandle);
	}
	BoundCatalog.Reset();
	CatalogMapHandle.Reset();

	// waiters complete as failures when their guards go
	PendingOrders.Empty();

	Super::BeginDestroy();
}

URH_PlayerInfoV2* URH_PlayerInventoryV2::GetPlayer() const
{
	return Cast<URH_PlayerInfoV2>(GetOuter());
}

FGuid URH_PlayerInventoryV2::GetPlayerUuid() const
{
	const URH_PlayerInfoV2* Player = GetPlayer();
	return Player != nullptr ? Player->GetPlayerUuid() : FGuid();
}

URH_PlayerDirectory* URH_PlayerInventoryV2::GetDirectory() const
{
	const URH_PlayerInfoV2* Player = GetPlayer();
	return Player != nullptr ? Player->GetDirectory() : nullptr;
}

URH_CatalogSubsystem* URH_PlayerInventoryV2::GetCatalog() const
{
	const URH_PlayerDirectory* Directory = GetDirectory();
	const URH_GameInstanceSubsystem* GameInstanceSubsystem = Directory != nullptr ? Directory->GetGameInstanceSubsystem() : nullptr;
	return GameInstanceSubsystem != nullptr ? GameInstanceSubsystem->GetCatalogSubsystem() : nullptr;
}

FAuthContextPtr URH_PlayerInventoryV2::GetAuthContext() const
{
	const URH_PlayerDirectory* Directory = GetDirectory();
	return Directory != nullptr ? Directory->ResolveAuthContextForPlayer(GetPlayerUuid(), FRH_PlayerRequestOptions()) : nullptr;
}

const FRH_PlayerDataState& URH_PlayerInventoryV2::GetState() const
{
	if (const URH_PlayerInfoV2* Player = GetPlayer())
	{
		return Player->GetState(ERH_PlayerDataKinds::Inventory);
	}
	static const FRH_PlayerDataState UnknownState;
	return UnknownState;
}

ERHAPI_Platform URH_PlayerInventoryV2::GetBucketPlatform() const
{
	const FAuthContextPtr AuthContext = GetAuthContext();
	if (AuthContext.IsValid() && AuthContext->IsLoggedIn() && AuthContext->GetLoginResult().IsSet()
		&& AuthContext->GetLoginResult().GetValue().GetActivePlayerUuid() == GetPlayerUuid())
	{
		return AuthContext->GetLoginResult().GetValue().GetPlatform();
	}

	const URH_PlayerInfoV2* Player = GetPlayer();
	return Player != nullptr ? Player->GetLoggedInPlatform() : ERHAPI_Platform::Anon;
}

TOptional<int32> URH_PlayerInventoryV2::ToItemId(const FGuid& ItemUuid) const
{
	const URH_CatalogSubsystem* Catalog = GetCatalog();
	return Catalog != nullptr ? Catalog->FindItemIdForUuid(ItemUuid) : TOptional<int32>();
}

FGuid URH_PlayerInventoryV2::ToItemUuid(int32 ItemId) const
{
	const URH_CatalogSubsystem* Catalog = GetCatalog();
	const TOptional<FGuid> ItemUuid = Catalog != nullptr ? Catalog->FindItemUuidForId(ItemId) : TOptional<FGuid>();
	if (ItemUuid.IsSet() && ItemUuid.GetValue().IsValid())
	{
		return ItemUuid.GetValue();
	}

	if (!LoggedUnmappedItemIds.Contains(ItemId))
	{
		LoggedUnmappedItemIds.Add(ItemId);
		UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s] Item id %d has no UUID in the catalog; its inventory is kept but not reported until the catalog maps it"), ANSI_TO_TCHAR(__FUNCTION__), ItemId);
	}
	return FGuid();
}

// Queries

template<typename FuncType>
void URH_PlayerInventoryV2::ForEachUsableRecord(const FGuid& ItemUuid, FuncType&& Func) const
{
	const TOptional<int32> ItemId = ToItemId(ItemUuid);
	if (!ItemId.IsSet())
	{
		return;
	}

	const FItemRecords* Entry = ItemRecords.Find(ItemId.GetValue());
	if (Entry == nullptr)
	{
		return;
	}

	// bucket rules of the item's catalog entry, for the platform the player is logged in on (as V1)
	const URH_CatalogSubsystem* Catalog = GetCatalog();
	const URH_CatalogItem* CatalogItem = Catalog != nullptr ? Catalog->GetCatalogItemByItemId(ItemId.GetValue()) : nullptr;
	const FString RulesetId = CatalogItem != nullptr ? CatalogItem->GetItemInventoryBucketUseRulesetId() : FString();
	const ERHAPI_InventoryBucket TargetBucket = RH_GetInventoryBucketFromPlatform(GetBucketPlatform());
	const FDateTime Now = FDateTime::UtcNow();

	for (const FRH_InventoryRecordData& Data : Entry->Records)
	{
		if (!RulesetId.IsEmpty() && !Catalog->CanRulesetUsePlatformForBucket(RulesetId, TargetBucket, Data.GetBucket()))
		{
			continue;
		}
		if (Data.IsExpired(Now))
		{
			continue;
		}
		Func(Data);
	}
}

int32 URH_PlayerInventoryV2::GetCount(const FGuid& ItemUuid) const
{
	int32 Count = 0;
	ForEachUsableRecord(ItemUuid, [&Count](const FRH_InventoryRecordData& Data)
	{
		Count += Data.GetCount();
	});
	return Count;
}

bool URH_PlayerInventoryV2::IsOwnedPermanently(const FGuid& ItemUuid) const
{
	bool bOwned = false;
	ForEachUsableRecord(ItemUuid, [&bOwned](const FRH_InventoryRecordData& Data)
	{
		bOwned = bOwned || (Data.Record.GetExpiresOrNull() == nullptr && Data.GetCount() > 0);
	});
	return bOwned;
}

bool URH_PlayerInventoryV2::IsRented(const FGuid& ItemUuid) const
{
	bool bRented = false;
	ForEachUsableRecord(ItemUuid, [&bRented](const FRH_InventoryRecordData& Data)
	{
		// expired records are skipped already
		bRented = bRented || (Data.Record.GetExpiresOrNull() != nullptr && Data.GetCount() > 0);
	});
	return bRented;
}

TArray<FRH_InventoryRecordData> URH_PlayerInventoryV2::GetRecords(const FGuid& ItemUuid) const
{
	const TOptional<int32> ItemId = ToItemId(ItemUuid);
	if (ItemId.IsSet())
	{
		if (const FItemRecords* Entry = ItemRecords.Find(ItemId.GetValue()))
		{
			return Entry->Records;
		}
	}
	return TArray<FRH_InventoryRecordData>();
}

bool URH_PlayerInventoryV2::FindRecord(const FGuid& InventoryId, FRH_InventoryRecordData& OutRecord) const
{
	for (const TPair<int32, FItemRecords>& Pair : ItemRecords)
	{
		for (const FRH_InventoryRecordData& Data : Pair.Value.Records)
		{
			if (Data.Record.InventoryId == InventoryId)
			{
				OutRecord = Data;
				return true;
			}
		}
	}
	return false;
}

TArray<FGuid> URH_PlayerInventoryV2::GetItemUuids() const
{
	TArray<FGuid> Out;
	Out.Reserve(ItemRecords.Num());
	for (const TPair<int32, FItemRecords>& Pair : ItemRecords)
	{
		if (Pair.Value.ItemUuid.IsValid() && Pair.Value.Records.Num() > 0)
		{
			Out.Add(Pair.Value.ItemUuid);
		}
	}
	return Out;
}

// Reads

TFuture<FRH_PlayerFetchResult> URH_PlayerInventoryV2::ReadInventory(const FAuthContextPtr& AuthContext, const TArray<int32>& ItemIds)
{
	const FGuid PlayerUuid = GetPlayerUuid();
	if (!AuthContext.IsValid() || !AuthContext->IsLoggedIn())
	{
		return MakeFulfilledPromise<FRH_PlayerFetchResult>(FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::Inventory, TEXT("Not logged in"))).GetFuture();
	}

	TGetInventory::Request Request;
	Request.PlayerUuid = PlayerUuid;
	Request.AuthContext = AuthContext;
	if (ItemIds.Num() > 0)
	{
		Request.ItemIds = ItemIds;
	}

	// the response is applied straight from the delegate: an inventory can be large, so it is not copied into a future
	using FCallState = RH::FutureDetail::TCallState<FRH_PlayerFetchResult>;
	TSharedRef<FCallState> State = MakeShared<FCallState>();
	TFuture<FRH_PlayerFetchResult> Future = State->Guard->Promise.GetFuture();
	TWeakObjectPtr<URH_PlayerInventoryV2> WeakInventory(this);

	TGetInventory::Delegate OnResponse = TGetInventory::Delegate::CreateLambda([State, WeakInventory, PlayerUuid, ItemIds](const TGetInventory::Response& Response)
	{
		if (!Response.IsSuccessful())
		{
			State->Guard->Set(FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::Inventory,
				FString::Printf(TEXT("Inventory request failed with code %d"), static_cast<int32>(Response.GetHttpResponseCode())), FRH_ErrorInfo(Response)));
			return;
		}

		const FRHAPI_InventoryContextResponse* Content = Response.TryGetDefaultContentAsPointer();
		if (Content == nullptr)
		{
			State->Guard->Set(FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::Inventory, TEXT("Inventory response had no content"), FRH_ErrorInfo(Response)));
			return;
		}

		if (URH_PlayerInventoryV2* Inventory = WeakInventory.Get())
		{
			if (ItemIds.Num() == 0)
			{
				// the server's time is where the order feed starts
				TOptional<FDateTime> ServerTime;
				FString DateString;
				FDateTime Parsed;
				if (Response.TryGetHeader(TEXT("Date"), DateString) && FDateTime::ParseHttpDate(DateString, Parsed))
				{
					ServerTime = Parsed;
				}
				Inventory->ApplyFullInventory(*Content, ServerTime);
			}
			else
			{
				Inventory->ApplyPartialInventory(*Content, ItemIds);
			}
		}

		State->Guard->Set(FRH_PlayerFetchResult::MakeSuccess(PlayerUuid, ERH_PlayerDataKinds::Inventory));
	});

	if (!TGetInventory::DoCall(RH_APIs::GetInventoryAPI(), Request, OnResponse, GetDefault<URH_IntegrationSettings>()->InventoryGetPriority))
	{
		State->Guard->Set(FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::Inventory, TEXT("Inventory request could not be sent")));
	}

	return Future;
}

bool URH_PlayerInventoryV2::ReplaceItemRecords(int32 ItemId, const FRHAPI_ItemInventory* ItemInventory)
{
	TArray<FRH_InventoryRecordData> NewRecords;
	const TMap<FString, FRHAPI_InventoryRecord>* Records = ItemInventory != nullptr ? ItemInventory->GetRecordsOrNull() : nullptr;

	FItemRecords* Existing = ItemRecords.Find(ItemId);
	const FGuid ItemUuid = (Existing != nullptr && Existing->ItemUuid.IsValid()) ? Existing->ItemUuid : ((Records != nullptr && Records->Num() > 0) ? ToItemUuid(ItemId) : FGuid());

	if (Records != nullptr)
	{
		NewRecords.Reserve(Records->Num());
		for (const TPair<FString, FRHAPI_InventoryRecord>& Pair : *Records)
		{
			FRH_InventoryRecordData& Data = NewRecords.AddDefaulted_GetRef();
			Data.ItemUuid = ItemUuid;
			Data.Record = Pair.Value;
		}
	}

	if (NewRecords.Num() == 0)
	{
		return ItemRecords.Remove(ItemId) > 0;
	}

	if (Existing != nullptr && SameRecordSets(Existing->Records, NewRecords))
	{
		return false;
	}

	FItemRecords& Entry = ItemRecords.FindOrAdd(ItemId);
	Entry.ItemUuid = ItemUuid;
	Entry.Records = MoveTemp(NewRecords);
	return true;
}

void URH_PlayerInventoryV2::ApplyFullInventory(const FRHAPI_InventoryContextResponse& Content, const TOptional<FDateTime>& ServerTime)
{
	TSet<int32> Changed;

	const FRHAPI_Inventory* Inventory = Content.GetInventoryOrNull();
	const TMap<FString, FRHAPI_ItemInventory>* Items = Inventory != nullptr ? Inventory->GetItemsOrNull() : nullptr;

	TSet<int32> Seen;
	if (Items != nullptr)
	{
		for (const TPair<FString, FRHAPI_ItemInventory>& Pair : *Items)
		{
			int32 ItemId = 0;
			if (!LexTryParseString(ItemId, *Pair.Key))
			{
				UE_LOG(LogRallyHereIntegration, Warning, TEXT("[%s] Inventory item key '%s' is not an integer item id; skipped"), ANSI_TO_TCHAR(__FUNCTION__), *Pair.Key);
				continue;
			}
			Seen.Add(ItemId);
			if (ReplaceItemRecords(ItemId, &Pair.Value))
			{
				Changed.Add(ItemId);
			}
		}
	}

	// items no longer held
	TArray<int32> Held;
	ItemRecords.GetKeys(Held);
	for (int32 ItemId : Held)
	{
		if (!Seen.Contains(ItemId))
		{
			ItemRecords.Remove(ItemId);
			Changed.Add(ItemId);
		}
	}

	// the order feed restarts from this read
	LastFullInventoryTime = ServerTime.IsSet() ? ServerTime.GetValue() : FDateTime::UtcNow();
	OrderFeedMeta = FRHAPI_InventoryPageMeta();
	bOrderFeedHasMeta = false;

	NotifyChanged(Changed);
}

void URH_PlayerInventoryV2::ApplyPartialInventory(const FRHAPI_InventoryContextResponse& Content, const TArray<int32>& ItemIds)
{
	TSet<int32> Changed;

	const FRHAPI_Inventory* Inventory = Content.GetInventoryOrNull();
	const TMap<FString, FRHAPI_ItemInventory>* Items = Inventory != nullptr ? Inventory->GetItemsOrNull() : nullptr;

	for (int32 ItemId : ItemIds)
	{
		const FRHAPI_ItemInventory* ItemInventory = Items != nullptr ? Items->Find(FString::FromInt(ItemId)) : nullptr;
		if (ReplaceItemRecords(ItemId, ItemInventory))
		{
			Changed.Add(ItemId);
		}
	}

	NotifyChanged(Changed);
}

void URH_PlayerInventoryV2::NotifyChanged(const TSet<int32>& ItemIds)
{
	if (ItemIds.Num() == 0)
	{
		return;
	}

	URH_PlayerInfoV2* Player = GetPlayer();
	if (Player != nullptr)
	{
		Player->QueueChanged(ERH_PlayerDataKinds::Inventory);
	}

	TArray<FGuid> ItemUuids;
	ItemUuids.Reserve(ItemIds.Num());
	for (int32 ItemId : ItemIds)
	{
		const FItemRecords* Entry = ItemRecords.Find(ItemId);
		const FGuid ItemUuid = (Entry != nullptr && Entry->ItemUuid.IsValid()) ? Entry->ItemUuid : ToItemUuid(ItemId);
		if (ItemUuid.IsValid())
		{
			ItemUuids.AddUnique(ItemUuid);
		}
	}

	if (ItemUuids.Num() > 0)
	{
		SCOPED_NAMED_EVENT(RallyHere_BroadcastInventoryV2Changed, FColor::Purple);
		OnInventoryChanged.Broadcast(Player, ItemUuids);
		BLUEPRINT_OnInventoryChanged.Broadcast(Player, ItemUuids);
	}
}

void URH_PlayerInventoryV2::OnCatalogIdMapUpdated()
{
	TSet<int32> NewlyMapped;
	for (TPair<int32, FItemRecords>& Pair : ItemRecords)
	{
		if (Pair.Value.ItemUuid.IsValid())
		{
			continue;
		}

		const URH_CatalogSubsystem* Catalog = GetCatalog();
		const TOptional<FGuid> ItemUuid = Catalog != nullptr ? Catalog->FindItemUuidForId(Pair.Key) : TOptional<FGuid>();
		if (!ItemUuid.IsSet() || !ItemUuid.GetValue().IsValid())
		{
			continue;
		}

		Pair.Value.ItemUuid = ItemUuid.GetValue();
		for (FRH_InventoryRecordData& Data : Pair.Value.Records)
		{
			Data.ItemUuid = ItemUuid.GetValue();
		}
		LoggedUnmappedItemIds.Remove(Pair.Key);
		NewlyMapped.Add(Pair.Key);
	}

	NotifyChanged(NewlyMapped);
}

// Orders

void URH_PlayerInventoryV2::FillInstanceData(FRHAPI_PlayerOrderCreateInput& Input) const
{
	const URH_PlayerDirectory* Directory = GetDirectory();
	const URH_GameInstanceSubsystem* GameInstanceSubsystem = Directory != nullptr ? Directory->GetGameInstanceSubsystem() : nullptr;
	const URH_GameInstanceSessionSubsystem* SessionSubsystem = GameInstanceSubsystem != nullptr ? GameInstanceSubsystem->GetSessionSubsystem() : nullptr;
	if (SessionSubsystem == nullptr)
	{
		return;
	}

	if (const FRHAPI_InstanceInfo* InstanceInfo = SessionSubsystem->GetInstance())
	{
		Input.SetInstanceId(InstanceInfo->GetInstanceId());
	}

	const FString MatchId = SessionSubsystem->GetActiveMatchId();
	if (!MatchId.IsEmpty())
	{
		Input.SetMatchId(MatchId);
	}
}

bool URH_PlayerInventoryV2::WriteOrderEntries(const TArray<FRH_InventoryOrderEntry>& Entries, TArray<FRHAPI_PlayerOrderEntryCreateInput>& OutEntries, FString& OutError) const
{
	const URH_CatalogSubsystem* Catalog = GetCatalog();
	if (Catalog == nullptr)
	{
		OutError = TEXT("No catalog to translate UUIDs");
		return false;
	}

	auto ItemIdFor = [Catalog, &OutError](const FGuid& ItemUuid, const TCHAR* What, int32& OutItemId) -> bool
	{
		const TOptional<int32> ItemId = Catalog->FindItemIdForUuid(ItemUuid);
		if (!ItemId.IsSet())
		{
			OutError = FString::Printf(TEXT("%s item %s has no item id in the catalog"), What, *ItemUuid.ToString(EGuidFormats::DigitsWithHyphensLower));
			return false;
		}
		OutItemId = ItemId.GetValue();
		return true;
	};

	for (int32 Index = 0; Index < Entries.Num(); ++Index)
	{
		const FRH_InventoryOrderEntry& Entry = Entries[Index];

		FRHAPI_PlayerOrderEntryCreateInput Out;
		Out.Type = Entry.FillType;
		Out.Quantity = Entry.Quantity;

		if (Entry.LootUuid.IsValid())
		{
			const TOptional<int32> LootId = Catalog->FindLootIdForUuid(Entry.LootUuid);
			if (!LootId.IsSet())
			{
				OutError = FString::Printf(TEXT("Loot %s has no loot id in the catalog"), *Entry.LootUuid.ToString(EGuidFormats::DigitsWithHyphensLower));
				return false;
			}
			Out.SetLootId(LootId.GetValue());
		}
		else if (Entry.FillType != ERHAPI_PlayerOrderEntryType::PromotionCode)
		{
			OutError = FString::Printf(TEXT("Order entry %d has no loot"), Index);
			return false;
		}

		if (!Entry.ExternalTransactionId.IsEmpty())
		{
			Out.SetExternalTranId(Entry.ExternalTransactionId);
		}
		if (Entry.CustomData.Num() > 0)
		{
			Out.SetCustomData(Entry.CustomData);
		}

		if (Entry.FillType == ERHAPI_PlayerOrderEntryType::PurchaseLoot)
		{
			// the vendor's ETag lets the server check that the client's view of the vendor is current
			if (const FRHAPI_Loot* Loot = Catalog->FindLootByUuid(Entry.LootUuid))
			{
				FRHAPI_Vendor Vendor;
				if (Catalog->GetVendorById(Loot->GetVendorId(), Vendor))
				{
					if (const FRHAPI_CacheInfo* CacheInfo = Vendor.GetCacheInfoOrNull())
					{
						Out.SetVendorEtag(CacheInfo->GetEtag());
					}
				}
			}

			FRHAPI_PurchasePrice PurchasePrice;
			if (Entry.Prices.Num() > 0)
			{
				TArray<FRHAPI_PurchasePriceCurrency> Currencies;
				for (const FRH_InventoryOrderPrice& Price : Entry.Prices)
				{
					FRHAPI_PurchasePriceCurrency& Currency = Currencies.AddDefaulted_GetRef();
					if (!ItemIdFor(Price.PriceItemUuid, TEXT("Price"), Currency.PriceItemId))
					{
						return false;
					}
					Currency.Price = Price.Price;
				}
				PurchasePrice.SetCurrencies(Currencies);
			}
			if (Entry.CouponItemUuid.IsValid())
			{
				int32 CouponItemId = 0;
				if (!ItemIdFor(Entry.CouponItemUuid, TEXT("Coupon"), CouponItemId))
				{
					return false;
				}
				PurchasePrice.SetPriceCouponItemId(CouponItemId);
			}
			Out.SetPurchasePrice(PurchasePrice);
		}
		else if (Entry.FillType == ERHAPI_PlayerOrderEntryType::CustomLoot)
		{
			Out.SetInventorySelectorType(Entry.Selector);
			Out.SetInventoryOperation(Entry.Operation);
			Out.SetXpQuantityTransformType(Entry.XpQuantityTransform);
			if (Entry.HardQuantityMaximum > 0)
			{
				Out.SetHardQuantityMaximum(Entry.HardQuantityMaximum);
			}
			if (Entry.TimeFrameId != 0)
			{
				Out.SetTimeFrameId(Entry.TimeFrameId);
			}
			if (Entry.QuantityMultInventoryItemUuid.IsValid())
			{
				int32 MultItemId = 0;
				if (!ItemIdFor(Entry.QuantityMultInventoryItemUuid, TEXT("Quantity multiplier"), MultItemId))
				{
					return false;
				}
				Out.SetQuantityMultInventoryItemId(MultItemId);
			}
		}

		OutEntries.Add(MoveTemp(Out));
	}

	return true;
}

TFuture<FRH_InventoryOrderResult> URH_PlayerInventoryV2::CreateOrderAsync(const TArray<FRH_InventoryOrderEntry>& Entries, ERHAPI_Source Source, bool bIsTransaction)
{
	FRH_InventoryOrderResult Failure;
	Failure.PlayerUuid = GetPlayerUuid();
	for (const FRH_InventoryOrderEntry& Entry : Entries)
	{
		Failure.LootUuids.Add(Entry.LootUuid);
	}

	if (Entries.Num() == 0)
	{
		Failure.ErrorMessage = TEXT("Order has no entries");
		return MakeReadyOrderResult(MoveTemp(Failure));
	}

	TCreateOrder::Request Request;
	Request.AuthContext = GetAuthContext();
	Request.PlayerUuid = GetPlayerUuid();
	FillInstanceData(Request.PlayerOrderCreateInput);
	Request.PlayerOrderCreateInput.SetIsTransaction(bIsTransaction);
	Request.PlayerOrderCreateInput.SetSource(Source);

	FString Error;
	if (!WriteOrderEntries(Entries, Request.PlayerOrderCreateInput.Entries, Error))
	{
		UE_LOG(LogRallyHereIntegration, Warning, TEXT("[%s] Order not sent: %s"), ANSI_TO_TCHAR(__FUNCTION__), *Error);
		Failure.ErrorMessage = Error;
		return MakeReadyOrderResult(MoveTemp(Failure));
	}

	return SubmitOrder(MoveTemp(Request), Failure.LootUuids, FString());
}

void URH_PlayerInventoryV2::CreateOrder(const TArray<FRH_InventoryOrderEntry>& Entries, ERHAPI_Source Source, bool bIsTransaction, const FRH_OnInventoryOrderCompleteDelegate& OnComplete)
{
	RH::Then(CreateOrderAsync(Entries, Source, bIsTransaction), this, [this, OnComplete](const FRH_InventoryOrderResult& Result)
	{
		OnComplete.ExecuteIfBound(GetPlayer(), Result);
	});
}

void URH_PlayerInventoryV2::BLUEPRINT_CreateOrder(const TArray<FRH_InventoryOrderEntry>& Entries, ERHAPI_Source Source, bool bIsTransaction, const FRH_OnInventoryOrderCompleteDynamicDelegate& OnComplete)
{
	CreateOrder(Entries, Source, bIsTransaction, FRH_OnInventoryOrderCompleteDelegate::CreateLambda([OnComplete](URH_PlayerInfoV2* Player, const FRH_InventoryOrderResult& Result)
	{
		OnComplete.ExecuteIfBound(Player, Result);
	}));
}

TFuture<FRH_InventoryOrderResult> URH_PlayerInventoryV2::RedeemPromoCodeAsync(const FString& PromoCode)
{
	if (PromoCode.IsEmpty())
	{
		FRH_InventoryOrderResult Failure;
		Failure.PlayerUuid = GetPlayerUuid();
		Failure.ErrorMessage = TEXT("Empty promotion code");
		return MakeReadyOrderResult(MoveTemp(Failure));
	}

	TCreateOrder::Request Request;
	Request.AuthContext = GetAuthContext();
	Request.PlayerUuid = GetPlayerUuid();
	Request.PlayerOrderCreateInput.SetSource(ERHAPI_Source::Client);

	FRHAPI_PlayerOrderEntryCreateInput Entry;
	Entry.Type = ERHAPI_PlayerOrderEntryType::PromotionCode;
	Entry.SetExternalTranId(PromoCode);
	Entry.Quantity = 1;
	Request.PlayerOrderCreateInput.Entries.Add(Entry);

	return SubmitOrder(MoveTemp(Request), TArray<FGuid>(), PromoCode);
}

void URH_PlayerInventoryV2::RedeemPromoCode(const FString& PromoCode, const FRH_OnInventoryOrderCompleteDelegate& OnComplete)
{
	RH::Then(RedeemPromoCodeAsync(PromoCode), this, [this, OnComplete](const FRH_InventoryOrderResult& Result)
	{
		OnComplete.ExecuteIfBound(GetPlayer(), Result);
	});
}

void URH_PlayerInventoryV2::BLUEPRINT_RedeemPromoCode(const FString& PromoCode, const FRH_OnInventoryOrderCompleteDynamicDelegate& OnComplete)
{
	RedeemPromoCode(PromoCode, FRH_OnInventoryOrderCompleteDelegate::CreateLambda([OnComplete](URH_PlayerInfoV2* Player, const FRH_InventoryOrderResult& Result)
	{
		OnComplete.ExecuteIfBound(Player, Result);
	}));
}

TFuture<bool> URH_PlayerInventoryV2::CreateInventorySessionAsync(TOptional<ERHAPI_InventoryPlatform> Platform)
{
	using TCreateSession = RallyHereAPI::Traits_CreateNewInventorySessionByPlayerUuid;

	TCreateSession::Request Request;
	Request.PlayerUuid = GetPlayerUuid();
	Request.AuthContext = GetAuthContext();
	if (Platform.IsSet())
	{
		Request.InventorySessionCreateRequest.SetSessionPlatform(Platform.GetValue());
	}
	if (!Request.AuthContext.IsValid() || !Request.AuthContext->IsLoggedIn())
	{
		return MakeFulfilledPromise<bool>(false).GetFuture();
	}

	const int32 Priority = GetDefault<URH_IntegrationSettings>()->InventoryCreateSessionPriority;
	return RH::Then(RH::CallAPI<TCreateSession>(RH_APIs::GetInventoryAPI(), Request, Priority), this, [](RH::TAPIResponse<TCreateSession> Response)
	{
		return Response.IsValid() && Response->IsSuccessful();
	});
}

TFuture<FRH_InventoryOrderResult> URH_PlayerInventoryV2::SubmitOrder(TCreateOrder::Request&& Request, const TArray<FGuid>& LootUuids, const FString& PromoCode)
{
	using FGuard = RH::FutureDetail::TPromiseGuard<FRH_InventoryOrderResult>;
	TSharedRef<FGuard> Waiter = MakeShared<FGuard>();
	TFuture<FRH_InventoryOrderResult> Future = Waiter->Promise.GetFuture();

	FRH_InventoryOrderResult Base;
	Base.PlayerUuid = GetPlayerUuid();
	Base.LootUuids = LootUuids;
	Base.PromoCode = PromoCode;

	if (!Request.AuthContext.IsValid() || !Request.AuthContext->IsLoggedIn())
	{
		Base.ErrorMessage = TEXT("Not logged in");
		Waiter->Set(MoveTemp(Base));
		return Future;
	}

	const int32 Priority = GetDefault<URH_IntegrationSettings>()->InventoryCreateOrderPriority;
	RH::Then(RH::CallAPI<TCreateOrder>(RH_APIs::GetInventoryAPI(), Request, Priority), this, [this, Waiter, Base](RH::TAPIResponse<TCreateOrder> Response)
	{
		FRH_InventoryOrderResult Result = Base;
		if (!Response.IsValid())
		{
			Result.ErrorMessage = TEXT("Order request could not be sent");
			Waiter->Set(MoveTemp(Result));
			return;
		}

		Result.ErrorInfo = FRH_ErrorInfo(*Response);
		const EHttpResponseCodes::Type Code = Response->GetHttpResponseCode();

		if (Code == EHttpResponseCodes::Accepted)
		{
			// processed asynchronously: wait for the order (notification or polling)
			FRHAPI_PlayerOrderCreateOutput Accepted;
			FString OrderId;
			if (Response->TryGetContentFor202(Accepted) && Accepted.GetOrderId(OrderId) && !OrderId.IsEmpty())
			{
				AddPendingOrder(OrderId, Waiter, Base.LootUuids, Base.PromoCode);
				return;
			}
			Result.ErrorMessage = TEXT("Order accepted without an order id");
			Waiter->Set(MoveTemp(Result));
			return;
		}

		if (Code == EHttpResponseCodes::Ok)
		{
			FRHAPI_PlayerOrder Order;
			if (Response->TryGetContentFor200(Order) && !Order.OrderId.IsEmpty())
			{
				// complete orders resolve the waiter; incomplete ones stay pending and are polled
				AddPendingOrder(Order.OrderId, Waiter, Base.LootUuids, Base.PromoCode);
				HandleOrder(Order);
				return;
			}
		}

		Result.ErrorMessage = FString::Printf(TEXT("Order request failed with code %d"), static_cast<int32>(Code));
		Waiter->Set(MoveTemp(Result));
	});

	return Future;
}

void URH_PlayerInventoryV2::MarkOrderApplied(const FString& OrderId)
{
	if (AppliedOrderIds.Contains(OrderId))
	{
		return;
	}

	AppliedOrderIds.Add(OrderId);
	AppliedOrderQueue.Add(OrderId);
	while (AppliedOrderQueue.Num() > MaxAppliedOrderIds)
	{
		AppliedOrderIds.Remove(AppliedOrderQueue[0]);
		AppliedOrderQueue.RemoveAt(0);
	}
}

bool URH_PlayerInventoryV2::HandleOrder(const FRHAPI_PlayerOrder& Order)
{
	const FString& OrderId = Order.OrderId;
	if (OrderId.IsEmpty())
	{
		return false;
	}

	if (Order.PlayerUuid.IsValid() && Order.PlayerUuid != GetPlayerUuid())
	{
		UE_LOG(LogRallyHereIntegration, Warning, TEXT("[%s] Order %s is for another player; ignored"), ANSI_TO_TCHAR(__FUNCTION__), *OrderId);
		return false;
	}

	bool bComplete = true;
	for (const FRHAPI_PlayerOrderEntry& Entry : Order.Entries)
	{
		if (Entry.GetResultOrNull() == nullptr)
		{
			bComplete = false;
			break;
		}
	}

	if (!bComplete)
	{
		if (!AppliedOrderIds.Contains(OrderId) && !PendingOrders.Contains(OrderId))
		{
			AddPendingOrder(OrderId, nullptr, TArray<FGuid>(), FString());
		}
		return false;
	}

	FRH_InventoryOrderResult Result;
	Result.bSuccess = true;
	Result.OrderId = OrderId;
	Result.PlayerUuid = GetPlayerUuid();
	Result.Order = Order;
	if (const FPendingOrder* Pending = PendingOrders.Find(OrderId))
	{
		Result.LootUuids = Pending->LootUuids;
		Result.PromoCode = Pending->PromoCode;
	}
	for (int32 ItemId : CollectOrderItemIds(Order))
	{
		const FGuid ItemUuid = ToItemUuid(ItemId);
		if (ItemUuid.IsValid())
		{
			Result.ChangedItemUuids.AddUnique(ItemUuid);
		}
	}

	// applied once per order id, however often it arrives (create response, notification, feed, polling)
	if (AppliedOrderIds.Contains(OrderId))
	{
		CompletePendingOrder(OrderId, Result);
		return true;
	}
	MarkOrderApplied(OrderId);

	TSet<int32> Changed;
	TSet<int32> Reread;
	ApplyOrderChanges(Order, Changed, Reread);
	NotifyChanged(Changed);

	if (Reread.Num() > 0)
	{
		UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s] Order %s does not match the cached inventory of %d item(s); re-reading them"), ANSI_TO_TCHAR(__FUNCTION__), *OrderId, Reread.Num());
		ReadInventory(GetAuthContext(), Reread.Array());
	}

	{
		SCOPED_NAMED_EVENT(RallyHere_BroadcastInventoryV2OrderCompleted, FColor::Purple);
		URH_PlayerInfoV2* Player = GetPlayer();
		OnOrderCompleted.Broadcast(Player, Result);
		BLUEPRINT_OnOrderCompleted.Broadcast(Player, Result);
	}

	CompletePendingOrder(OrderId, Result);
	return true;
}

void URH_PlayerInventoryV2::ApplyOrderChanges(const FRHAPI_PlayerOrder& Order, TSet<int32>& OutChanged, TSet<int32>& OutReread)
{
	auto FindCached = [this](int32 ItemId, const FGuid& InventoryId) -> FRH_InventoryRecordData*
	{
		FItemRecords* Entry = ItemRecords.Find(ItemId);
		if (Entry == nullptr)
		{
			return nullptr;
		}
		return Entry->Records.FindByPredicate([&InventoryId](const FRH_InventoryRecordData& Data)
		{
			return Data.Record.InventoryId == InventoryId;
		});
	};

	for (const FRHAPI_PlayerOrderEntry& Entry : Order.Entries)
	{
		const TArray<FRHAPI_PlayerOrderDetail>* Details = Entry.GetDetailsOrNull();
		if (Details == nullptr)
		{
			continue;
		}

		for (const FRHAPI_PlayerOrderDetail& Detail : *Details)
		{
			const FRHAPI_PlayerInventoryChange* Change = Detail.GetInvChangeOrNull();
			if (Change == nullptr)
			{
				continue;
			}

			const int32* BeforeItemId = Change->GetBeforeItemIdOrNull();
			const int32* AfterItemId = Change->GetAfterItemIdOrNull();
			const FRHAPI_InventoryRecord* Before = Change->GetBeforeOrNull();
			const FRHAPI_InventoryRecord* After = Change->GetAfterOrNull();
			const bool bHasBefore = BeforeItemId != nullptr && Before != nullptr;
			const bool bHasAfter = AfterItemId != nullptr && After != nullptr;
			if (!bHasBefore && !bHasAfter)
			{
				continue;
			}

			// does the cache hold the whole `before` record (count, expires, custom data, bucket)?
			bool bBeforeMatches = true;
			if (bHasBefore)
			{
				const FRH_InventoryRecordData* Cached = FindCached(*BeforeItemId, Before->InventoryId);
				// an absent record is the same as an empty one
				bBeforeMatches = Cached != nullptr ? RecordsMatch(Cached->Record, *Before) : Before->Count == 0;
			}
			else
			{
				// a creation: the record must not be held yet
				bBeforeMatches = FindCached(*AfterItemId, After->InventoryId) == nullptr;
			}

			if (!bBeforeMatches)
			{
				// already applied (the cache holds `after`, for example from a full read)?
				if (bHasAfter)
				{
					const FRH_InventoryRecordData* Cached = FindCached(*AfterItemId, After->InventoryId);
					if (Cached != nullptr && RecordsMatch(Cached->Record, *After))
					{
						continue;
					}
				}

				// out of order or a change was missed: read those items again
				if (bHasBefore)
				{
					OutReread.Add(*BeforeItemId);
				}
				if (bHasAfter)
				{
					OutReread.Add(*AfterItemId);
				}
				continue;
			}

			if (bHasBefore)
			{
				if (FItemRecords* ItemEntry = ItemRecords.Find(*BeforeItemId))
				{
					const FGuid InventoryId = Before->InventoryId;
					ItemEntry->Records.RemoveAll([&InventoryId](const FRH_InventoryRecordData& Data)
					{
						return Data.Record.InventoryId == InventoryId;
					});
					if (ItemEntry->Records.Num() == 0)
					{
						ItemRecords.Remove(*BeforeItemId);
					}
				}
				OutChanged.Add(*BeforeItemId);
			}

			if (bHasAfter)
			{
				// a record with a count of zero is kept: the API treats an empty record as a count of zero
				FItemRecords& ItemEntry = ItemRecords.FindOrAdd(*AfterItemId);
				if (!ItemEntry.ItemUuid.IsValid())
				{
					ItemEntry.ItemUuid = ToItemUuid(*AfterItemId);
				}
				const FGuid InventoryId = After->InventoryId;
				ItemEntry.Records.RemoveAll([&InventoryId](const FRH_InventoryRecordData& Data)
				{
					return Data.Record.InventoryId == InventoryId;
				});
				FRH_InventoryRecordData& Data = ItemEntry.Records.AddDefaulted_GetRef();
				Data.ItemUuid = ItemEntry.ItemUuid;
				Data.Record = *After;
				OutChanged.Add(*AfterItemId);
			}
		}
	}
}

void URH_PlayerInventoryV2::FetchOrder(const FString& OrderId)
{
	if (OrderId.IsEmpty())
	{
		return;
	}

	FPendingOrder* Pending = PendingOrders.Find(OrderId);
	if (AppliedOrderIds.Contains(OrderId) && (Pending == nullptr || Pending->Waiters.Num() == 0))
	{
		return;
	}
	if (Pending != nullptr)
	{
		if (Pending->bFetchInFlight)
		{
			return;
		}
		Pending->bFetchInFlight = true;
	}

	const FAuthContextPtr AuthContext = GetAuthContext();
	if (!AuthContext.IsValid() || !AuthContext->IsLoggedIn())
	{
		if (Pending != nullptr)
		{
			Pending->bFetchInFlight = false;
		}
		return;
	}

	TGetOrderById::Request Request;
	Request.AuthContext = AuthContext;
	Request.PlayerUuid = GetPlayerUuid();
	Request.OrderId = OrderId;

	const int32 Priority = GetDefault<URH_IntegrationSettings>()->InventoryGetOrdersPriority;
	RH::Then(RH::CallAPI<TGetOrderById>(RH_APIs::GetInventoryAPI(), Request, Priority), this, [this, OrderId](RH::TAPIResponse<TGetOrderById> Response)
	{
		if (FPendingOrder* StillPending = PendingOrders.Find(OrderId))
		{
			StillPending->bFetchInFlight = false;
		}

		const FRHAPI_PlayerOrder* Content = (Response.IsValid() && Response->IsSuccessful()) ? Response->TryGetDefaultContentAsPointer() : nullptr;
		if (Content == nullptr)
		{
			// keep trying until the pending timeout
			if (!AppliedOrderIds.Contains(OrderId) && !PendingOrders.Contains(OrderId))
			{
				AddPendingOrder(OrderId, nullptr, TArray<FGuid>(), FString());
			}
			return;
		}

		HandleOrder(*Content);
	});
}

void URH_PlayerInventoryV2::HandleOrderNotification(const FString& OrderId)
{
	FetchOrder(OrderId);
}

void URH_PlayerInventoryV2::AddPendingOrder(const FString& OrderId, const TSharedPtr<RH::FutureDetail::TPromiseGuard<FRH_InventoryOrderResult>>& Waiter, const TArray<FGuid>& LootUuids, const FString& PromoCode)
{
	FPendingOrder& Pending = PendingOrders.FindOrAdd(OrderId);
	if (Waiter.IsValid())
	{
		Pending.Waiters.Add(Waiter.ToSharedRef());
	}
	if (Pending.Started.GetTicks() == 0)
	{
		Pending.Started = FDateTime::UtcNow();
	}
	if (LootUuids.Num() > 0)
	{
		Pending.LootUuids = LootUuids;
	}
	if (!PromoCode.IsEmpty())
	{
		Pending.PromoCode = PromoCode;
	}
	EnsurePendingTicker();
}

void URH_PlayerInventoryV2::CompletePendingOrder(const FString& OrderId, const FRH_InventoryOrderResult& Result)
{
	FPendingOrder Removed;
	if (!PendingOrders.RemoveAndCopyValue(OrderId, Removed))
	{
		return;
	}

	FRH_InventoryOrderResult Final = Result;
	if (Final.LootUuids.Num() == 0)
	{
		Final.LootUuids = Removed.LootUuids;
	}
	if (Final.PromoCode.IsEmpty())
	{
		Final.PromoCode = Removed.PromoCode;
	}

	// last: continuations run inline
	for (const TSharedRef<RH::FutureDetail::TPromiseGuard<FRH_InventoryOrderResult>>& Waiter : Removed.Waiters)
	{
		Waiter->Set(Final);
	}
}

void URH_PlayerInventoryV2::EnsurePendingTicker()
{
	if (PendingTickerHandle.IsValid() || PendingOrders.Num() == 0)
	{
		return;
	}

	const URH_PlayerDirectory* Directory = GetDirectory();
	const float Interval = Directory != nullptr ? Directory->GetPendingOrderPollIntervalSeconds() : 2.0f;
	PendingTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &URH_PlayerInventoryV2::OnPendingTick), FMath::Max(0.5f, Interval));
}

bool URH_PlayerInventoryV2::OnPendingTick(float DeltaTime)
{
	if (PendingOrders.Num() == 0)
	{
		PendingTickerHandle.Reset();
		return false;
	}

	const URH_PlayerDirectory* Directory = GetDirectory();
	const float Timeout = Directory != nullptr ? Directory->GetPendingOrderTimeoutSeconds() : 120.0f;
	const FDateTime Now = FDateTime::UtcNow();

	TArray<FString> ToFetch;
	TArray<FString> TimedOut;
	for (const TPair<FString, FPendingOrder>& Pair : PendingOrders)
	{
		if (Timeout > 0.0f && Now - Pair.Value.Started > FTimespan::FromSeconds(Timeout))
		{
			TimedOut.Add(Pair.Key);
		}
		else if (!Pair.Value.bFetchInFlight)
		{
			ToFetch.Add(Pair.Key);
		}
	}

	for (const FString& OrderId : TimedOut)
	{
		UE_LOG(LogRallyHereIntegration, Warning, TEXT("[%s] Order %s did not complete within %.0f seconds; giving up on it"), ANSI_TO_TCHAR(__FUNCTION__), *OrderId, Timeout);
		FRH_InventoryOrderResult Failure;
		Failure.OrderId = OrderId;
		Failure.PlayerUuid = GetPlayerUuid();
		Failure.ErrorMessage = FString::Printf(TEXT("Order did not complete within %.0f seconds"), Timeout);
		CompletePendingOrder(OrderId, Failure);
	}

	for (const FString& OrderId : ToFetch)
	{
		FetchOrder(OrderId);
	}

	if (PendingOrders.Num() == 0)
	{
		PendingTickerHandle.Reset();
		return false;
	}
	return true;
}

void URH_PlayerInventoryV2::PollOrderFeedIfDue(const FDateTime& Now, float IntervalSeconds)
{
	if (IntervalSeconds <= 0.0f || bOrderFeedInFlight)
	{
		return;
	}
	if (LastOrderFeedPoll.GetTicks() != 0 && Now - LastOrderFeedPoll < FTimespan::FromSeconds(IntervalSeconds))
	{
		return;
	}
	LastOrderFeedPoll = Now;

	if (!LastFullInventoryTime.IsSet())
	{
		// the feed starts at a full read; get one (the directory records the state)
		if (URH_PlayerDirectory* Directory = GetDirectory())
		{
			Directory->RequestAsync({ GetPlayerUuid() }, ERH_PlayerDataKinds::Inventory);
		}
		return;
	}

	const FAuthContextPtr AuthContext = GetAuthContext();
	if (!AuthContext.IsValid() || !AuthContext->IsLoggedIn())
	{
		return;
	}

	TGetOrders::Request Request;
	Request.AuthContext = AuthContext;
	Request.PlayerUuid = GetPlayerUuid();
	const FString* Cursor = bOrderFeedHasMeta ? OrderFeedMeta.GetCursorOrNull() : nullptr;
	const FDateTime* StartingPosition = bOrderFeedHasMeta ? OrderFeedMeta.GetStartingPositionOrNull() : nullptr;
	if (Cursor != nullptr)
	{
		Request.Cursor = *Cursor;
	}
	else if (StartingPosition != nullptr)
	{
		Request.StartingPosition = *StartingPosition;
	}
	else
	{
		Request.StartingPosition = LastFullInventoryTime.GetValue();
	}

	bOrderFeedInFlight = true;
	const int32 Priority = GetDefault<URH_IntegrationSettings>()->InventoryGetOrdersPriority;
	RH::Then(RH::CallAPI<TGetOrders>(RH_APIs::GetInventoryAPI(), Request, Priority), this, [this](RH::TAPIResponse<TGetOrders> Response)
	{
		bOrderFeedInFlight = false;

		const FRHAPI_PlayerOrdersResponse* Content = (Response.IsValid() && Response->IsSuccessful()) ? Response->TryGetDefaultContentAsPointer() : nullptr;
		if (Content == nullptr)
		{
			return;
		}

		OrderFeedMeta = Content->Page;
		bOrderFeedHasMeta = true;

		if (const TArray<FRHAPI_PlayerOrder>* Orders = Content->GetDataOrNull())
		{
			for (const FRHAPI_PlayerOrder& Order : *Orders)
			{
				HandleOrder(Order);
			}
		}
	});
}
