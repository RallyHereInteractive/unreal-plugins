// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RHDTW_PlayerDirectory.h"
#include "RallyHereDebugToolModule.h"
#include "RallyHereDebugTool.h"
#include "imgui.h"

#include "RH_GameInstanceSubsystem.h"
#include "RH_IntegrationSettings.h"
#include "RH_PlayerDirectory.h"
#include "RH_PlayerInfoV2.h"
#include "RH_ImGuiUtilities.h"

#include "Engine/GameInstance.h"

static const ImVec4 RHDTW_PD_ErrorColor(1.0f, 0.4f, 0.4f, 1.0f);
static const ImVec4 RHDTW_PD_DimColor(0.6f, 0.6f, 0.6f, 1.0f);

FString RHDTW_FormatPlayerDataTime(const FDateTime& Time)
{
	if (Time.GetTicks() == 0)
	{
		return TEXT("never");
	}
	const double AgeSeconds = (FDateTime::UtcNow() - Time).GetTotalSeconds();
	return FString::Printf(TEXT("%s (%.0fs ago)"), *Time.ToString(TEXT("%H:%M:%S")), AgeSeconds);
}

FString RHDTW_FormatPlayerDataError(const FRH_PlayerDataState& State)
{
	if (State.LastErrorMessage.IsEmpty() && State.LastError.ResponseCode == 0)
	{
		return FString();
	}
	return FString::Printf(TEXT("HTTP %d %s"), State.LastError.ResponseCode, *State.LastErrorMessage);
}

FString RHDTW_FormatPlayerDataState(const FRH_PlayerDataState& State)
{
	FString Line = UEnum::GetDisplayValueAsText(State.Status).ToString();
	if (State.bHasValue)
	{
		Line += TEXT(", has value");
	}
	if (State.bRefreshing)
	{
		Line += TEXT(", refreshing");
	}
	if (State.bStale)
	{
		Line += TEXT(", STALE");
	}
	Line += TEXT(", updated ") + RHDTW_FormatPlayerDataTime(State.LastUpdated);
	const FString Error = RHDTW_FormatPlayerDataError(State);
	if (!Error.IsEmpty())
	{
		Line += TEXT(", error: ") + Error;
	}
	return Line;
}

URH_PlayerDirectory* RHDTW_GetPlayerDirectory(const FRH_DebugToolWindow& Window)
{
	if (UGameInstance* GameInstance = Window.GetGameInstance())
	{
		if (URH_GameInstanceSubsystem* GISS = GameInstance->GetSubsystem<URH_GameInstanceSubsystem>())
		{
			return GISS->GetPlayerDirectory();
		}
	}
	return nullptr;
}

URH_PlayerDirectory* RHDTW_GetPlayerDirectoryOrExplain(const FRH_DebugToolWindow& Window)
{
	if (!GetDefault<URH_IntegrationSettings>()->bPlayerDirectoryEnabled)
	{
		ImGui::Text("%s", "Player directory is disabled (bPlayerDirectoryEnabled=false).");
		return nullptr;
	}
	URH_PlayerDirectory* Directory = RHDTW_GetPlayerDirectory(Window);
	if (Directory == nullptr)
	{
		ImGui::Text("%s", "URH_PlayerDirectory not available (no game instance subsystem yet).");
	}
	return Directory;
}

FString RHDTW_GetPlayerLabel(const URH_PlayerInfoV2* Player, const FGuid& PlayerUuid)
{
	const FString ShortUuid = GetShortUuid(PlayerUuid);
	if (Player != nullptr)
	{
		const FString DisplayName = Player->GetDisplayName();
		if (!DisplayName.IsEmpty())
		{
			return FString::Printf(TEXT("%s [%s]"), *DisplayName, *ShortUuid);
		}
	}
	return FString::Printf(TEXT("[%s]"), *ShortUuid);
}

FRHDTW_PlayerDirectory::FRHDTW_PlayerDirectory()
	: Super()
	, SelectedKinds(static_cast<uint32>(ERH_PlayerDataKinds::Presence | ERH_PlayerDataKinds::LinkedPlatforms))
	, bForceRequest(false)
{
	DefaultPos = FVector2D(610, 20);
	DefaultSize = FVector2D(900, 600);
}

