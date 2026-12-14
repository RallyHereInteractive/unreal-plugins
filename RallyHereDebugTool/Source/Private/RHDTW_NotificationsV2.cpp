// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RHDTW_NotificationsV2.h"
#include "RHDTW_PlayerDirectory.h"
#include "RallyHereDebugToolModule.h"
#include "RallyHereDebugTool.h"
#include "imgui.h"

#include "RH_LocalPlayerSubsystem.h"
#include "RH_PlayerDirectory.h"
#include "RH_PlayerInfoV2.h"
#include "RH_PlayerNotifications.h"
#include "RH_PlayerNotificationsV2.h"
#include "RH_ImGuiUtilities.h"

#include "Engine/LocalPlayer.h"

FRHDTW_NotificationsV2::FRHDTW_NotificationsV2()
	: Super()
{
	DefaultPos = FVector2D(610, 20);
	DefaultSize = FVector2D(1000, 500);
}

FRHDTW_NotificationsV2::~FRHDTW_NotificationsV2()
{
}

void FRHDTW_NotificationsV2::Do()
{
	URH_PlayerDirectory* Directory = RHDTW_GetPlayerDirectoryOrExplain(*this);
	if (Directory == nullptr)
	{
		return;
	}

	URallyHereDebugTool* pOwner = GetOwner();
	if (pOwner == nullptr)
	{
		return;
	}

	const TArray<ULocalPlayer*> LocalPlayers = pOwner->GetAllSelectedLocalPlayers();
	if (LocalPlayers.Num() == 0)
	{
		ImGui::Text("%s", "Please select a local player in Player Repository.");
		return;
	}

	ImGui::SetNextItemWidth(200.0f);
	ImGui::InputText("API filter", &ApiFilter);

	for (ULocalPlayer* LocalPlayer : LocalPlayers)
	{
		URH_LocalPlayerSubsystem* LPSS = LocalPlayer != nullptr ? LocalPlayer->GetSubsystem<URH_LocalPlayerSubsystem>() : nullptr;
		if (LPSS == nullptr)
		{
			continue;
		}

		ImGui::PushID(LPSS);
		const FString Header = FString::Printf(TEXT("Local player %d [%s]###LocalPlayer"), LocalPlayer->GetControllerId(), *GetShortUuid(LPSS->GetPlayerUuid()));
		if (ImGui::CollapsingHeader(TCHAR_TO_UTF8(*Header), ImGuiTreeNodeFlags_DefaultOpen))
		{
			DoLocalPlayer(Directory, LPSS);
		}
		ImGui::PopID();
	}
}

void FRHDTW_NotificationsV2::DoLocalPlayer(URH_PlayerDirectory* Directory, URH_LocalPlayerSubsystem* LPSS)
{
	const FGuid PlayerUuid = LPSS->GetPlayerUuid();
	if (!PlayerUuid.IsValid() || !LPSS->IsLoggedIn())
	{
		ImGui::Text("%s", "Not logged in.");
		return;
	}

	URH_PlayerInfoV2* Player = Directory->FindPlayer(PlayerUuid);
	URH_PlayerNotificationsV2* Notifications = Player != nullptr ? Player->GetNotifications() : nullptr;
	URH_PlayerNotifications* V1Notifications = LPSS->GetPlayerNotifications();
	const bool bIsStreaming = Notifications != nullptr && Notifications->IsStreaming();

	if (Notifications == nullptr)
	{
		ImGui::Text("%s", "No URH_PlayerNotificationsV2 for this player (streaming never started).");
	}
	else
	{
		ImGui::Text("Streaming: %s  Mode: %s  History: %d / %d",
			bIsStreaming ? "yes" : "no",
			Notifications->IsRelayingV1() ? "relaying V1 stream" : "own long poll",
			Notifications->GetHistory().Num(),
			Notifications->HistorySize);
		ImGui::Text("Uses this player's credentials: %s", Notifications->GetAuthContext() == LPSS->GetAuthContext() ? "yes" : "no");
		ImGuiDisplayCopyableValue(TEXT("Cursor"), Notifications->GetStreamingCursor());
	}
	ImGui::Text("V1 notifications: %s", V1Notifications == nullptr ? "none" : (V1Notifications->IsStreaming() ? "streaming" : "not streaming"));

	if (!bIsStreaming)
	{
		if (ImGui::Button("Start Streaming (own long poll)"))
		{
			Directory->StartNotificationStreaming(PlayerUuid, LPSS->GetAuthContext());
		}
		if (V1Notifications != nullptr && V1Notifications->IsStreaming())
		{
			ImGui::SameLine();
			if (ImGui::Button("Start Streaming (relay V1)"))
			{
				Directory->StartNotificationStreaming(PlayerUuid, LPSS->GetAuthContext(), V1Notifications);
			}
		}
	}
	else
	{
		if (ImGui::Button("Stop Streaming"))
		{
			Directory->StopNotificationStreaming(LPSS->GetAuthContext());
		}
	}

	if (Notifications != nullptr)
	{
		DoHistory(Directory, Notifications);
	}
}

