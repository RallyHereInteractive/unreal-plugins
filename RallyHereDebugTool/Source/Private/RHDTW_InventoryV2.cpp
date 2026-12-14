// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RHDTW_InventoryV2.h"
#include "RHDTW_PlayerDirectory.h"
#include "RallyHereDebugToolModule.h"
#include "RallyHereDebugTool.h"
#include "imgui.h"

#include "RH_GameInstanceSubsystem.h"
#include "RH_LocalPlayerSubsystem.h"
#include "RH_CatalogSubsystem.h"
#include "RH_PlayerDirectory.h"
#include "RH_PlayerInfoV2.h"
#include "RH_ImGuiUtilities.h"

#include "Engine/GameInstance.h"
#include "Engine/LocalPlayer.h"

static const ImVec4 RHDTW_IV2_ErrorColor(1.0f, 0.4f, 0.4f, 1.0f);
static const int32 RHDTW_IV2_MaxOrderResults = 20;

/** The catalog's integer id and type of an item UUID, if the catalog knows it */
static FString RHDTW_IV2_GetItemCatalogText(URH_CatalogSubsystem* Catalog, const FGuid& ItemUuid)
{
	if (Catalog == nullptr)
	{
		return TEXT("no catalog");
	}
	const TOptional<int32> ItemId = Catalog->FindItemIdForUuid(ItemUuid);
	if (!ItemId.IsSet())
	{
		return TEXT("not in catalog");
	}
	FString Text = FString::Printf(TEXT("item %d"), ItemId.GetValue());
	if (const URH_CatalogItem* CatalogItem = Catalog->GetCatalogItemByUuid(ItemUuid))
	{
		Text += FString::Printf(TEXT(", %s"), *UEnum::GetDisplayValueAsText(CatalogItem->GetType()).ToString());
	}
	return Text;
}

static URH_CatalogSubsystem* RHDTW_IV2_GetCatalog(const FRH_DebugToolWindow& Window)
{
	if (UGameInstance* GameInstance = Window.GetGameInstance())
	{
		if (URH_GameInstanceSubsystem* GISS = GameInstance->GetSubsystem<URH_GameInstanceSubsystem>())
		{
			return GISS->GetCatalogSubsystem();
		}
	}
	return nullptr;
}

FRHDTW_InventoryV2::FRHDTW_InventoryV2()
	: Super()
	, bForceRequest(true)
	, OrderQuantity(1)
	, OrderFillType(ERHAPI_PlayerOrderEntryType::PurchaseLoot)
	, LastRequestId(0)
{
	DefaultPos = FVector2D(610, 20);
	DefaultSize = FVector2D(900, 600);
}

FRHDTW_InventoryV2::~FRHDTW_InventoryV2()
{
	UnbindInventory();
}

void FRHDTW_InventoryV2::BindInventory(URH_PlayerInventoryV2* Inventory)
{
	if (BoundInventory.Get() == Inventory)
	{
		return;
	}
	UnbindInventory();
	if (Inventory != nullptr)
	{
		BoundInventory = Inventory;
		OrderCompletedHandle = Inventory->OnOrderCompleted.AddSP(SharedThis(this), &FRHDTW_InventoryV2::HandleOrderCompleted);
	}
}

void FRHDTW_InventoryV2::UnbindInventory()
{
	if (URH_PlayerInventoryV2* Inventory = BoundInventory.Get())
	{
		Inventory->OnOrderCompleted.Remove(OrderCompletedHandle);
	}
	BoundInventory.Reset();
	OrderCompletedHandle.Reset();
}

void FRHDTW_InventoryV2::Do()
{
	URH_PlayerDirectory* Directory = RHDTW_GetPlayerDirectoryOrExplain(*this);
	if (Directory == nullptr)
	{
		UnbindInventory();
		return;
	}

	URH_PlayerInfoV2* Player = DoPlayerSelection(Directory);
	if (Player == nullptr)
	{
		UnbindInventory();
		ImGui::Text("%s", "No player selected (select a logged-in local player, pick a handle or enter a UUID).");
		DoOrderResults();
		return;
	}

	URH_PlayerInventoryV2* Inventory = Player->GetInventory();
	BindInventory(Inventory);
	DoInventory(Directory, Player, Inventory);
	DoOrderResults();
}

