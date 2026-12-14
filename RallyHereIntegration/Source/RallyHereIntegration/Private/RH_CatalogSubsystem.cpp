// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0
#include "RH_CatalogSubsystem.h"
#include "RH_OnlineSubsystemNames.h"
#include "RH_GameInstanceSubsystem.h"
#include "RH_LocalPlayerSubsystem.h"
#include "OnlineSubsystem.h"
#include "OnlineSubsystemTypes.h"
#include "GenericPlatform/GenericPlatformChunkInstall.h"
#include "RallyHereIntegrationModule.h"
#include "RallyHereAPIHelpers.h"
#include "Engine/World.h"
#include "Misc/FileHelper.h"

void URH_CatalogSubsystem::Initialize()
{
	UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));
	Super::Initialize();

	InitPropertiesWithDefaultValues();
}

void URH_CatalogSubsystem::Deinitialize()
{
	UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s]"), ANSI_TO_TCHAR(__FUNCTION__));
	Super::Deinitialize();
	InitPropertiesWithDefaultValues();
}

void URH_CatalogSubsystem::Tick(float DeltaTime)
{
	for (const auto& PendingGetItemCallPair : PendingGetCatalogItemCalls)
	{
		SubmittedGetCatalogItemCalls.Add(PendingGetItemCallPair);

		auto Request = TGetCatalogItem::Request();
		Request.AuthContext = GetAuthContext();
		Request.ItemId = PendingGetItemCallPair.Key;

		TGetCatalogItem::DoCall(RH_APIs::GetCatalogAPI(), Request, TGetCatalogItem::Delegate::CreateUObject(this, &URH_CatalogSubsystem::OnGetCatalogItemResponse, PendingGetItemCallPair.Key), GetDefault<URH_IntegrationSettings>()->GetCatalogItemPriority);
	}

	PendingGetCatalogItemCalls.Empty();
	
	for (const auto& PendingGetLootCallPair : PendingGetCatalogLootCalls)
	{
		SubmittedGetCatalogLootCalls.Add(PendingGetLootCallPair);

		auto Request = TGetCatalogLoot::Request();
		Request.AuthContext = GetAuthContext();
		Request.LootId = PendingGetLootCallPair.Key;

		TGetCatalogLoot::DoCall(RH_APIs::GetCatalogAPI(), Request, TGetCatalogLoot::Delegate::CreateUObject(this, &URH_CatalogSubsystem::OnGetCatalogLootResponse, PendingGetLootCallPair.Key), GetDefault<URH_IntegrationSettings>()->GetCatalogLootPriority);
	}

	PendingGetCatalogLootCalls.Empty();
}

bool URH_CatalogSubsystem::GetXpTable(int32 XpTableId, FRHAPI_XpTable& XpTable) const
{
	if (auto FindXpTable = XpTables.Find(XpTableId))
	{
		XpTable = *FindXpTable;
		return true;
	}

	return false;
}

void URH_CatalogSubsystem::InitPropertiesWithDefaultValues()
{
	XpTables.Empty();
	InventoryBucketUseRuleSets.Empty();
	VendorRequests.Empty();
	CatalogVendors.Empty();
	CatalogItems.Empty();
	CatalogLootItems.Empty();
	CatalogPricePoints.Empty();
	TimeFrames.Empty();
	// Clear the id <-> UUID indexes with the maps they follow
	ItemUuidIndex.Reset();
	LootUuidIndex.Reset();
	VendorUuidIndex.Reset();
	XpTableUuidIndex.Reset();
	bCatalogIdMapReady = false;
	bCatalogIdMapDirty = false;
	
	GetCatalogAllETag.Reset();
	GetCatalogXpAllETag.Reset();
	GetCatalogPricePointsAllETag.Reset();
	GetCatalogVendorsAllETag.Reset();
	GetCatalogTimeFramesAllETag.Reset();
	GetCatalogInventoryBucketUseRuleSetsAllETag.Reset();
}

void URH_CatalogSubsystem::GetCatalogAll(const FRH_CatalogCallBlock& Delegate)
{
	auto Request = TGetCatalogAll::Request();

	Request.AuthContext = GetAuthContext();
	FRH_ObjectVersionCheck::ApplyDefaultGetBehavior(Request, GetCatalogAllETag);

	if (!TGetCatalogAll::DoCall(RH_APIs::GetCatalogAPI(), Request, TGetCatalogAll::Delegate::CreateUObject(this, &URH_CatalogSubsystem::OnGetCatalogAllResponse, Delegate), GetDefault<URH_IntegrationSettings>()->GetCatalogAllPriority))
	{
		Delegate.ExecuteIfBound(false, FRH_ErrorInfo());
	}
}