void FRHDTW_NotificationsV2::DoHistory(URH_PlayerDirectory* Directory, URH_PlayerNotificationsV2* Notifications)
{
	if (!ImGui::BeginTable("NotificationsV2Table", 9, RH_TableFlagsPropSizing))
	{
		return;
	}

	ImGui::TableSetupColumn("Created");
	ImGui::TableSetupColumn("API");
	ImGui::TableSetupColumn("Version");
	ImGui::TableSetupColumn("Player");
	ImGui::TableSetupColumn("Resource");
	ImGui::TableSetupColumn("Resource Id");
	ImGui::TableSetupColumn("Kinds");
	ImGui::TableSetupColumn("Message");
	ImGui::TableSetupColumn("URL");
	ImGui::TableHeadersRow();

	const TArray<FRHAPI_Notification>& History = Notifications->GetHistory();
	for (int32 Index = History.Num() - 1; Index >= 0; --Index)
	{
		const FRHAPI_Notification& Notification = History[Index];
		const FRH_NotificationRoute Route = FRH_NotificationRoute::FromNotification(Notification);
		if (!ApiFilter.IsEmpty() && !Route.Api.Contains(ApiFilter))
		{
			continue;
		}

		ImGui::PushID(Index);
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGuiDisplayCopyableValue(TEXT("Created"), Notification.GetCreated(), ECopyMode::Value, true);
		ImGui::TableNextColumn();
		if (Route.IsValid())
		{
			ImGui::Text("%s", TCHAR_TO_UTF8(*Route.Api));
		}
		else
		{
			ImGui::Text("%s", "<unparsed>");
		}
		ImGui::TableNextColumn();
		ImGui::Text("%s", TCHAR_TO_UTF8(*Route.Version));
		ImGui::TableNextColumn();
		if (Route.PlayerUuid.IsValid())
		{
			ImGuiDisplayShortenedCopyableUuid(Route.PlayerUuid);
		}
		ImGui::TableNextColumn();
		ImGui::Text("%s", TCHAR_TO_UTF8(*Route.ResourceType));
		ImGui::TableNextColumn();
		if (!Route.ResourceId.IsEmpty())
		{
			ImGuiDisplayCopyableValue(TEXT("Resource Id"), Route.ResourceId, ECopyMode::Value, true);
		}
		ImGui::TableNextColumn();
		const ERH_PlayerDataKinds Kinds = Directory->GetKindsForRoute(Route);
		const FString KindsText = Kinds == ERH_PlayerDataKinds::None ? FString(TEXT("-")) : RH_PlayerData::KindsToString(Kinds);
		ImGui::Text("%s", TCHAR_TO_UTF8(*KindsText));
		ImGui::TableNextColumn();
		ImGuiDisplayCopyableValue(TEXT("Message"), Notification.GetMessage(), ECopyMode::Value, true);
		ImGui::TableNextColumn();
		ImGuiDisplayCopyableValue(TEXT("URL"), Notification.GetRhUrl(FString()), ECopyMode::Value, true);
		ImGui::PopID();
	}

	ImGui::EndTable();
}