URH_PlayerInfoV2* FRHDTW_InventoryV2::DoPlayerSelection(URH_PlayerDirectory* Directory)
{
	// default to the first selected local player
	if (!SelectedPlayerUuid.IsValid())
	{
		if (URH_LocalPlayerSubsystem* LPSS = GetSelectedRH_LocalPlayerSubsystem())
		{
			SelectedPlayerUuid = LPSS->GetPlayerUuid();
		}
	}

	URH_PlayerInfoV2* Selected = SelectedPlayerUuid.IsValid() ? Directory->FindPlayer(SelectedPlayerUuid) : nullptr;

	const FString Preview = SelectedPlayerUuid.IsValid() ? RHDTW_GetPlayerLabel(Selected, SelectedPlayerUuid) : FString(TEXT("<none>"));
	ImGui::SetNextItemWidth(350.0f);
	if (ImGui::BeginCombo("Player", TCHAR_TO_UTF8(*Preview)))
	{
		for (const auto& Pair : Directory->GetPlayers())
		{
			const FString Label = RHDTW_GetPlayerLabel(Pair.Value, Pair.Key) + (Pair.Value != nullptr && Pair.Value->GetInventory() != nullptr ? TEXT(" (inventory)") : TEXT(""));
			if (ImGui::Selectable(TCHAR_TO_UTF8(*Label), Pair.Key == SelectedPlayerUuid))
			{
				SelectedPlayerUuid = Pair.Key;
			}
		}
		ImGui::EndCombo();
	}
	ImGui::SameLine();
	if (ImGui::Button("Local Player"))
	{
		if (URH_LocalPlayerSubsystem* LPSS = GetSelectedRH_LocalPlayerSubsystem())
		{
			SelectedPlayerUuid = LPSS->GetPlayerUuid();
		}
	}

	ImGui::SetNextItemWidth(300.0f);
	ImGui::InputText("##PlayerUuid", &PlayerUuidInput);
	ImGui::SameLine();
	if (ImGui::Button("Use UUID"))
	{
		FGuid ParsedUuid;
		if (FGuid::Parse(PlayerUuidInput.TrimStartAndEnd(), ParsedUuid) && ParsedUuid.IsValid())
		{
			SelectedPlayerUuid = ParsedUuid;
		}
	}

	if (!SelectedPlayerUuid.IsValid())
	{
		return nullptr;
	}
	// the handle is made on first use, as any caller of the directory would
	return Directory->GetOrCreatePlayer(SelectedPlayerUuid);
}

void FRHDTW_InventoryV2::DoInventory(URH_PlayerDirectory* Directory, URH_PlayerInfoV2* Player, URH_PlayerInventoryV2* Inventory)
{
	ImGui::Separator();
	ImGuiDisplayCopyableValue(TEXT("Player UUID"), Player->GetPlayerUuid());
	ImGui::Text("Inventory state: %s", TCHAR_TO_UTF8(*RHDTW_FormatPlayerDataState(Player->GetState(ERH_PlayerDataKinds::Inventory))));
	if (Inventory != nullptr)
	{
		const TOptional<FDateTime> LastFullRead = Inventory->GetLastFullInventoryTime();
		const FString LastFullReadText = LastFullRead.IsSet() ? LastFullRead.GetValue().ToString() : FString(TEXT("none"));
		ImGui::Text("Last full read (server time): %s", TCHAR_TO_UTF8(*LastFullReadText));
	}
	else
	{
		ImGui::Text("%s", "No inventory subobject yet (request or watch Inventory).");
	}

	const TArray<FGuid> PlayerUuids = { Player->GetPlayerUuid() };

	ImGui::Checkbox("Force", &bForceRequest);
	ImGui::SameLine();
	if (ImGui::Button("Request Inventory"))
	{
		FRH_PlayerRequestOptions Options;
		Options.bForce = bForceRequest;
		Directory->RequestAsync(PlayerUuids, ERH_PlayerDataKinds::Inventory, Options);
	}

	const UObject* DebugToolOwner = GetOwner();
	bool bToolWatches = false;
	for (const FRH_PlayerWatch& Watch : Directory->GetWatches())
	{
		if (Watch.bHasOwner && Watch.Owner.Get() == DebugToolOwner && Watch.PlayerUuid == Player->GetPlayerUuid() && EnumHasAnyFlags(Watch.Kinds, ERH_PlayerDataKinds::Inventory))
		{
			bToolWatches = true;
			break;
		}
	}
	ImGui::SameLine();
	if (ImGui::Checkbox("Watch Inventory (debug tool owner)", &bToolWatches))
	{
		if (bToolWatches)
		{
			Directory->Watch(DebugToolOwner, PlayerUuids, ERH_PlayerDataKinds::Inventory);
		}
		else
		{
			Directory->Unwatch(DebugToolOwner, PlayerUuids, ERH_PlayerDataKinds::Inventory);
		}
	}

	DoOrders(Player, Inventory);

	if (Inventory != nullptr && ImGui::CollapsingHeader("Records", ImGuiTreeNodeFlags_DefaultOpen))
	{
		DoRecords(Inventory);
	}
}

