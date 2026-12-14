// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RHDTW_FriendsV2.h"
#include "RallyHereDebugToolModule.h"
#include "RallyHereDebugTool.h"
#include "imgui.h"

#include "RH_LocalPlayerSubsystem.h"
#include "RH_IntegrationSettings.h"
#include "RH_FriendSubsystemV2.h"
#include "RH_PlayerInfoV2.h"
#include "RH_ImGuiUtilities.h"

#include "Engine/LocalPlayer.h"

static const ImVec4 RHDTW_FV2_ErrorColor(1.0f, 0.4f, 0.4f, 1.0f);
static const int32 RHDTW_FV2_MaxActionResults = 30;

/** Why the scope is what it is */
static FString RHDTW_FV2_GetScopeReason(const URH_FriendSubsystemV2* FriendSubsystem)
{
	return FriendSubsystem->GetScopeReason();
}

static FString RHDTW_FV2_RallyHereText(const FRH_SocialContact& Contact)
{
	FString Text = UEnum::GetDisplayValueAsText(Contact.RallyHereRelationship).ToString();
	if (Contact.RallyHereRelationship != ERH_RallyHereRelationship::None)
	{
		Text += FString::Printf(TEXT(" (%s, modified %s)"), *UEnum::GetValueAsString(Contact.RallyHereFriendship.GetStatus()), *Contact.RallyHereFriendship.GetLastModifiedOn().ToString());
		if (!Contact.GetNotes().IsEmpty())
		{
			Text += TEXT("\nNotes: ") + Contact.GetNotes();
		}
	}
	return Text;
}

static FString RHDTW_FV2_PlatformText(const FRH_SocialContact& Contact)
{
	FString Text = UEnum::GetDisplayValueAsText(Contact.PlatformRelationship).ToString();
	if (Contact.PlatformRelationship != ERH_PlatformRelationship::None)
	{
		Text += FString::Printf(TEXT(" (%s%s)"), Contact.bPlatformOnline ? TEXT("online") : TEXT("offline"), Contact.bPlatformPlayingThisGame ? TEXT(", in game") : TEXT(""));
		if (!Contact.PlatformDisplayName.IsEmpty())
		{
			Text += TEXT("\nName: ") + Contact.PlatformDisplayName;
		}
		if (!Contact.PlatformStatus.IsEmpty())
		{
			Text += TEXT("\nStatus: ") + Contact.PlatformStatus;
		}
	}
	return Text;
}

FRHDTW_FriendsV2::FRHDTW_FriendsV2()
	: Super()
	, bShowUnscoped(false)
{
	DefaultPos = FVector2D(610, 20);
	DefaultSize = FVector2D(1000, 500);
}

FRHDTW_FriendsV2::~FRHDTW_FriendsV2()
{
}

void FRHDTW_FriendsV2::Do()
{
	if (!GetDefault<URH_IntegrationSettings>()->bFriendSubsystemV2Enabled)
	{
		ImGui::Text("%s", "Friends V2 is disabled (bFriendSubsystemV2Enabled=false).");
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

	ImGui::SetNextItemWidth(300.0f);
	ImGui::InputText("Notes (for Set Notes)", &NotesInput);
	ImGui::Checkbox("Show every contact (not filtered by scope; no actions)", &bShowUnscoped);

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
			URH_FriendSubsystemV2* FriendSubsystem = LPSS->GetFriendSubsystemV2();
			if (FriendSubsystem == nullptr)
			{
				ImGui::Text("%s", "URH_FriendSubsystemV2 not available for this local player.");
			}
			else
			{
				DoFriendSubsystem(FriendSubsystem);
			}
		}
		ImGui::PopID();
	}

	if (ActionResults.Num() > 0 && ImGui::CollapsingHeader("Action Results", ImGuiTreeNodeFlags_DefaultOpen))
	{
		if (ImGui::Button("Clear Results"))
		{
			ActionResults.Empty();
		}
		for (int32 Index = ActionResults.Num() - 1; Index >= 0; --Index)
		{
			ImGui::TextWrapped("%s", TCHAR_TO_UTF8(*ActionResults[Index]));
		}
	}
}