void URH_CatalogSubsystem::OnGetCatalogAllResponse(const TGetCatalogAll::Response& Resp, const FRH_CatalogCallBlock Delegate)
{
	SCOPED_NAMED_EVENT(RallyHere_OnGetCatalogAllResponse, FColor::Purple);
	
	const auto Content = Resp.TryGetDefaultContentAsPointer();
	if (Resp.IsSuccessful() && Content != nullptr)
	{
		// clear all subcomponent etag storage, as this is a full refresh
		GetCatalogAllETag.Reset();
		GetCatalogXpAllETag.Reset();
		GetCatalogPricePointsAllETag.Reset();
		GetCatalogVendorsAllETag.Reset();
		GetCatalogTimeFramesAllETag.Reset();
		GetCatalogInventoryBucketUseRuleSetsAllETag.Reset();

		Resp.TryGetDefaultHeader_ETag(GetCatalogAllETag);

		if (const auto& Data = Content->GetXpTablesOrNull())
		{
			SCOPED_NAMED_EVENT(XpTables, FColor::Purple);
			ParseAllXpTables(*Data);
			if (auto CacheInfo = Data->GetCacheInfoOrNull())
			{
				GetCatalogXpAllETag = CacheInfo->GetEtag();
			}
		}

		if (const auto& Data = Content->GetInventoryBucketUseRuleSetsOrNull())
		{
			SCOPED_NAMED_EVENT(InventoryBuckets, FColor::Purple);
			ParseAllInventoryBucketUseRuleSets(*Data);
			if (auto CacheInfo = Data->GetCacheInfoOrNull())
			{
				GetCatalogInventoryBucketUseRuleSetsAllETag = CacheInfo->GetEtag();
			}
		}

		CatalogVendors.Empty();
		bCatalogIdMapDirty |= VendorUuidIndex.Reset(); // vendor UUID index follows CatalogVendors
		if (const auto& Data = Content->GetVendorsOrNull())
		{
			SCOPED_NAMED_EVENT(Vendors, FColor::Purple);
			if (const auto& Vendors = (*Data).GetVendorsOrNull())
			{
				CatalogVendors.Reserve(Vendors->Num());
				for (const auto& VendorPair : (*Vendors))
				{
					// Index the vendor UUID
					const int32 VendorId = FCString::Atoi(*VendorPair.Key);
					CatalogVendors.Add(VendorId, VendorPair.Value);
					IndexVendorUuid(VendorId, VendorPair.Value);
				}
			}
			if (auto CacheInfo = Data->GetCacheInfoOrNull())
			{
				GetCatalogVendorsAllETag = CacheInfo->GetEtag();
			}
		}

		// Take the loot from the vendors, as the vendor handlers do. The top-level loot section repeats the same loot
		// (the server puts the same objects in both), so it is not read, and a saved catalog can leave it out.
		CatalogLootItems.Empty();
		bCatalogIdMapDirty |= LootUuidIndex.Reset(); // loot UUID index follows CatalogLootItems
		{
			SCOPED_NAMED_EVENT(Loot, FColor::Purple);
			for (const auto& VendorPair : CatalogVendors)
			{
				if (const auto* VendorItems = VendorPair.Value.GetLootOrNull())
				{
					for (const auto& VendorItem : (*VendorItems))
					{
						CatalogLootItems.Add(VendorItem.Value.GetLootId(), VendorItem.Value);
						IndexLootUuid(VendorItem.Value.GetLootId(), VendorItem.Value); // index the loot UUID
					}
				}
			}
		}

		CatalogItems.Empty();
		bCatalogIdMapDirty |= ItemUuidIndex.Reset(); // item UUID index follows CatalogItems (ParseCatalogItem refills it)
		if (const auto& Data = Content->GetItemsOrNull())
		{
			SCOPED_NAMED_EVENT(Items, FColor::Purple);
			if (const auto& Items = (*Data).GetItemsOrNull())
			{
				CatalogItems.Reserve(Items->Num());
				for (const auto& ItemPair : (*Items))
				{
					ParseCatalogItem(ItemPair.Value, FCString::Atoi(*ItemPair.Key));
				}
			}
			// no etag, generally embedded in the vendors
		}

		CatalogPricePoints.Empty();
		if (const auto Data = Content->GetPricePointsOrNull())
		{
			SCOPED_NAMED_EVENT(PricePoints, FColor::Purple);
			if (auto PricePoints = (*Data).GetPricePointsOrNull())
			{
				CatalogPricePoints.Reserve(PricePoints->Num());
				for (const auto& PricePointPair : *PricePoints)
				{
					CatalogPricePoints.Add(FGuid(PricePointPair.Key), PricePointPair.Value);
				}
			}
			if (auto CacheInfo = Data->GetCacheInfoOrNull())
			{
				GetCatalogPricePointsAllETag = CacheInfo->GetEtag();
			}
		}

		TimeFrames.Empty();
		if (const auto& Data = Content->GetTimeFramesOrNull())
		{
			SCOPED_NAMED_EVENT(TimeFrames, FColor::Purple);
			if (const auto& TimeframeData = (*Data).GetTimeFramesOrNull())
			{
				TimeFrames.Reserve(TimeframeData->Num());
				for (const auto& TimeFramePair : (*TimeframeData))
				{
					TimeFrames.Add(FCString::Atoi(*TimeFramePair.Key), TimeFramePair.Value);
				}
			}
			if (auto CacheInfo = Data->GetCacheInfoOrNull())
			{
				GetCatalogTimeFramesAllETag = CacheInfo->GetEtag();
			}
		}

		// A full catalog (fetched or imported from the boot dump) makes the id <-> UUID map ready
		if (!bCatalogIdMapReady)
		{
			bCatalogIdMapReady = true;
			bCatalogIdMapDirty = true;
		}
		LogCatalogUuidGaps(TEXT("GetCatalogAll"));
	}

	BroadcastCatalogIdMapUpdatedIfDirty(); // tell UUID consumers before the completion callback
	Delegate.ExecuteIfBound(Resp.IsSuccessful() || Resp.GetHttpResponseCode() == EHttpResponseCodes::NotModified, FRH_ErrorInfo(Resp));
}

void URH_CatalogSubsystem::GetCatalogXpAll(const FRH_CatalogCallBlock& Delegate)
{
	auto Request = TGetCatalogXpAll::Request();
	
	Request.AuthContext = GetAuthContext();
	FRH_ObjectVersionCheck::ApplyDefaultGetBehavior(Request, GetCatalogXpAllETag);

	if (!TGetCatalogXpAll::DoCall(RH_APIs::GetCatalogAPI(), Request, TGetCatalogXpAll::Delegate::CreateUObject(this, &URH_CatalogSubsystem::OnGetCatalogXpAllResponse, Delegate), GetDefault<URH_IntegrationSettings>()->GetCatalogXpAllPriority))
	{
		Delegate.ExecuteIfBound(false, FRH_ErrorInfo());
	}
}

void URH_CatalogSubsystem::OnGetCatalogXpAllResponse(const TGetCatalogXpAll::Response& Resp, const FRH_CatalogCallBlock Delegate)
{
	const auto Content = Resp.TryGetDefaultContentAsPointer();
	if (Resp.IsSuccessful() && Content != nullptr)
	{
		Resp.TryGetDefaultHeader_ETag(GetCatalogXpAllETag);

		ParseAllXpTables(*Content);
		LogCatalogUuidGaps(TEXT("GetCatalogXpAll")); // show entries without a UUID
	}

	BroadcastCatalogIdMapUpdatedIfDirty(); // tell UUID consumers before the completion callback
	Delegate.ExecuteIfBound(Resp.IsSuccessful() || Resp.GetHttpResponseCode() == EHttpResponseCodes::NotModified, FRH_ErrorInfo(Resp));
}

void URH_CatalogSubsystem::GetCatalogItem(int32 ItemId, const FRH_CatalogCallBlock& Delegate)
{
	// #RHTODO: Implement refreshing item based on Etag

	if (GetCatalogItemByItemId(ItemId))
	{
		Delegate.ExecuteIfBound(true, FRH_ErrorInfo());
		return;
	}

	// First check if there is a submitted call we can add our delegate to.
	if (const auto& findSubmittedItem = SubmittedGetCatalogItemCalls.Find(ItemId))
	{
		(*findSubmittedItem).Add(Delegate);
		return;
	}
	// The check if there is a pending call we can add our delegate to.
	else if (const auto& findPendingItem = PendingGetCatalogItemCalls.Find(ItemId))
	{
		(*findPendingItem).Add(Delegate);
		return;
	}
	// Finally just create a new pending call.
	else
	{
		PendingGetCatalogItemCalls.Add(ItemId, TArray<FRH_CatalogCallBlock>{Delegate});
	}
}

void URH_CatalogSubsystem::GetCatalogLoot(int32 LootId, const FRH_CatalogCallBlock& Delegate)
{
	if (GetLootByLootId(LootId) != nullptr)
	{
		Delegate.ExecuteIfBound(true, FRH_ErrorInfo());
		return;
	}

	// First check if there is a submitted call we can add our delegate to.
	if (const auto& findSubmitted = SubmittedGetCatalogLootCalls.Find(LootId))
	{
		(*findSubmitted).Add(Delegate);
		return;
	}
	// The check if there is a pending call we can add our delegate to.
	else if (const auto& findPending = PendingGetCatalogLootCalls.Find(LootId))
	{
		(*findPending).Add(Delegate);
		return;
	}
	// Finally just create a new pending call.
	else
	{
		PendingGetCatalogLootCalls.Add(LootId, TArray<FRH_CatalogCallBlock>{Delegate});
	}
}

void URH_CatalogSubsystem::OnGetCatalogItemResponse(const TGetCatalogItem::Response& Resp, int32 ItemId)
{
	const auto Content = Resp.TryGetDefaultContentAsPointer();
	if (Resp.IsSuccessful() && Content != nullptr)
	{
		ParseCatalogItem(*Content, ItemId);
	}

	BroadcastCatalogIdMapUpdatedIfDirty(); // tell UUID consumers before the completion callbacks
	TArray<FRH_CatalogCallBlock> CallbackList;
	if (SubmittedGetCatalogItemCalls.RemoveAndCopyValue(ItemId, CallbackList))
	{
		for (const auto& Delegate : CallbackList)
		{
			Delegate.ExecuteIfBound(Resp.IsSuccessful(), FRH_ErrorInfo(Resp));
		}
	}	
}