void FRHDTW_InventoryV2::DoRecords(URH_PlayerInventoryV2* Inventory)
{
	URH_CatalogSubsystem* Catalog = RHDTW_IV2_GetCatalog(*this);
	const FDateTime Now = FDateTime::UtcNow();

	const TArray<FGuid> ItemUuids = Inventory->GetItemUuids();
	ImGui::Text("Items: %d (records of items the catalog has no UUID for are not listed)", ItemUuids.Num());

	for (const FGuid& ItemUuid : ItemUuids)
	{
		const FString ItemUuidString = ItemUuid.ToString(EGuidFormats::DigitsWithHyphensLower);
		ImGui::PushID(TCHAR_TO_UTF8(*ItemUuidString));

		const TArray<FRH_InventoryRecordData> Records = Inventory->GetRecords(ItemUuid);
		const FString Header = FString::Printf(TEXT("%s (%s) - count %d%s%s, %d records###Item"),
			*ItemUuidString,
			*RHDTW_IV2_GetItemCatalogText(Catalog, ItemUuid),
			Inventory->GetCount(ItemUuid),
			Inventory->IsOwnedPermanently(ItemUuid) ? TEXT(", owned") : TEXT(""),
			Inventory->IsRented(ItemUuid) ? TEXT(", rented") : TEXT(""),
			Records.Num());

		if (ImGui::TreeNodeEx(TCHAR_TO_UTF8(*Header), RH_DefaultTreeFlags))
		{
			ImGuiDisplayCopyableValue(TEXT("Item UUID"), ItemUuid);
			if (ImGui::BeginTable("Records", 6, RH_TableFlagsPropSizing))
			{
				ImGui::TableSetupColumn("Inventory Id");
				ImGui::TableSetupColumn("Count");
				ImGui::TableSetupColumn("Bucket");
				ImGui::TableSetupColumn("Type");
				ImGui::TableSetupColumn("Expires");
				ImGui::TableSetupColumn("Custom Data");
				ImGui::TableHeadersRow();

				for (const FRH_InventoryRecordData& RecordData : Records)
				{
					ImGui::PushID(TCHAR_TO_UTF8(*RecordData.GetInventoryId().ToString()));
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGuiDisplayShortenedCopyableUuid(RecordData.GetInventoryId());
					ImGui::TableNextColumn();
					ImGui::Text("%d", RecordData.GetCount());
					ImGui::TableNextColumn();
					ImGui::Text("%s", TCHAR_TO_UTF8(*UEnum::GetDisplayValueAsText(RecordData.GetBucket()).ToString()));
					ImGui::TableNextColumn();
					ImGui::Text("%s", TCHAR_TO_UTF8(*UEnum::GetDisplayValueAsText(RecordData.Record.GetType()).ToString()));
					ImGui::TableNextColumn();
					FDateTime Expires;
					if (RecordData.GetExpires(Expires))
					{
						if (RecordData.IsExpired(Now))
						{
							ImGui::TextColored(RHDTW_IV2_ErrorColor, "%s (expired)", TCHAR_TO_UTF8(*Expires.ToString()));
						}
						else
						{
							ImGui::Text("%s", TCHAR_TO_UTF8(*Expires.ToString()));
						}
					}
					else
					{
						ImGui::Text("%s", "never");
					}
					ImGui::TableNextColumn();
					ImGuiDisplayCustomData(RecordData.Record.GetCustomDataOrNull(), RecordData.GetInventoryId().ToString());
					ImGui::PopID();
				}
				ImGui::EndTable();
			}
			ImGui::TreePop();
		}

		ImGui::PopID();
	}
}