void FRHDTW_FriendsV2::DoFriendSubsystem(URH_FriendSubsystemV2* FriendSubsystem)
{
	ImGui::Text("Scope: %s  (why: %s)", TCHAR_TO_UTF8(*UEnum::GetValueAsString(FriendSubsystem->GetScope())), TCHAR_TO_UTF8(*RHDTW_FV2_GetScopeReason(FriendSubsystem)));
	ImGui::Text("Login platform: %s  Shows Rally Here: %s  Shows platform: %s",
		TCHAR_TO_UTF8(*UEnum::GetValueAsString(FriendSubsystem->GetLoginPlatform())),
		FriendSubsystem->ScopeAllowsRallyHere() ? "yes" : "no",
		FriendSubsystem->ScopeAllowsPlatform() ? "yes" : "no");
	ImGui::Text("Contacts: %d shown, %d total", FriendSubsystem->GetContacts().Num(), FriendSubsystem->GetAllContacts().Num());

	if (ImGui::Button("Refresh Scope"))
	{
		FriendSubsystem->RefreshScope();
	}
	ImGui::SameLine();
	if (ImGui::Button("Refresh Rally Here"))
	{
		FriendSubsystem->RefreshRallyHere(false);
	}
	ImGui::SameLine();
	if (ImGui::Button("Refresh Rally Here (force)"))
	{
		FriendSubsystem->RefreshRallyHere(true);
	}
	ImGui::SameLine();
	if (ImGui::Button("Refresh Platform"))
	{
		FriendSubsystem->RefreshPlatform();
	}

	// drop dead entries
	WatchedByTool.RemoveAll([](const TWeakObjectPtr<URH_FriendSubsystemV2>& Entry) { return !Entry.IsValid(); });

	bool bToolWatches = WatchedByTool.Contains(FriendSubsystem);
	if (ImGui::Checkbox("Watch contacts (debug tool owner)", &bToolWatches))
	{
		if (bToolWatches)
		{
			FriendSubsystem->WatchContacts(GetOwner());
			WatchedByTool.AddUnique(FriendSubsystem);
		}
		else
		{
			FriendSubsystem->UnwatchContacts(GetOwner());
			WatchedByTool.Remove(FriendSubsystem);
		}
	}
	ImGui::SameLine();
	ImGui::Text("Watched by anyone: %s", FriendSubsystem->IsWatched() ? "yes" : "no");

	ImGui::SetNextItemWidth(300.0f);
	ImGui::InputText("Player UUID", &AddFriendUuidInput);
	FGuid TypedUuid;
	const bool bTypedUuidValid = FGuid::Parse(AddFriendUuidInput.TrimStartAndEnd(), TypedUuid) && TypedUuid.IsValid();
	ImGui::BeginDisabled(!bTypedUuidValid);
	ImGui::SameLine();
	if (ImGui::Button("Add Friend##ByUuid"))
	{
		FriendSubsystem->AddFriend(FRH_SocialContactId(TypedUuid), FRH_OnSocialActionCompleteDelegate::CreateSP(SharedThis(this), &FRHDTW_FriendsV2::HandleActionComplete));
	}
	ImGui::SameLine();
	if (ImGui::Button("Block##ByUuid"))
	{
		FriendSubsystem->Block(FRH_SocialContactId(TypedUuid), FRH_OnSocialActionCompleteDelegate::CreateSP(SharedThis(this), &FRHDTW_FriendsV2::HandleActionComplete));
	}
	ImGui::EndDisabled();

	if (bShowUnscoped)
	{
		DoContacts(FriendSubsystem, FriendSubsystem->GetAllContacts(), false);
	}
	else
	{
		DoContacts(FriendSubsystem, FriendSubsystem->GetContacts(), true);
	}
}

