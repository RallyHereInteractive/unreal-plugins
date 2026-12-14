// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "RH_DebugToolWindow.h"

class URH_PlayerDirectory;
class URH_PlayerNotificationsV2;

/**
 * @brief "Notifications V2": for each selected local player, the URH_PlayerNotificationsV2 stream of its directory
 * handle: streaming or relaying V1, the cursor and the history with each notification's parsed route.
 */
struct FRHDTW_NotificationsV2 : public FRH_DebugToolWindow
{
	typedef FRH_DebugToolWindow Super;

	FRHDTW_NotificationsV2();
	virtual ~FRHDTW_NotificationsV2();

	virtual void Do() override;

protected:
	void DoLocalPlayer(URH_PlayerDirectory* Directory, URH_LocalPlayerSubsystem* LPSS);
	void DoHistory(URH_PlayerDirectory* Directory, URH_PlayerNotificationsV2* Notifications);

	/** Only show notifications whose API (route) contains this */
	FString ApiFilter;
};