void FRHDTW_InventoryV2::DoOrders(URH_PlayerInfoV2* Player, URH_PlayerInventoryV2* Inventory)
{
	if (!ImGui::CollapsingHeader("Orders", ImGuiTreeNodeFlags_DefaultOpen))
	{
		return;
	}

	ImGui::Text("Orders waiting for results (any caller): %s", Inventory != nullptr && Inventory->HasPendingOrders() ? "yes" : "no");
	if (Inventory != nullptr)
	{
		for (const FString& PendingOrderId : Inventory->GetPendingOrderIds())
		{
			ImGui::BulletText("%s", TCHAR_TO_UTF8(*PendingOrderId));
		}
	}
	if (OwnOrdersInFlight.Num() > 0)
	{
		ImGui::Text("%s", "Sent from this window, not completed:");
		for (const auto& Pair : OwnOrdersInFlight)
		{
			ImGui::BulletText("#%d %s", Pair.Key, TCHAR_TO_UTF8(*Pair.Value));
		}
	}

	URH_CatalogSubsystem* Catalog = RHDTW_IV2_GetCatalog(*this);

	ImGui::SetNextItemWidth(300.0f);
	ImGui::InputText("Loot UUID", &LootUuidInput);
	FGuid LootUuid;
	const bool bLootUuidValid = FGuid::Parse(LootUuidInput.TrimStartAndEnd(), LootUuid) && LootUuid.IsValid();
	ImGui::SameLine();
	if (!bLootUuidValid)
	{
		ImGui::Text("%s", LootUuidInput.IsEmpty() ? "" : "(not a UUID)");
	}
	else if (Catalog == nullptr || Catalog->FindLootByUuid(LootUuid) == nullptr)
	{
		ImGui::TextColored(RHDTW_IV2_ErrorColor, "%s", "(loot not in catalog; the order will fail)");
	}
	else
	{
		int32 LootId = 0;
		Catalog->GetLootIdForUuid(LootUuid, LootId);
		ImGui::Text("(loot %d)", LootId);
	}

	ImGui::SetNextItemWidth(100.0f);
	if (ImGui::InputInt("Quantity", &OrderQuantity))
	{
		OrderQuantity = FMath::Max(1, OrderQuantity);
	}
	ImGui::SameLine();
	ImGui::SetNextItemWidth(200.0f);
	ImGuiDisplayEnumCombo(TEXT("Fill Type"), OrderFillType);
	ImGui::SameLine();
	ImGui::BeginDisabled(!bLootUuidValid);
	if (ImGui::Button("Create Order"))
	{
		FRH_InventoryOrderEntry Entry;
		Entry.FillType = OrderFillType;
		Entry.LootUuid = LootUuid;
		Entry.Quantity = OrderQuantity;

		const int32 RequestId = ++LastRequestId;
		OwnOrdersInFlight.Add(RequestId, FString::Printf(TEXT("loot %s x%d"), *LootUuid.ToString(EGuidFormats::DigitsWithHyphensLower), OrderQuantity));
		Player->GetOrCreateInventory()->CreateOrder({ Entry }, ERHAPI_Source::Client, false, FRH_OnInventoryOrderCompleteDelegate::CreateSP(SharedThis(this), &FRHDTW_InventoryV2::HandleOwnOrderComplete, RequestId));
	}
	ImGui::EndDisabled();

	ImGui::SetNextItemWidth(300.0f);
	ImGui::InputText("Promo Code", &PromoCodeInput);
	ImGui::SameLine();
	ImGui::BeginDisabled(PromoCodeInput.TrimStartAndEnd().IsEmpty());
	if (ImGui::Button("Redeem"))
	{
		const FString PromoCode = PromoCodeInput.TrimStartAndEnd();
		const int32 RequestId = ++LastRequestId;
		OwnOrdersInFlight.Add(RequestId, FString::Printf(TEXT("promo code %s"), *PromoCode));
		Player->GetOrCreateInventory()->RedeemPromoCode(PromoCode, FRH_OnInventoryOrderCompleteDelegate::CreateSP(SharedThis(this), &FRHDTW_InventoryV2::HandleOwnOrderComplete, RequestId));
	}
	ImGui::EndDisabled();
}