void URH_CatalogSubsystem::OnGetCatalogLootResponse(const TGetCatalogLoot::Response& Resp, int32 LootId)
{
	const auto Content = Resp.TryGetDefaultContentAsPointer();
	if (Resp.IsSuccessful() && Content != nullptr)
	{
		if (const auto& FoundExisting = CatalogLootItems.Find(Content->GetLootId()))
		{
			*FoundExisting = *Content;
		}
		else
		{
			CatalogLootItems.Add(Content->GetLootId(), *Content);
		}
		IndexLootUuid(Content->GetLootId(), *Content); // index the loot UUID
	}

	BroadcastCatalogIdMapUpdatedIfDirty(); // tell UUID consumers before the completion callbacks
	TArray<FRH_CatalogCallBlock> CallbackList;
	if (SubmittedGetCatalogLootCalls.RemoveAndCopyValue(LootId, CallbackList))
	{
		for (const auto& Delegate : CallbackList)
		{
			Delegate.ExecuteIfBound(Resp.IsSuccessful(), FRH_ErrorInfo(Resp));
		}
	}	
}

void URH_CatalogSubsystem::ParseAllXpTables(const FRHAPI_XpTables& Content)
{
	if (const auto NewXpTables = Content.GetXpTablesOrNull())
	{
		XpTables.Empty(NewXpTables->Num());
		bCatalogIdMapDirty |= XpTableUuidIndex.Reset(); // XP table UUID index follows XpTables

		for (auto const& XpTable : *NewXpTables)
		{
			int32 TableId = FCString::Atoi(*XpTable.Key);
			XpTables.Add(FCString::Atoi(*XpTable.Key), XpTable.Value);
			IndexXpTableUuid(TableId, XpTable.Value); // index the XP table UUID
		}
	}
}

void URH_CatalogSubsystem::GetCatalogInventoryBucketUseRuleSetsAll(const FRH_CatalogCallBlock& Delegate)
{
	auto Request = TGetCatalogInventoryBucketUseRuleSetsAll::Request();

	Request.AuthContext = GetAuthContext();
	FRH_ObjectVersionCheck::ApplyDefaultGetBehavior(Request, GetCatalogInventoryBucketUseRuleSetsAllETag);

	if (!TGetCatalogInventoryBucketUseRuleSetsAll::DoCall(RH_APIs::GetCatalogAPI(), Request, TGetCatalogInventoryBucketUseRuleSetsAll::Delegate::CreateUObject(this, &URH_CatalogSubsystem::OnGetCatalogInventoryBucketUseRuleSetsAllResponse, Delegate), GetDefault<URH_IntegrationSettings>()->GetCatalogInventoryBucketUseRuleSetsAllPriority))
	{
		Delegate.ExecuteIfBound(false, FRH_ErrorInfo());
	}
}

void URH_CatalogSubsystem::OnGetCatalogInventoryBucketUseRuleSetsAllResponse(const TGetCatalogInventoryBucketUseRuleSetsAll::Response& Resp, const FRH_CatalogCallBlock Delegate)
{
	const auto Content = Resp.TryGetDefaultContentAsPointer();
	if (Resp.IsSuccessful() && Content != nullptr)
	{
		Resp.TryGetDefaultHeader_ETag(GetCatalogInventoryBucketUseRuleSetsAllETag);

		ParseAllInventoryBucketUseRuleSets(*Content);
	}

	Delegate.ExecuteIfBound(Resp.IsSuccessful() || Resp.GetHttpResponseCode() == EHttpResponseCodes::NotModified, FRH_ErrorInfo(Resp));
}

void URH_CatalogSubsystem::ParseAllInventoryBucketUseRuleSets(const FRHAPI_InventoryBucketUseRuleSets& Content)
{
	const auto RuleSets = Content.GetRuleSetsOrNull();
	if (RuleSets != nullptr)
	{
		InventoryBucketUseRuleSets = *RuleSets;
	}
}

bool URH_CatalogSubsystem::CanRulesetUsePlatformForBucket(const FString& InventoryBucketRulesetId, ERHAPI_InventoryBucket TargetBucket, ERHAPI_InventoryBucket ItemInventoryBucket, bool* OutSuccess) const
{
	auto findRuleset = InventoryBucketUseRuleSets.Find(InventoryBucketRulesetId);
	if (!findRuleset)
	{
		if (OutSuccess)
		{
			*OutSuccess = false;
		}
		return false;
	}
	
	if (OutSuccess)
	{
		*OutSuccess = true;
	}
	
	const FRHAPI_InventoryBucketUseRuleSet& ruleset = *findRuleset;
	const FString& TargetBucketString = EnumToString(TargetBucket);
	const FString& FallbackBucketString = EnumToString(ERHAPI_InventoryBucket::None);

	TArray<ERHAPI_InventoryBucket> InventoryBucketUseOrder;
	TArray<ERHAPI_InventoryBucket> FallbackInventoryBucketUseOrder;

	if (const auto& rules = ruleset.GetRulesOrNull())
	{
		for (const auto& rule : *rules)
		{
			if (rule.Key == TargetBucketString)
			{
				InventoryBucketUseOrder = rule.Value;
				break;
			}
			else if (rule.Key == FallbackBucketString)
			{
				FallbackInventoryBucketUseOrder = rule.Value;
			}
		}
	}

	if (InventoryBucketUseOrder.Num())
	{
		return InventoryBucketUseOrder.Contains(ItemInventoryBucket);
	}
	else if (FallbackInventoryBucketUseOrder.Num())
	{
		return FallbackInventoryBucketUseOrder.Contains(ItemInventoryBucket);
	}
	return false;
}

TArray<int32> FRH_VendorRequestState::GetAllKnownVendorIds() const
{
	TArray<int32> KnownVendorIds = Request.VendorIds;

	if(!Catalog.IsValid())
	{
		return KnownVendorIds;
	}
	
	// need to check if subvendors are not cached as well, so add all known ones to the list before we check
	for (auto i = 0; i < KnownVendorIds.Num(); ++i)
	{
		const auto VendorId = KnownVendorIds[i];
		if (const auto& FindItem = Catalog->GetVendors().Find(VendorId))
		{
			if (const auto* VendorItems = FindItem->GetLootOrNull())
			{
				for (const auto& VendorItem : (*VendorItems))
				{
					if (const auto& SubVendorId = VendorItem.Value.GetSubVendorIdOrNull())
					{
						KnownVendorIds.AddUnique(*SubVendorId);
					}
				}
			}
		}
	}

	return KnownVendorIds;
}

TArray<int32> FRH_VendorRequestState::GetAwaitedVendorIds() const
{	
	const auto VendorIds = Request.bRecurseSubvendors ? GetAllKnownVendorIds() : Request.VendorIds;

	TArray<int32> AwaitedVendorIds;

	if(!Catalog.IsValid())
	{
		return AwaitedVendorIds;
	}
	
	for (const auto VendorId : VendorIds)
	{
		// if the vendor is not cached, we are awaiting it
		if (!Catalog->GetVendors().Contains(VendorId))
		{
			AwaitedVendorIds.Add(VendorId);
		}
		// if we are not checking the cache, and we have not yet received this vendor, we are awaiting it
		else if (!Request.bSkipCachedVendors && !VendorsReceived.Contains(VendorId))
		{
			AwaitedVendorIds.Add(VendorId);
		}
	}

	return AwaitedVendorIds;
}