void FRHDTW_FriendsV2::DoContacts(URH_FriendSubsystemV2* FriendSubsystem, const TArray<FRH_SocialContact>& Contacts, bool bAllowActions)
{
	if (!ImGui::BeginTable("ContactsV2", 7, RH_TableFlagsPropSizing))
	{
		return;
	}

	ImGui::TableSetupColumn("Name");
	ImGui::TableSetupColumn("Player");
	ImGui::TableSetupColumn("Platform Id");
	ImGui::TableSetupColumn("Rally Here");
	ImGui::TableSetupColumn("Platform");
	ImGui::TableSetupColumn("Blocked");
	ImGui::TableSetupColumn("Actions");
	ImGui::TableHeadersRow();

	// copy: an action can complete at once and rebuild the list
	const TArray<FRH_SocialContact> ContactsCopy = Contacts;
	int32 RowIndex = 0;
	for (const FRH_SocialContact& Contact : ContactsCopy)
	{
		ImGui::PushID(RowIndex++);
		ImGui::TableNextRow();

		ImGui::TableNextColumn();
		ImGui::Text("%s", TCHAR_TO_UTF8(*FriendSubsystem->GetContactDisplayName(Contact)));

		ImGui::TableNextColumn();
		if (Contact.Id.PlayerUuid.IsValid())
		{
			ImGuiDisplayShortenedCopyableUuid(Contact.Id.PlayerUuid);
			if (URH_PlayerInfoV2* Player = FriendSubsystem->GetContactPlayer(Contact))
			{
				ImGui::Text("%s", TCHAR_TO_UTF8(*UEnum::GetDisplayValueAsText(Player->GetOnlineStatus()).ToString()));
			}
		}
		else
		{
			ImGui::Text("%s", "-");
		}

		ImGui::TableNextColumn();
		if (Contact.Id.HasPlatformId())
		{
			ImGui::Text("%s", TCHAR_TO_UTF8(*UEnum::GetValueAsString(Contact.Id.Platform)));
			ImGuiDisplayCopyableValue(TEXT("Platform User Id"), Contact.Id.PlatformUserId, ECopyMode::Value);
		}
		else
		{
			ImGui::Text("%s", "-");
		}

		ImGui::TableNextColumn();
		ImGui::Text("%s", TCHAR_TO_UTF8(*RHDTW_FV2_RallyHereText(Contact)));

		ImGui::TableNextColumn();
		ImGui::Text("%s", TCHAR_TO_UTF8(*RHDTW_FV2_PlatformText(Contact)));

		ImGui::TableNextColumn();
		if (Contact.bBlocked)
		{
			ImGui::TextColored(RHDTW_FV2_ErrorColor, "%s%s%s", "BLOCKED", Contact.bRallyHereBlocked ? " RH" : "", Contact.bPlatformBlocked ? " Platform" : "");
		}
		else
		{
			ImGui::Text("%s", "-");
		}

		ImGui::TableNextColumn();
		if (bAllowActions)
		{
			DoContactActions(FriendSubsystem, Contact);
		}
		else
		{
			ImGui::Text("%s", TCHAR_TO_UTF8(*RH_Social::ActionsToString(FriendSubsystem->GetAvailableActions(Contact))));
		}

		ImGui::PopID();
	}

	ImGui::EndTable();
}