void FRHDTW_InventoryV2::DoOrderResults()
{
	if (OrderResults.Num() == 0 || !ImGui::CollapsingHeader("Completed Orders", ImGuiTreeNodeFlags_DefaultOpen))
	{
		return;
	}

	if (ImGui::Button("Clear"))
	{
		OrderResults.Empty();
		return;
	}

	if (ImGui::BeginTable("OrderResults", 7, RH_TableFlagsPropSizing))
	{
		ImGui::TableSetupColumn("Time");
		ImGui::TableSetupColumn("Source");
		ImGui::TableSetupColumn("Result");
		ImGui::TableSetupColumn("Order Id");
		ImGui::TableSetupColumn("Player");
		ImGui::TableSetupColumn("Request");
		ImGui::TableSetupColumn("Changed Items");
		ImGui::TableHeadersRow();

		for (int32 Index = OrderResults.Num() - 1; Index >= 0; --Index)
		{
			const FOrderResultEntry& Entry = OrderResults[Index];
			const FRH_InventoryOrderResult& Result = Entry.Result;
			ImGui::PushID(Index);
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::Text("%s", TCHAR_TO_UTF8(*Entry.Time.ToString(TEXT("%H:%M:%S"))));
			ImGui::TableNextColumn();
			ImGui::Text("%s", TCHAR_TO_UTF8(*Entry.Source));
			ImGui::TableNextColumn();
			if (Result.bSuccess)
			{
				ImGui::Text("%s", "ok");
			}
			else
			{
				ImGui::TextColored(RHDTW_IV2_ErrorColor, "FAILED (HTTP %d) %s", Result.ErrorInfo.ResponseCode, TCHAR_TO_UTF8(*Result.ErrorMessage));
			}
			ImGui::TableNextColumn();
			ImGuiDisplayCopyableValue(TEXT("Order Id"), Result.OrderId, ECopyMode::Value);
			ImGui::TableNextColumn();
			ImGui::Text("%s", TCHAR_TO_UTF8(*GetShortUuid(Result.PlayerUuid)));
			ImGui::TableNextColumn();
			FString RequestText = Result.PromoCode.IsEmpty() ? FString() : TEXT("promo ") + Result.PromoCode;
			for (const FGuid& LootUuid : Result.LootUuids)
			{
				RequestText += (RequestText.IsEmpty() ? TEXT("loot ") : TEXT(", loot ")) + GetShortUuid(LootUuid);
			}
			ImGui::Text("%s", TCHAR_TO_UTF8(*RequestText));
			ImGui::TableNextColumn();
			FString ChangedText;
			for (const FGuid& ItemUuid : Result.ChangedItemUuids)
			{
				ChangedText += (ChangedText.IsEmpty() ? TEXT("") : TEXT(", ")) + GetShortUuid(ItemUuid);
			}
			ImGui::Text("%s", TCHAR_TO_UTF8(*ChangedText));
			ImGui::PopID();
		}
		ImGui::EndTable();
	}
}

void FRHDTW_InventoryV2::HandleOrderCompleted(URH_PlayerInfoV2* Player, const FRH_InventoryOrderResult& Result)
{
	AddOrderResult(TEXT("OnOrderCompleted"), Result);
}

void FRHDTW_InventoryV2::HandleOwnOrderComplete(URH_PlayerInfoV2* Player, const FRH_InventoryOrderResult& Result, int32 RequestId)
{
	OwnOrdersInFlight.Remove(RequestId);
	AddOrderResult(FString::Printf(TEXT("this window #%d"), RequestId), Result);
}

void FRHDTW_InventoryV2::AddOrderResult(const FString& Source, const FRH_InventoryOrderResult& Result)
{
	FOrderResultEntry& Entry = OrderResults.AddDefaulted_GetRef();
	Entry.Time = FDateTime::Now();
	Entry.Source = Source;
	Entry.Result = Result;
	if (OrderResults.Num() > RHDTW_IV2_MaxOrderResults)
	{
		OrderResults.RemoveAt(0, OrderResults.Num() - RHDTW_IV2_MaxOrderResults);
	}
}