void URH_CatalogSubsystem::GetCatalogVendor(const FRHVendorGetRequest& InVendorRequest)
{
	// If there were no requested vendors, fail the request.
	if (InVendorRequest.VendorIds.Num() == 0)
	{
		InVendorRequest.Delegate.ExecuteIfBound(false, FRH_ErrorInfo());
		return;
	}

	// remove any vendors from the list that are already cached, if desired
	auto Request = VendorRequests.Add_GetRef(FRH_VendorRequestState(this, InVendorRequest));

	// initiate processing
	ProcessVendorRequests();	
}

void URH_CatalogSubsystem::GetCatalogVendorSingle(int32 VendorId, const FRH_GenericSuccessWithErrorBlock& Delegate)
{
	auto Request = TGetCatalogVendor::Request();

	if (!Request.IfNoneMatch.IsSet())
	{
		if (const auto& FindItem = CatalogVendors.Find(VendorId))
		{
			if (const auto& CacheInfo = (*FindItem).GetCacheInfoOrNull())
			{
				if (!CacheInfo->GetEtag().IsEmpty())
				{
					FRH_ObjectVersionCheck::ApplyDefaultGetBehavior(Request, CacheInfo->GetEtag());
				}
			}
		}
	}

	Request.VendorId = VendorId;
	Request.AuthContext = GetAuthContext();

	auto Helper = MakeShared<FRH_SimpleQueryHelper<TGetCatalogVendor>>(
		TGetCatalogVendor::Delegate::CreateUObject(this, &URH_CatalogSubsystem::OnGetCatalogVendorResponseUpdate, VendorId),
		FRH_GenericSuccessWithErrorDelegate::CreateUObject(this, &URH_CatalogSubsystem::OnGetCatalogVendorResponseComplete, VendorId, Delegate),
		GetDefault<URH_IntegrationSettings>()->GetCatalogVendorPriority
	);

	InFlightVendorRequests.Add(VendorId, Helper);

	Helper->Start(RH_APIs::GetCatalogAPI(), Request);
}

void URH_CatalogSubsystem::OnGetCatalogVendorResponseUpdate(const TGetCatalogVendor::Response& Resp, int32 VendorId)
{
	// this functon is only called on a successful vendor request, and is responsible for updating the cache with the new vendor data
	check(Resp.IsSuccessful());
	const auto Content = Resp.TryGetDefaultContentAsPointer();
	check(Content != nullptr);

	const auto& Vendor = CatalogVendors.Add(VendorId, *Content);
	IndexVendorUuid(VendorId, Vendor); // index the vendor UUID

	// parse data into local caches
	TArray<int32> SubVendors;
	if (const auto* VendorItems = Vendor.GetLootOrNull())
	{
		for (const auto& VendorItem : (*VendorItems))
		{
			if (const auto& FindItem = CatalogLootItems.Find(VendorItem.Value.GetLootId()))
			{
				*FindItem = VendorItem.Value;
			}
			else
			{
				CatalogLootItems.Add(VendorItem.Value.GetLootId(), VendorItem.Value);
			}
			IndexLootUuid(VendorItem.Value.GetLootId(), VendorItem.Value); // index the loot UUID

			if (const auto& Item = VendorItem.Value.GetItemOrNull())
			{
				int32 ItemId = VendorItem.Value.GetItemId(0);

				if (ItemId != 0)
				{
					ParseCatalogItem((*Item), ItemId);
				}
			}
		}
	}

	BroadcastCatalogIdMapUpdatedIfDirty(); // tell UUID consumers before the vendor request completes
}

void URH_CatalogSubsystem::OnGetCatalogVendorResponseComplete(bool bSuccess, const FRH_ErrorInfo& ErrorInfo, int32 VendorId, FRH_GenericSuccessWithErrorBlock Delegate)
{
	// remove from in flight list
	InFlightVendorRequests.Remove(VendorId);
	// forward on single vendor fetch delegate, as it is now complete
	Delegate.ExecuteIfBound(bSuccess, ErrorInfo);

	// update in flight requests with status of this vendor if they are interested in it.
	{
		const auto Vendor = CatalogVendors.Find(VendorId);
		if (bSuccess && Vendor != nullptr)
		{
			// notify requests that the vendor was received
			for (auto& Request : VendorRequests)
			{
				// let the request know that vendor data was received
				Request.NotifyVendorReceived(VendorId, *Vendor);
			}

			// request completion success is handled in the processing function, which determines if any work remains to be done for the request and kicks off new work if needed
		}
		else
		{
			// vendor failed to be retrieved, or was retrieved but did not make it into the cache, treat both as failures
			TArray<FRH_CatalogCallBlock> CompletedRequestDelegates;

			// vendor could not be retrieved, fail any requests that were expecting this vendor
			for (int32 i = VendorRequests.Num() - 1; i >= 0; i--)
			{
				if (VendorRequests[i].NotifyVendorFailure(VendorId))
				{
					CompletedRequestDelegates.Add(VendorRequests[i].Request.Delegate);
					VendorRequests.RemoveAt(i);
				}
			}

			// execute any completed request delegates to propagate the failure (this happens last so that the processing state is complete before the delegates are executed)
			for (const auto& CompletionDelegate : CompletedRequestDelegates)
			{
				CompletionDelegate.ExecuteIfBound(false, ErrorInfo);
			}
		}

		// kick any new requests as needed
		ProcessVendorRequests();
	}
}

void URH_CatalogSubsystem::ProcessVendorRequests()
{
	// keep track of any subvendors we need to request (that are newly added to any request, and thus were not already kicked off)
	TArray<int32> VendorsToRequest;

	TArray<FRH_CatalogCallBlock> CompletedRequestDelegates;
	
	// scan through requests, fulfilling them as needed
	for (int32 i = VendorRequests.Num() - 1; i >= 0; i--)
	{
		auto& Request = VendorRequests[i];

		// check if the request is now complete
		TArray<int32> AwaitedVendors;
		if (Request.IsComplete(AwaitedVendors))
		{
			// copy the delegate and remove the request (the request will be invalid once removed from the list)
			CompletedRequestDelegates.Add(Request.Request.Delegate);
			VendorRequests.RemoveAt(i);
		}
		else
		{
			// if the request is not complete, make sure any awaited vendors are requested
			for (int32 AwaitedVendorId : AwaitedVendors)
			{
				// if the awaited vendor is not already in flight, add it to the list of subvendors to request
				if (!InFlightVendorRequests.Contains(AwaitedVendorId))
				{
					VendorsToRequest.Add(AwaitedVendorId);
				}
			}
		}
	}

	// request any subvendors determined to be needed (they are requested via a recursion request and are not in flight)
	for (int32 SubVendorId : VendorsToRequest)
	{
		GetCatalogVendorSingle(SubVendorId);
	}

	// finally, execute any completed request delegates (this happens last so that the processing state is complete before the delegates are executed)
	for (const auto& Delegate : CompletedRequestDelegates)
	{
		Delegate.ExecuteIfBound(true, FRH_ErrorInfo());
	}
}


