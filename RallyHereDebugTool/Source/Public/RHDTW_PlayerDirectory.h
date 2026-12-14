// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "RH_DebugToolWindow.h"
#include "RH_PlayerDataTypes.h"

class URH_PlayerDirectory;
class URH_PlayerInfoV2;

/** "never" for a zero time, else the time and its age in seconds */
FString RHDTW_FormatPlayerDataTime(const FDateTime& Time);
/** One line describing the last error of a kind (empty if none) */
FString RHDTW_FormatPlayerDataError(const FRH_PlayerDataState& State);
/** Status, value, refreshing, stale, last updated and error of a kind, on one line */
FString RHDTW_FormatPlayerDataState(const FRH_PlayerDataState& State);
/** The player directory of the debug tool's game instance, or null */
URH_PlayerDirectory* RHDTW_GetPlayerDirectory(const FRH_DebugToolWindow& Window);
/** Shows the "disabled" line if bPlayerDirectoryEnabled is false or the directory is missing; returns the directory */
URH_PlayerDirectory* RHDTW_GetPlayerDirectoryOrExplain(const FRH_DebugToolWindow& Window);
/** Short label for a handle: display name (if known) and short UUID */
FString RHDTW_GetPlayerLabel(const URH_PlayerInfoV2* Player, const FGuid& PlayerUuid);

/**
 * @brief "Player Directory": the handles of URH_PlayerDirectory with the state of each kind, requests, watches (with
 * the debug tool as owner) and lookups by display name.
 */
struct FRHDTW_PlayerDirectory : public FRH_DebugToolWindow
{
	typedef FRH_DebugToolWindow Super;

	FRHDTW_PlayerDirectory();
	virtual ~FRHDTW_PlayerDirectory();

	virtual void Do() override;

protected:
	void DoActions(URH_PlayerDirectory* Directory);
	void DoPlayers(URH_PlayerDirectory* Directory);
	void DoPlayerDetails(URH_PlayerInfoV2* Player);
	void DoWatches(URH_PlayerDirectory* Directory);
	void DoLookup(URH_PlayerDirectory* Directory);

	/** The selected players, or every player if none is selected */
	TArray<FGuid> GetTargetPlayers(URH_PlayerDirectory* Directory) const;

	void HandleRequestComplete(const FRH_PlayerRequestResult& Result);
	void HandleLookupComplete(const FRH_PlayerLookupResult& Result);

	/** Players ticked in the list */
	TSet<FGuid> SelectedPlayers;
	/** Kinds to request or watch (ERH_PlayerDataKinds bits) */
	uint32 SelectedKinds;
	/** Fetch even if fresh */
	bool bForceRequest;
	/** UUID typed to add a handle */
	FString AddPlayerUuidInput;
	/** Comma-separated display names to look up */
	FString LookupNamesInput;
	/** Outcome of the last request and lookup */
	FString LastRequestResult;
	FString LastLookupResult;
};