FRHDTW_PlayerDirectory::~FRHDTW_PlayerDirectory()
{
}

void FRHDTW_PlayerDirectory::Do()
{
	URH_PlayerDirectory* Directory = RHDTW_GetPlayerDirectoryOrExplain(*this);
	if (Directory == nullptr)
	{
		return;
	}

	ImGui::Text("Players: %d  Watches: %d", Directory->GetPlayers().Num(), Directory->GetWatches().Num());

	if (ImGui::CollapsingHeader("Request / Watch", ImGuiTreeNodeFlags_DefaultOpen))
	{
		DoActions(Directory);
	}
	if (ImGui::CollapsingHeader("Players", ImGuiTreeNodeFlags_DefaultOpen))
	{
		DoPlayers(Directory);
	}
	if (ImGui::CollapsingHeader("Watches"))
	{
		DoWatches(Directory);
	}
	if (ImGui::CollapsingHeader("Lookup"))
	{
		DoLookup(Directory);
	}
}

TArray<FGuid> FRHDTW_PlayerDirectory::GetTargetPlayers(URH_PlayerDirectory* Directory) const
{
	TArray<FGuid> Result;
	for (const auto& Pair : Directory->GetPlayers())
	{
		if (SelectedPlayers.Num() == 0 || SelectedPlayers.Contains(Pair.Key))
		{
			Result.Add(Pair.Key);
		}
	}
	return Result;
}