URH_CatalogItem* URH_CatalogSubsystem::ParseCatalogItem(const FRHAPI_Item& CatalogItem, int32 ItemId)
{
	// Find or create the Item we are updating
	URH_CatalogItem* Item = nullptr;
	bool ItemAdded = false;

	if (const auto& FindItem = CatalogItems.Find(ItemId))
	{
		Item = *FindItem;
	}

	if (Item == nullptr)
	{
		// If we don't have an item record yet, create one and parse the Item Contents
		Item = NewObject<URH_CatalogItem>();
		CatalogItems.Add(ItemId, Item);
		ItemAdded = true;
	}

	IndexItemUuid(ItemId, CatalogItem); // index the item UUID (also when the ETag is unchanged; cheap and keeps the index whole)

	if (const auto CacheInfo = CatalogItem.GetCacheInfoOrNull())
	{
		// If our ETag is the same, then we don't need to update this item
		if (Item->ETag == CacheInfo->Etag)
		{
			return Item;
		}

		// If our ETag has changed, wipe ourselves to defaults
		Item->Clear();
		Item->ETag = CacheInfo->Etag;
	}

	Item->InitializeFromCatalogItem(CatalogItem, ItemId);

	if (ItemAdded)
	{
		OnCatalogItemAdded.ExecuteIfBound(Item);
	}

	return Item;
}

void URH_CatalogSubsystem::GetCatalogVendorsAll(const FRH_CatalogCallBlock& Delegate)
{
	auto Request = TGetCatalogVendorsAll::Request();

	Request.AuthContext = GetAuthContext();
	FRH_ObjectVersionCheck::ApplyDefaultGetBehavior(Request, GetCatalogVendorsAllETag);

	if (!TGetCatalogVendorsAll::DoCall(RH_APIs::GetCatalogAPI(), Request, TGetCatalogVendorsAll::Delegate::CreateUObject(this, &URH_CatalogSubsystem::OnGetCatalogVendorsAllResponse, Delegate), GetDefault<URH_IntegrationSettings>()->GetCatalogVendorsAllPriority))
	{
		Delegate.ExecuteIfBound(false, FRH_ErrorInfo());
	}
}

void URH_CatalogSubsystem::OnGetCatalogVendorsAllResponse(const TGetCatalogVendorsAll::Response& Resp, const FRH_CatalogCallBlock Delegate)
{
	const auto Content = Resp.TryGetDefaultContentAsPointer();
	if (Resp.IsSuccessful() && Content != nullptr)
	{
		Resp.TryGetDefaultHeader_ETag(GetCatalogVendorsAllETag);

		CatalogVendors.Empty();
		CatalogLootItems.Empty();
		// Vendor and loot UUID indexes follow CatalogVendors and CatalogLootItems
		bCatalogIdMapDirty |= VendorUuidIndex.Reset();
		bCatalogIdMapDirty |= LootUuidIndex.Reset();

		if (const auto& Data = Content->GetVendorsOrNull())
		{
			for (const auto& VendorPair : (*Data))
			{
				// Index the vendor UUID
				const int32 VendorId = FCString::Atoi(*VendorPair.Key);
				CatalogVendors.Add(VendorId, VendorPair.Value);
				IndexVendorUuid(VendorId, VendorPair.Value);

				if (const auto* VendorItems = VendorPair.Value.GetLootOrNull())
				{
					for (const auto& VendorItem : (*VendorItems))
					{
						CatalogLootItems.Add(VendorItem.Value.GetLootId(), VendorItem.Value);
						IndexLootUuid(VendorItem.Value.GetLootId(), VendorItem.Value); // index the loot UUID

						if (const auto& Item = VendorItem.Value.GetItemOrNull())
						{
							int32 ItemId = VendorItem.Value.GetItemId(0);

							if (ItemId != 0)
							{
								ParseCatalogItem((*Item), ItemId);
							}
						}
					}
				}
			}
		}

		LogCatalogUuidGaps(TEXT("GetCatalogVendorsAll")); // show entries without a UUID
	}

	BroadcastCatalogIdMapUpdatedIfDirty(); // tell UUID consumers before the completion callback
	Delegate.ExecuteIfBound(Resp.IsSuccessful() || Resp.GetHttpResponseCode() == EHttpResponseCodes::NotModified, FRH_ErrorInfo(Resp));
}

void URH_CatalogSubsystem::GetCatalogPricePointsAll(const FRH_CatalogCallBlock& Delegate)
{
	auto Request = TGetCatalogPricePointsAll::Request();
	
	Request.AuthContext = GetAuthContext();
	FRH_ObjectVersionCheck::ApplyDefaultGetBehavior(Request, GetCatalogPricePointsAllETag);

	if (!TGetCatalogPricePointsAll::DoCall(RH_APIs::GetCatalogAPI(), Request, TGetCatalogPricePointsAll::Delegate::CreateUObject(this, &URH_CatalogSubsystem::OnGetCatalogPricePointsAllResponse, Delegate), GetDefault<URH_IntegrationSettings>()->GetCatalogPricePointsAllPriority))
	{
		Delegate.ExecuteIfBound(false, FRH_ErrorInfo());
	}
}

void URH_CatalogSubsystem::OnGetCatalogPricePointsAllResponse(const TGetCatalogPricePointsAll::Response& Resp, const FRH_CatalogCallBlock Delegate)
{
	const auto Content = Resp.TryGetDefaultContentAsPointer();
	if (Resp.IsSuccessful() && Content != nullptr)
	{
		Resp.TryGetDefaultHeader_ETag(GetCatalogPricePointsAllETag);

		CatalogPricePoints.Empty();

		if (const auto PricePoints = Content->GetPricePointsOrNull())
		{
			for (const auto& PricePointPair : *PricePoints)
			{
				CatalogPricePoints.Add(FGuid(PricePointPair.Key), PricePointPair.Value);
			}
		}
	}

	Delegate.ExecuteIfBound(Resp.IsSuccessful() || Resp.GetHttpResponseCode() == EHttpResponseCodes::NotModified, FRH_ErrorInfo(Resp));
}

void URH_CatalogSubsystem::GetCatalogTimeFramesAll(const FRH_CatalogCallBlock& Delegate)
{
	auto Request = TGetCatalogTimeFramesAll::Request();

	Request.AuthContext = GetAuthContext();
	FRH_ObjectVersionCheck::ApplyDefaultGetBehavior(Request, GetCatalogTimeFramesAllETag);

	if (!TGetCatalogTimeFramesAll::DoCall(RH_APIs::GetCatalogAPI(), Request, TGetCatalogTimeFramesAll::Delegate::CreateUObject(this, &URH_CatalogSubsystem::OnGetCatalogTimeFramesAllResponse, Delegate), GetDefault<URH_IntegrationSettings>()->GetCatalogTimeFramesAllPriority))
	{
		Delegate.ExecuteIfBound(false, FRH_ErrorInfo());
	}
}

void URH_CatalogSubsystem::OnGetCatalogTimeFramesAllResponse(const TGetCatalogTimeFramesAll::Response& Resp, const FRH_CatalogCallBlock Delegate)
{
	const auto Content = Resp.TryGetDefaultContentAsPointer();
	if (Resp.IsSuccessful() && Content != nullptr)
	{
		Resp.TryGetDefaultHeader_ETag(GetCatalogTimeFramesAllETag);

		TimeFrames.Empty();

		if (const auto& Data = Content->GetTimeFramesOrNull())
		{
			for (const auto& TimeFramePair : (*Data))
			{
				TimeFrames.Add(FCString::Atoi(*TimeFramePair.Key), TimeFramePair.Value);
			}
		}
	}

	Delegate.ExecuteIfBound(Resp.IsSuccessful() || Resp.GetHttpResponseCode() == EHttpResponseCodes::NotModified, FRH_ErrorInfo(Resp));
}

