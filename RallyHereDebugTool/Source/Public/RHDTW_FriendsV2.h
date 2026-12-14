// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "RH_DebugToolWindow.h"
#include "RH_SocialTypes.h"

class URH_FriendSubsystemV2;

/**
 * @brief "Friends V2": for each selected local player, the scope (and why), the contacts with their Rally Here and
 * platform relationships and blocks, the actions each contact allows, refreshes and a watch toggle.
 */
struct FRHDTW_FriendsV2 : public FRH_DebugToolWindow
{
	typedef FRH_DebugToolWindow Super;

	FRHDTW_FriendsV2();
	virtual ~FRHDTW_FriendsV2();

	virtual void Do() override;

protected:
	void DoFriendSubsystem(URH_FriendSubsystemV2* FriendSubsystem);
	void DoContacts(URH_FriendSubsystemV2* FriendSubsystem, const TArray<FRH_SocialContact>& Contacts, bool bAllowActions);
	void DoContactActions(URH_FriendSubsystemV2* FriendSubsystem, const FRH_SocialContact& Contact);

	void HandleActionComplete(const FRH_SocialActionResult& Result);

	/** Notes for Set Notes (empty clears them) */
	FString NotesInput;
	/** UUID typed to send a friend request to a player who is not a contact */
	FString AddFriendUuidInput;
	/** Show every contact, not filtered by scope */
	bool bShowUnscoped;
	/** Friend subsystems the debug tool watches (WatchContacts with the debug tool as owner) */
	TArray<TWeakObjectPtr<URH_FriendSubsystemV2>> WatchedByTool;
	/** Results of actions, newest last */
	TArray<FString> ActionResults;
};