void FRHDTW_PlayerDirectory::DoActions(URH_PlayerDirectory* Directory)
{
	ImGui::Text("Kinds:");
	int32 KindIndex = 0;
	RH_PlayerData::ForEachKind(ERH_PlayerDataKinds::All, [this, &KindIndex](ERH_PlayerDataKinds Kind)
		{
			if (KindIndex++ % 6 != 0)
			{
				ImGui::SameLine();
			}
			ImGui::CheckboxFlags(TCHAR_TO_UTF8(*RH_PlayerData::KindsToString(Kind)), &SelectedKinds, static_cast<uint32>(Kind));
		});
	ImGui::Checkbox("Force (bForce)", &bForceRequest);

	const TArray<FGuid> Targets = GetTargetPlayers(Directory);
	const ERH_PlayerDataKinds Kinds = static_cast<ERH_PlayerDataKinds>(SelectedKinds) & ERH_PlayerDataKinds::All;

	ImGui::Text("Actions on [%d] %s players:", Targets.Num(), SelectedPlayers.Num() > 0 ? "selected" : "(all, none selected)");
	ImGui::BeginDisabled(Targets.Num() == 0 || Kinds == ERH_PlayerDataKinds::None);
	if (ImGui::Button("Request"))
	{
		FRH_PlayerRequestOptions Options;
		Options.bForce = bForceRequest;
		LastRequestResult = TEXT("Requesting ") + RH_PlayerData::KindsToString(Kinds) + TEXT("...");
		Directory->Request(Targets, Kinds, Options, FRH_OnPlayerRequestCompleteDelegate::CreateSP(SharedThis(this), &FRHDTW_PlayerDirectory::HandleRequestComplete));
	}
	ImGui::SameLine();
	if (ImGui::Button("Watch (debug tool owner)"))
	{
		FRH_PlayerRequestOptions Options;
		Options.bForce = bForceRequest;
		Directory->Watch(GetOwner(), Targets, Kinds, Options);
	}
	ImGui::SameLine();
	if (ImGui::Button("Unwatch"))
	{
		Directory->Unwatch(GetOwner(), Targets, Kinds);
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	if (ImGui::Button("Unwatch All (debug tool)"))
	{
		Directory->UnwatchAll(GetOwner());
	}

	if (!LastRequestResult.IsEmpty())
	{
		ImGui::TextWrapped("Last request: %s", TCHAR_TO_UTF8(*LastRequestResult));
	}

	ImGui::SetNextItemWidth(300.0f);
	ImGui::InputText("##AddPlayerUuid", &AddPlayerUuidInput);
	ImGui::SameLine();
	if (ImGui::Button("Add Handle By UUID"))
	{
		FGuid ParsedUuid;
		if (FGuid::Parse(AddPlayerUuidInput.TrimStartAndEnd(), ParsedUuid) && ParsedUuid.IsValid())
		{
			Directory->GetOrCreatePlayer(ParsedUuid);
			SelectedPlayers.Add(ParsedUuid);
		}
	}
}

void FRHDTW_PlayerDirectory::DoPlayers(URH_PlayerDirectory* Directory)
{
	if (ImGui::Button("Select All"))
	{
		for (const auto& Pair : Directory->GetPlayers())
		{
			SelectedPlayers.Add(Pair.Key);
		}
	}
	ImGui::SameLine();
	if (ImGui::Button("Select None"))
	{
		SelectedPlayers.Empty();
	}

	// drop selections of handles that are gone
	for (auto It = SelectedPlayers.CreateIterator(); It; ++It)
	{
		if (!Directory->GetPlayers().Contains(*It))
		{
			It.RemoveCurrent();
		}
	}

	for (const auto& Pair : Directory->GetPlayers())
	{
		URH_PlayerInfoV2* Player = Pair.Value;
		if (Player == nullptr)
		{
			continue;
		}

		const FString PlayerUuidString = Pair.Key.ToString(EGuidFormats::DigitsWithHyphensLower);
		ImGui::PushID(TCHAR_TO_UTF8(*PlayerUuidString));

		bool bSelected = SelectedPlayers.Contains(Pair.Key);
		if (ImGui::Checkbox("##Selected", &bSelected))
		{
			if (bSelected)
			{
				SelectedPlayers.Add(Pair.Key);
			}
			else
			{
				SelectedPlayers.Remove(Pair.Key);
			}
		}
		ImGui::SameLine();

		const FString Header = FString::Printf(TEXT("%s - %s%s###Player"),
			*RHDTW_GetPlayerLabel(Player, Pair.Key),
			*UEnum::GetDisplayValueAsText(Player->GetOnlineStatus()).ToString(),
			Player->GetPendingChanged() != ERH_PlayerDataKinds::None ? TEXT(" (change queued)") : TEXT(""));
		if (ImGui::TreeNodeEx(TCHAR_TO_UTF8(*Header), RH_DefaultTreeFlags))
		{
			DoPlayerDetails(Player);
			ImGui::TreePop();
		}

		ImGui::PopID();
	}
}

void FRHDTW_PlayerDirectory::DoPlayerDetails(URH_PlayerInfoV2* Player)
{
	ImGuiDisplayCopyableValue(TEXT("Player UUID"), Player->GetPlayerUuid());
	ImGuiDisplayCopyableValue(TEXT("Display Name"), Player->GetDisplayName());
	ImGui::Text("Logged-in platform: %s", TCHAR_TO_UTF8(*UEnum::GetValueAsString(Player->GetLoggedInPlatform())));
	ImGui::Text("Online status: %s", TCHAR_TO_UTF8(*UEnum::GetDisplayValueAsText(Player->GetOnlineStatus()).ToString()));
	ImGui::Text("Inventory subobject: %s  Notifications subobject: %s",
		Player->GetInventory() != nullptr ? "yes" : "no",
		Player->GetNotifications() != nullptr ? "yes" : "no");

	if (ImGui::BeginTable("KindStates", 8, RH_TableFlagsPropSizing))
	{
		ImGui::TableSetupColumn("Kind");
		ImGui::TableSetupColumn("Status");
		ImGui::TableSetupColumn("Value");
		ImGui::TableSetupColumn("Refreshing");
		ImGui::TableSetupColumn("Stale");
		ImGui::TableSetupColumn("Last Updated");
		ImGui::TableSetupColumn("Last Attempted");
		ImGui::TableSetupColumn("Error");
		ImGui::TableHeadersRow();

		RH_PlayerData::ForEachKind(ERH_PlayerDataKinds::All, [Player](ERH_PlayerDataKinds Kind)
			{
				const FRH_PlayerDataState& State = Player->GetState(Kind);
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::Text("%s", TCHAR_TO_UTF8(*RH_PlayerData::KindsToString(Kind)));
				ImGui::TableNextColumn();
				if (State.Status == ERH_PlayerDataStatus::Failed)
				{
					ImGui::TextColored(RHDTW_PD_ErrorColor, "%s", TCHAR_TO_UTF8(*UEnum::GetDisplayValueAsText(State.Status).ToString()));
				}
				else if (State.Status == ERH_PlayerDataStatus::Unknown)
				{
					ImGui::TextColored(RHDTW_PD_DimColor, "%s", TCHAR_TO_UTF8(*UEnum::GetDisplayValueAsText(State.Status).ToString()));
				}
				else
				{
					ImGui::Text("%s", TCHAR_TO_UTF8(*UEnum::GetDisplayValueAsText(State.Status).ToString()));
				}
				ImGui::TableNextColumn();
				ImGui::Text("%s", State.bHasValue ? "yes" : "-");
				ImGui::TableNextColumn();
				ImGui::Text("%s", State.bRefreshing ? "yes" : "-");
				ImGui::TableNextColumn();
				if (State.bStale)
				{
					ImGui::TextColored(RHDTW_PD_ErrorColor, "%s", "STALE");
				}
				else
				{
					ImGui::Text("%s", "-");
				}
				ImGui::TableNextColumn();
				ImGui::Text("%s", TCHAR_TO_UTF8(*RHDTW_FormatPlayerDataTime(State.LastUpdated)));
				ImGui::TableNextColumn();
				ImGui::Text("%s", TCHAR_TO_UTF8(*RHDTW_FormatPlayerDataTime(State.LastAttempted)));
				ImGui::TableNextColumn();
				const FString Error = RHDTW_FormatPlayerDataError(State);
				if (!Error.IsEmpty())
				{
					ImGui::TextColored(RHDTW_PD_ErrorColor, "%s", TCHAR_TO_UTF8(*Error));
				}
			});

		ImGui::EndTable();
	}

	if (ImGui::TreeNodeEx("Presence", RH_DefaultTreeFlags))
	{
		const FRH_PlayerPresenceData& PresenceData = Player->GetPresenceData();
		ImGui::Text("ETag: %s", TCHAR_TO_UTF8(*PresenceData.ETag));
		ImGuiDisplayModelData(PresenceData.Presence);
		ImGui::TreePop();
	}

	if (ImGui::TreeNodeEx("Linked Platforms", RH_DefaultTreeFlags))
	{
		const FRH_PlayerLinkedPlatformsData& LinkedData = Player->GetLinkedPlatformsData();
		if (ImGui::BeginTable("LinkedPlatforms", 3, RH_TableFlagsPropSizing))
		{
			ImGui::TableSetupColumn("Platform");
			ImGui::TableSetupColumn("Platform User Id");
			ImGui::TableSetupColumn("Display Name");
			ImGui::TableHeadersRow();

			for (const FRHAPI_PortalUserResponse& Portal : LinkedData.LinkedPlatforms.GetLinkedPortals())
			{
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::Text("%s", TCHAR_TO_UTF8(*UEnum::GetValueAsString(Portal.GetPlatform())));
				ImGui::TableNextColumn();
				ImGuiDisplayCopyableValue(TEXT("Platform User Id"), Portal.GetPortalUserId(), ECopyMode::Value);
				ImGui::TableNextColumn();
				ImGui::Text("%s", TCHAR_TO_UTF8(*Portal.GetDisplayName()));
			}
			ImGui::EndTable();
		}
		ImGui::TreePop();
	}
}

void FRHDTW_PlayerDirectory::DoWatches(URH_PlayerDirectory* Directory)
{
	const UObject* DebugToolOwner = GetOwner();

	if (ImGui::BeginTable("Watches", 4, RH_TableFlagsPropSizing))
	{
		ImGui::TableSetupColumn("Owner / Token");
		ImGui::TableSetupColumn("Player");
		ImGui::TableSetupColumn("Kinds");
		ImGui::TableSetupColumn("Options");
		ImGui::TableHeadersRow();

		for (const FRH_PlayerWatch& Watch : Directory->GetWatches())
		{
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			if (!Watch.bHasOwner)
			{
				ImGui::Text("token %llu", static_cast<unsigned long long>(Watch.Token.Id));
			}
			else if (Watch.IsOwnerGone())
			{
				ImGui::TextColored(RHDTW_PD_ErrorColor, "%s", "<owner gone, dropped at next poll>");
			}
			else
			{
				const UObject* WatchOwner = Watch.Owner.Get();
				const FString OwnerLabel = FString::Printf(TEXT("%s (%s)%s"), *WatchOwner->GetName(), *WatchOwner->GetClass()->GetName(), WatchOwner == DebugToolOwner ? TEXT(" [debug tool]") : TEXT(""));
				ImGui::Text("%s", TCHAR_TO_UTF8(*OwnerLabel));
			}
			ImGui::TableNextColumn();
			ImGui::Text("%s", TCHAR_TO_UTF8(*RHDTW_GetPlayerLabel(Directory->FindPlayer(Watch.PlayerUuid), Watch.PlayerUuid)));
			ImGui::TableNextColumn();
			ImGui::Text("%s", TCHAR_TO_UTF8(*RH_PlayerData::KindsToString(Watch.Kinds)));
			ImGui::TableNextColumn();
			ImGui::Text("%s%s", Watch.Options.bForce ? "force " : "", Watch.Options.AuthContext.IsValid() ? "own credentials" : "");
		}
		ImGui::EndTable();
	}
}

void FRHDTW_PlayerDirectory::DoLookup(URH_PlayerDirectory* Directory)
{
	ImGui::SetNextItemWidth(400.0f);
	ImGui::InputText("Display Names (comma separated)", &LookupNamesInput);
	if (ImGui::Button("Lookup"))
	{
		TArray<FString> Parts;
		LookupNamesInput.ParseIntoArray(Parts, TEXT(","), true);
		TArray<FString> Names;
		for (const FString& Part : Parts)
		{
			const FString Trimmed = Part.TrimStartAndEnd();
			if (!Trimmed.IsEmpty())
			{
				Names.Add(Trimmed);
			}
		}
		if (Names.Num() > 0)
		{
			LastLookupResult = TEXT("Looking up...");
			Directory->LookupPlayers(Names, TArray<FRH_PlayerPlatformId>(), FRH_OnPlayerLookupCompleteDelegate::CreateSP(SharedThis(this), &FRHDTW_PlayerDirectory::HandleLookupComplete));
		}
	}
	if (!LastLookupResult.IsEmpty())
	{
		ImGui::TextWrapped("%s", TCHAR_TO_UTF8(*LastLookupResult));
	}
}

void FRHDTW_PlayerDirectory::HandleRequestComplete(const FRH_PlayerRequestResult& Result)
{
	LastRequestResult = FString::Printf(TEXT("%s for %d players"), Result.bSuccess ? TEXT("succeeded") : TEXT("FAILED"), Result.Players.Num());
	for (const FRH_PlayerFetchResult& Failure : Result.Failures)
	{
		LastRequestResult += FString::Printf(TEXT("\n  [%s] %s: HTTP %d %s"), *GetShortUuid(Failure.PlayerUuid), *RH_PlayerData::KindsToString(Failure.GetKinds()), Failure.ErrorInfo.ResponseCode, *Failure.ErrorMessage);
	}
}

void FRHDTW_PlayerDirectory::HandleLookupComplete(const FRH_PlayerLookupResult& Result)
{
	LastLookupResult = FString::Printf(TEXT("Lookup %s, %d matches"), Result.bSuccess ? TEXT("succeeded") : TEXT("FAILED"), Result.Matches.Num());
	if (!Result.bSuccess)
	{
		LastLookupResult += FString::Printf(TEXT(" (HTTP %d)"), Result.ErrorInfo.ResponseCode);
	}
	for (const FRH_PlayerLookupMatch& Match : Result.Matches)
	{
		LastLookupResult += FString::Printf(TEXT("\n  %s -> %s"), Match.DisplayName.IsEmpty() ? *Match.PlatformId.UserId : *Match.DisplayName, *Match.PlayerUuid.ToString(EGuidFormats::DigitsWithHyphensLower));
		SelectedPlayers.Add(Match.PlayerUuid);
	}
}