void URH_CatalogSubsystem::ExportCatalogToFile(const FString& FilePath, const FRH_GenericSuccessWithErrorBlock& Delegate) const
{
	FString Path = FilePath.Len() > 0 ? FilePath : GetDefaultCatalogFileExportPath();

	auto Request = TGetCatalogAll::Request();
	
	Request.AuthContext = GetAuthContext();

	struct FCallContext
	{
		FString Path;
		bool bWrittenToFile = false;
	};
	TSharedPtr<FCallContext> Context = MakeShared<FCallContext>();
	Context->Path = Path;
	
	auto Helper = MakeShared<FRH_SimpleQueryHelper<TGetCatalogAll>>(
		TGetCatalogAll::Delegate::CreateWeakLambda(this, [this, Context, Path](const TGetCatalogAll::Response& Resp)
		{
			// if the request was successful, write the data to the file
			FRH_HttpResponseSerializable SerializableResponse(Resp.GetHttpResponse());
			Context->bWrittenToFile = SerializableResponse.ExportToFile(Context->Path);
		}),
		FRH_GenericSuccessWithErrorDelegate::CreateWeakLambda(this, [Delegate, Context](bool bSuccess, const FRH_ErrorInfo& ErrorInfo)
		{
			if (!bSuccess)
			{
				Delegate.ExecuteIfBound(bSuccess, ErrorInfo);
			}
			else
			{
				// todo - adjust error info?
				Delegate.ExecuteIfBound(Context->bWrittenToFile, ErrorInfo);
			}
		}),
		GetDefault<URH_IntegrationSettings>()->GetCatalogAllPriority
	);

	Helper->Start(RH_APIs::GetCatalogAPI(), Request);
}
void URH_CatalogSubsystem::ImportCatalogFromFile(const FString& FilePath, const FRH_CatalogCallBlock& Delegate)
{
	FString Path = FilePath.Len() > 0 ? FilePath : GetDefaultCatalogFileExportPath();

	TSharedRef<FRH_HttpResponseSerializable> Response = MakeShareable(new FRH_HttpResponseSerializable());
	auto HttpResponsePtr = Response;
	if(Response->ImportFromFile(Path))
	{
		auto InnerDelegate = TGetCatalogAll::Delegate::CreateUObject(this, &URH_CatalogSubsystem::OnGetCatalogAllResponse, Delegate);
		RallyHereAPI::FRequestMetadata Metadata = FRH_HttpResponseSerializable::GetSerializableResponseMetadata();

		// inject response into the catalog API
		RH_APIs::GetCatalogAPI()->OnGetCatalogAllResponse(nullptr, HttpResponsePtr, true, InnerDelegate, Metadata, nullptr, GetDefault<URH_IntegrationSettings>()->GetCatalogAllPriority);
	}
	else
	{
		Delegate.ExecuteIfBound(false, FRH_ErrorInfo());
	}
}

void URH_CatalogSubsystem::ImportCatalogFromJsonFile(const FString& JsonFilePath, const FString& ETag, const FRH_CatalogCallBlock& Delegate)
{
	TArray<uint8> Body;
	if (JsonFilePath.IsEmpty() || !FFileHelper::LoadFileToArray(Body, *JsonFilePath, FILEREAD_Silent) || Body.Num() == 0)
	{
		Delegate.ExecuteIfBound(false, FRH_ErrorInfo());
		return;
	}

	// The ETag is sent back to the server exactly as it was received, so it is stored without any change.
	TArray<FString> Headers;
	if (!ETag.IsEmpty())
	{
		Headers.Add(FString::Printf(TEXT("ETag: %s"), *ETag));
	}

	TSharedRef<FRH_HttpResponseSerializable> Response = MakeShared<FRH_HttpResponseSerializable>(EHttpResponseCodes::Ok, TEXT("application/json"), Headers, MoveTemp(Body));
	auto HttpResponsePtr = Response;

	auto InnerDelegate = TGetCatalogAll::Delegate::CreateUObject(this, &URH_CatalogSubsystem::OnGetCatalogAllResponse, Delegate);
	RallyHereAPI::FRequestMetadata Metadata = FRH_HttpResponseSerializable::GetSerializableResponseMetadata();

	// inject response into the catalog API (a body over the inline size limit of the API settings is parsed on a worker thread)
	RH_APIs::GetCatalogAPI()->OnGetCatalogAllResponse(nullptr, HttpResponsePtr, true, InnerDelegate, Metadata, nullptr, GetDefault<URH_IntegrationSettings>()->GetCatalogAllPriority);
}

///

// Integer id <-> UUID indexes, UUID lookups and translation
bool FRH_CatalogIdUuidIndex::Set(int32 Id, const FGuid* Uuid, const TCHAR* TypeName)
{
	const bool bHasNewUuid = Uuid != nullptr && Uuid->IsValid();
	const FGuid NewUuid = bHasNewUuid ? *Uuid : FGuid();

	bool bChanged = false;
	if (const FGuid* OldUuid = IdToUuid.Find(Id))
	{
		if (bHasNewUuid && *OldUuid == NewUuid)
		{
			return false;
		}
		bChanged = Remove(Id);
	}

	if (!bHasNewUuid)
	{
		return bChanged;
	}

	// a UUID belongs to one id; if the catalog moved it, the newest entry wins
	if (const int32* OtherId = UuidToId.Find(NewUuid))
	{
		UE_LOG(LogRallyHereIntegration, Warning, TEXT("[%s] %s UUID %s moved from id %d to id %d"), ANSI_TO_TCHAR(__FUNCTION__), TypeName, *NewUuid.ToString(EGuidFormats::DigitsWithHyphensLower), *OtherId, Id);
		IdToUuid.Remove(*OtherId);
	}

	UuidToId.Add(NewUuid, Id);
	IdToUuid.Add(Id, NewUuid);
	return true;
}

bool FRH_CatalogIdUuidIndex::Remove(int32 Id)
{
	FGuid OldUuid;
	if (!IdToUuid.RemoveAndCopyValue(Id, OldUuid))
	{
		return false;
	}

	const int32* Owner = UuidToId.Find(OldUuid);
	if (Owner != nullptr && *Owner == Id)
	{
		UuidToId.Remove(OldUuid);
	}
	return true;
}

bool FRH_CatalogIdUuidIndex::Reset()
{
	const bool bChanged = IdToUuid.Num() > 0 || UuidToId.Num() > 0;
	IdToUuid.Empty();
	UuidToId.Empty();
	return bChanged;
}

void URH_CatalogSubsystem::IndexItemUuid(int32 ItemId, const FRHAPI_Item& Item)
{
	bCatalogIdMapDirty |= ItemUuidIndex.Set(ItemId, Item.GetItemUuidOrNull(), TEXT("Item"));
}

void URH_CatalogSubsystem::IndexLootUuid(int32 LootId, const FRHAPI_Loot& Loot)
{
	bCatalogIdMapDirty |= LootUuidIndex.Set(LootId, Loot.GetLootUuidOrNull(), TEXT("Loot"));
}

void URH_CatalogSubsystem::IndexVendorUuid(int32 VendorId, const FRHAPI_Vendor& Vendor)
{
	bCatalogIdMapDirty |= VendorUuidIndex.Set(VendorId, Vendor.GetVendorUuidOrNull(), TEXT("Vendor"));
}