void FRHDTW_FriendsV2::DoContactActions(URH_FriendSubsystemV2* FriendSubsystem, const FRH_SocialContact& Contact)
{
	const ERH_SocialActions Actions = FriendSubsystem->GetAvailableActions(Contact);
	const FRH_SocialContactId& Id = Contact.Id;
	bool bFirst = true;

	auto ActionButton = [&bFirst, Actions](ERH_SocialActions Action, const char* Label) -> bool
		{
			if (!EnumHasAnyFlags(Actions, Action))
			{
				return false;
			}
			if (!bFirst)
			{
				ImGui::SameLine();
			}
			bFirst = false;
			return ImGui::SmallButton(Label);
		};

	if (ActionButton(ERH_SocialActions::AddFriend, "Add Friend"))
	{
		FriendSubsystem->AddFriend(Id, FRH_OnSocialActionCompleteDelegate::CreateSP(SharedThis(this), &FRHDTW_FriendsV2::HandleActionComplete));
	}
	if (ActionButton(ERH_SocialActions::AcceptRequest, "Accept"))
	{
		FriendSubsystem->AcceptRequest(Id, FRH_OnSocialActionCompleteDelegate::CreateSP(SharedThis(this), &FRHDTW_FriendsV2::HandleActionComplete));
	}
	if (ActionButton(ERH_SocialActions::RejectRequest, "Reject"))
	{
		FriendSubsystem->RejectRequest(Id, FRH_OnSocialActionCompleteDelegate::CreateSP(SharedThis(this), &FRHDTW_FriendsV2::HandleActionComplete));
	}
	if (ActionButton(ERH_SocialActions::CancelRequest, "Cancel"))
	{
		FriendSubsystem->CancelRequest(Id, FRH_OnSocialActionCompleteDelegate::CreateSP(SharedThis(this), &FRHDTW_FriendsV2::HandleActionComplete));
	}
	if (ActionButton(ERH_SocialActions::RemoveFriend, "Remove"))
	{
		FriendSubsystem->RemoveFriend(Id, FRH_OnSocialActionCompleteDelegate::CreateSP(SharedThis(this), &FRHDTW_FriendsV2::HandleActionComplete));
	}
	if (ActionButton(ERH_SocialActions::Block, "Block"))
	{
		FriendSubsystem->Block(Id, FRH_OnSocialActionCompleteDelegate::CreateSP(SharedThis(this), &FRHDTW_FriendsV2::HandleActionComplete));
	}
	if (ActionButton(ERH_SocialActions::Unblock, "Unblock"))
	{
		FriendSubsystem->Unblock(Id, FRH_OnSocialActionCompleteDelegate::CreateSP(SharedThis(this), &FRHDTW_FriendsV2::HandleActionComplete));
	}
	if (ActionButton(ERH_SocialActions::SetNotes, "Set Notes"))
	{
		FriendSubsystem->SetNotes(Id, NotesInput, FRH_OnSocialActionCompleteDelegate::CreateSP(SharedThis(this), &FRHDTW_FriendsV2::HandleActionComplete));
	}
	if (ActionButton(ERH_SocialActions::ViewPlatformProfile, "Profile"))
	{
		const bool bOpened = FriendSubsystem->ViewPlatformProfile(Id);
		ActionResults.Add(FString::Printf(TEXT("ViewPlatformProfile %s: %s"), *Id.ToString(), bOpened ? TEXT("opened") : TEXT("refused")));
	}
	if (EnumHasAnyFlags(Actions, ERH_SocialActions::InviteToParty))
	{
		if (!bFirst)
		{
			ImGui::SameLine();
		}
		bFirst = false;
		ImGui::Text("%s", "(party invite ok)");
	}
	if (bFirst)
	{
		ImGui::Text("%s", "-");
	}
}

void FRHDTW_FriendsV2::HandleActionComplete(const FRH_SocialActionResult& Result)
{
	FString Line = FString::Printf(TEXT("[%s] %s %s: %s"),
		*FDateTime::Now().ToString(TEXT("%H:%M:%S")),
		*RH_Social::ActionsToString(Result.GetAction()),
		*Result.ContactId.ToString(),
		Result.bSuccess ? TEXT("ok") : TEXT("FAILED"));
	if (!Result.bSuccess)
	{
		Line += FString::Printf(TEXT(" (HTTP %d) %s"), Result.ErrorInfo.ResponseCode, *Result.ErrorMessage);
	}
	ActionResults.Add(Line);
	if (ActionResults.Num() > RHDTW_FV2_MaxActionResults)
	{
		ActionResults.RemoveAt(0, ActionResults.Num() - RHDTW_FV2_MaxActionResults);
	}
}