void URH_CatalogSubsystem::IndexXpTableUuid(int32 XpTableId, const FRHAPI_XpTable& XpTable)
{
	bCatalogIdMapDirty |= XpTableUuidIndex.Set(XpTableId, XpTable.GetXpUuidOrNull(), TEXT("XpTable"));
}

void URH_CatalogSubsystem::BroadcastCatalogIdMapUpdatedIfDirty()
{
	if (bCatalogIdMapDirty)
	{
		bCatalogIdMapDirty = false;
		OnCatalogIdMapUpdated.Broadcast();
	}
}

void URH_CatalogSubsystem::LogCatalogUuidGaps(const TCHAR* Context) const
{
	UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s] %s: entries without a UUID: items %d of %d, loot %d of %d, vendors %d of %d, xp tables %d of %d"), ANSI_TO_TCHAR(__FUNCTION__), Context,
		CatalogItems.Num() - ItemUuidIndex.Num(), CatalogItems.Num(),
		CatalogLootItems.Num() - LootUuidIndex.Num(), CatalogLootItems.Num(),
		CatalogVendors.Num() - VendorUuidIndex.Num(), CatalogVendors.Num(),
		XpTables.Num() - XpTableUuidIndex.Num(), XpTables.Num());
}

URH_CatalogItem* URH_CatalogSubsystem::GetCatalogItemByUuid(const FGuid& ItemUuid) const
{
	const TOptional<int32> ItemId = FindItemIdForUuid(ItemUuid);
	return ItemId.IsSet() ? GetCatalogItemByItemId(ItemId.GetValue()) : nullptr;
}

bool URH_CatalogSubsystem::GetItemByUuid(const FGuid& ItemUuid, FRHAPI_Item& Item) const
{
	if (const URH_CatalogItem* CatalogItem = GetCatalogItemByUuid(ItemUuid))
	{
		Item = CatalogItem->APIItem;
		return true;
	}
	return false;
}

const FRHAPI_Loot* URH_CatalogSubsystem::FindLootByUuid(const FGuid& LootUuid) const
{
	const TOptional<int32> LootId = FindLootIdForUuid(LootUuid);
	return LootId.IsSet() ? CatalogLootItems.Find(LootId.GetValue()) : nullptr;
}

bool URH_CatalogSubsystem::GetLootByUuid(const FGuid& LootUuid, FRHAPI_Loot& Loot) const
{
	if (const FRHAPI_Loot* Found = FindLootByUuid(LootUuid))
	{
		Loot = *Found;
		return true;
	}
	return false;
}

const FRHAPI_Vendor* URH_CatalogSubsystem::FindVendorByUuid(const FGuid& VendorUuid) const
{
	const TOptional<int32> VendorId = FindVendorIdForUuid(VendorUuid);
	return VendorId.IsSet() ? CatalogVendors.Find(VendorId.GetValue()) : nullptr;
}

bool URH_CatalogSubsystem::GetVendorByUuid(const FGuid& VendorUuid, FRHAPI_Vendor& Vendor) const
{
	if (const FRHAPI_Vendor* Found = FindVendorByUuid(VendorUuid))
	{
		Vendor = *Found;
		return true;
	}
	return false;
}

const FRHAPI_XpTable* URH_CatalogSubsystem::FindXpTableByUuid(const FGuid& XpTableUuid) const
{
	const TOptional<int32> XpTableId = FindXpTableIdForUuid(XpTableUuid);
	return XpTableId.IsSet() ? XpTables.Find(XpTableId.GetValue()) : nullptr;
}

bool URH_CatalogSubsystem::GetXpTableByUuid(const FGuid& XpTableUuid, FRHAPI_XpTable& XpTable) const
{
	if (const FRHAPI_XpTable* Found = FindXpTableByUuid(XpTableUuid))
	{
		XpTable = *Found;
		return true;
	}
	return false;
}

bool URH_CatalogSubsystem::GetItemIdForUuid(const FGuid& ItemUuid, int32& ItemId) const
{
	const TOptional<int32> Found = FindItemIdForUuid(ItemUuid);
	ItemId = Found.Get(0);
	return Found.IsSet();
}

bool URH_CatalogSubsystem::GetItemUuidForId(int32 ItemId, FGuid& ItemUuid) const
{
	const TOptional<FGuid> Found = FindItemUuidForId(ItemId);
	ItemUuid = Found.Get(FGuid());
	return Found.IsSet();
}

bool URH_CatalogSubsystem::GetLootIdForUuid(const FGuid& LootUuid, int32& LootId) const
{
	const TOptional<int32> Found = FindLootIdForUuid(LootUuid);
	LootId = Found.Get(0);
	return Found.IsSet();
}

bool URH_CatalogSubsystem::GetLootUuidForId(int32 LootId, FGuid& LootUuid) const
{
	const TOptional<FGuid> Found = FindLootUuidForId(LootId);
	LootUuid = Found.Get(FGuid());
	return Found.IsSet();
}

bool URH_CatalogSubsystem::GetVendorIdForUuid(const FGuid& VendorUuid, int32& VendorId) const
{
	const TOptional<int32> Found = FindVendorIdForUuid(VendorUuid);
	VendorId = Found.Get(0);
	return Found.IsSet();
}

bool URH_CatalogSubsystem::GetVendorUuidForId(int32 VendorId, FGuid& VendorUuid) const
{
	const TOptional<FGuid> Found = FindVendorUuidForId(VendorId);
	VendorUuid = Found.Get(FGuid());
	return Found.IsSet();
}

bool URH_CatalogSubsystem::GetXpTableIdForUuid(const FGuid& XpTableUuid, int32& XpTableId) const
{
	const TOptional<int32> Found = FindXpTableIdForUuid(XpTableUuid);
	XpTableId = Found.Get(0);
	return Found.IsSet();
}

bool URH_CatalogSubsystem::GetXpTableUuidForId(int32 XpTableId, FGuid& XpTableUuid) const
{
	const TOptional<FGuid> Found = FindXpTableUuidForId(XpTableId);
	XpTableUuid = Found.Get(FGuid());
	return Found.IsSet();
}

// Resolve FRH_ItemId / FRH_LootId (GUID + legacy integer) to either side
FGuid URH_CatalogSubsystem::ResolveItemUuid(const FRH_ItemId& ItemId) const
{
	const FGuid Uuid = ItemId;
	if (Uuid.IsValid())
	{
		return Uuid;
	}
	const int32 LegacyId = ItemId;
	return LegacyId != INDEX_NONE ? FindItemUuidForId(LegacyId).Get(FGuid()) : FGuid();
}

int32 URH_CatalogSubsystem::ResolveItemLegacyId(const FRH_ItemId& ItemId) const
{
	const int32 LegacyId = ItemId;
	if (LegacyId != INDEX_NONE)
	{
		return LegacyId;
	}
	const FGuid Uuid = ItemId;
	return Uuid.IsValid() ? FindItemIdForUuid(Uuid).Get(INDEX_NONE) : INDEX_NONE;
}

FRH_ItemId URH_CatalogSubsystem::MakeItemId(const FGuid& ItemUuid) const
{
	return FRH_ItemId(ItemUuid, ItemUuid.IsValid() ? FindItemIdForUuid(ItemUuid).Get(INDEX_NONE) : INDEX_NONE);
}

FRH_ItemId URH_CatalogSubsystem::MakeItemIdFromLegacyId(int32 LegacyItemId) const
{
	return FRH_ItemId(LegacyItemId != INDEX_NONE ? FindItemUuidForId(LegacyItemId).Get(FGuid()) : FGuid(), LegacyItemId);
}

FGuid URH_CatalogSubsystem::ResolveLootUuid(const FRH_LootId& LootId) const
{
	const FGuid Uuid = LootId;
	if (Uuid.IsValid())
	{
		return Uuid;
	}
	const int32 LegacyId = LootId;
	return LegacyId != INDEX_NONE ? FindLootUuidForId(LegacyId).Get(FGuid()) : FGuid();
}

int32 URH_CatalogSubsystem::ResolveLootLegacyId(const FRH_LootId& LootId) const
{
	const int32 LegacyId = LootId;
	if (LegacyId != INDEX_NONE)
	{
		return LegacyId;
	}
	const FGuid Uuid = LootId;
	return Uuid.IsValid() ? FindLootIdForUuid(Uuid).Get(INDEX_NONE) : INDEX_NONE;
}

FRH_LootId URH_CatalogSubsystem::MakeLootId(const FGuid& LootUuid) const
{
	return FRH_LootId(LootUuid, LootUuid.IsValid() ? FindLootIdForUuid(LootUuid).Get(INDEX_NONE) : INDEX_NONE);
}

FRH_LootId URH_CatalogSubsystem::MakeLootIdFromLegacyId(int32 LegacyLootId) const
{
	return FRH_LootId(LegacyLootId != INDEX_NONE ? FindLootUuidForId(LegacyLootId).Get(FGuid()) : FGuid(), LegacyLootId);
}

TArray<FRHAPI_PriceBreakPointCurrency> URH_CatalogBlueprintLibrary::GetUnitPrices(const TArray<FRHAPI_PriceBreakpoint>& PriceBreakpoints, const TArray<int32>& CurrencyIds, int32 Quantity)
{
	for (const auto& PriceBreakpoint : PriceBreakpoints)
	{
		if (PriceBreakpoint.GetQuantity() == Quantity)
		{
			if (const auto MultiCurrency = PriceBreakpoint.GetCurrenciesOrNull())
			{
				TArray<FRHAPI_PriceBreakPointCurrency> PriceBreakPointCurrencies;

				// copy the currenccy list, and make sure all currencies match by consuming them from the copy
				auto MultiCurrencyCopy = *MultiCurrency;
				for (const auto& CurrencyId : CurrencyIds)
				{
					// find and remove the currency from the list
					for (auto It = MultiCurrencyCopy.CreateIterator(); It; ++It)
					{
						if (It->GetPriceItemId() == CurrencyId)
						{
							FRHAPI_PriceBreakPointCurrency PriceBreakPointCurrency;
							PriceBreakPointCurrency.SetPriceItemId(It->GetPriceItemId());
							PriceBreakPointCurrency.SetPrice(It->GetPrice());

							PriceBreakPointCurrencies.Add(PriceBreakPointCurrency);

							It.RemoveCurrent();
							break;
						}
					}
				}

				// if all currencies were consumed, return the result
				if (MultiCurrencyCopy.Num() == 0)
				{
					return PriceBreakPointCurrencies;
				}
			}
			else if (CurrencyIds.Num() == 1)
			{
				// fall back to single currency and item configuration
				if (PriceBreakpoint.GetPriceItemId() == CurrencyIds[0] &&
					PriceBreakpoint.GetQuantity() == Quantity)
				{
					FRHAPI_PriceBreakPointCurrency PriceBreakPointCurrency;
					PriceBreakPointCurrency.SetPriceItemId(PriceBreakpoint.GetPriceItemId());
					PriceBreakPointCurrency.SetPrice(PriceBreakpoint.GetPrice());

					TArray<FRHAPI_PriceBreakPointCurrency> PriceBreakPointCurrencies = { PriceBreakPointCurrency };

					return PriceBreakPointCurrencies;
				}
			}
		}
	}

	return TArray<FRHAPI_PriceBreakPointCurrency>();
}

bool URH_CatalogBlueprintLibrary::IsCouponApplicableForItem(URH_CatalogItem* CouponItem, const FRHAPI_Loot& CatalogVendorItem)
{
	return IsCouponApplicableForLootId(CouponItem, CatalogVendorItem.GetLootId());
}

bool URH_CatalogBlueprintLibrary::IsCouponApplicableForLootId(URH_CatalogItem* CouponItem, int32 LootId)
{
	if (CouponItem != nullptr)
	{
		return CouponItem->GetCouponDiscountLoot().Contains(LootId);
	}

	return false;
}

int32 URH_CatalogBlueprintLibrary::GetCouponDiscountedPrice(URH_CatalogItem* CouponItem, int32 Price)
{
	if (CouponItem != nullptr)
	{
		return FMath::CeilToInt(Price * (1.f - CouponItem->GetCouponDiscountPercentage()));
	}

	return Price;
}

namespace
{
	// The entries of an xp table are keyed by level, written as text. A map hands them back in the order they were
	// received, which for the keys of a JSON object is text order ("1", "10", "11", "2", ...), so the thresholds are
	// put into level order before they are indexed or searched.
	TArray<int32> GetXpThresholdsInLevelOrder(const TMap<FString, int32>& XpEntries)
	{
		TArray<TPair<int32, int32>> Levels;
		Levels.Reserve(XpEntries.Num());
		for (const auto& XpEntry : XpEntries)
		{
			Levels.Emplace(FCString::Atoi(*XpEntry.Key), XpEntry.Value);
		}
		Levels.StableSort([](const TPair<int32, int32>& A, const TPair<int32, int32>& B) { return A.Key < B.Key; });

		TArray<int32> Thresholds;
		Thresholds.Reserve(Levels.Num());
		for (const auto& Level : Levels)
		{
			Thresholds.Add(Level.Value);
		}
		return Thresholds;
	}
}

int64 URH_CatalogBlueprintLibrary::GetXpAtLevel(const FRHAPI_XpTable& XpTable, int32 XpLevel)
{
	if (const auto& Entries = XpTable.GetXpEntriesOrNull())
	{
		const TArray<int32> Thresholds = GetXpThresholdsInLevelOrder(*Entries);
		if (Thresholds.IsValidIndex(XpLevel))
		{
			return Thresholds[XpLevel];
		}
	}
	return INDEX_NONE;
}

int32 URH_CatalogBlueprintLibrary::GetLevelAtXp(const FRHAPI_XpTable& XpTable, int64 XpPoints)
{
	if (const auto& Entries = XpTable.GetXpEntriesOrNull())
	{
		const TArray<int32> Thresholds = GetXpThresholdsInLevelOrder(*Entries);
		for (int32 CurrentIndex = 0; CurrentIndex < Thresholds.Num(); ++CurrentIndex)
		{
			if (Thresholds[CurrentIndex] > XpPoints)
			{
				return CurrentIndex;
			}
		}
	}

	return 0;
}

bool URH_CatalogBlueprintLibrary::GetVendorItemById(const FRHAPI_Vendor& Vendor, int32 LootId, FRHAPI_Loot& LootItem)
{
	if (const auto& LootItems = Vendor.GetLootOrNull())
	{
		for (const auto& VendorItemPair : (*LootItems))
		{
			if (LootId == VendorItemPair.Value.GetLootId())
			{
				LootItem = VendorItemPair.Value;
				return true;
			}
		}
	}

	return false;
}