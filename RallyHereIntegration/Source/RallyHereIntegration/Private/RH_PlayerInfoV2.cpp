// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_PlayerInfoV2.h"
#include "RH_PlayerDirectory.h"
#include "RH_PlayerInventoryV2.h"
#include "RH_PlayerNotificationsV2.h"
#include "RH_PlayerSettingsV2.h"
#include "RH_PlayerMatchesV2.h"
#include "RH_PlayerReportsV2.h"
#include "RallyHereAPIAuthContext.h"
#include "Serialization/JsonWriter.h"

namespace
{
	/** The model as JSON, to compare generated models (they have no operator==) */
	template<typename ModelType>
	FString ModelToJsonString(const ModelType& Model)
	{
		FString Out;
		TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
		Model.WriteJson(Writer);
		Writer->Close();
		return Out;
	}

	template<typename ModelType>
	bool ModelsEqual(const ModelType& A, const ModelType& B)
	{
		return ModelToJsonString(A) == ModelToJsonString(B);
	}
}

void URH_PlayerInfoV2::InitializeForPlayer(const FGuid& InPlayerUuid)
{
	PlayerUuid = InPlayerUuid;
}

URH_PlayerDirectory* URH_PlayerInfoV2::GetDirectory() const
{
	return Cast<URH_PlayerDirectory>(GetOuter());
}

ERH_PlayerDataKinds URH_PlayerInfoV2::GetKindsSharingState(ERH_PlayerDataKinds Kind)
{
	const ERH_PlayerDataKinds First = RH_PlayerData::FirstKind(Kind);
	if (First == ERH_PlayerDataKinds::LinkedPlatforms || First == ERH_PlayerDataKinds::DisplayName)
	{
		return ERH_PlayerDataKinds::LinkedPlatforms | ERH_PlayerDataKinds::DisplayName;
	}
	return First;
}

const FRH_PlayerDataState& URH_PlayerInfoV2::GetState(ERH_PlayerDataKinds Kind) const
{
	const ERH_PlayerDataKinds First = RH_PlayerData::FirstKind(Kind);
	switch (First)
	{
	case ERH_PlayerDataKinds::Presence:
		return PresenceData.State;
	case ERH_PlayerDataKinds::LinkedPlatforms:
	case ERH_PlayerDataKinds::DisplayName:
		return LinkedPlatformsData.State;
	case ERH_PlayerDataKinds::Sessions:
		return SessionsData.State;
	case ERH_PlayerDataKinds::RecentlyPlayed:
		return RecentlyPlayedData.State;
	case ERH_PlayerDataKinds::Deserter:
		return DeserterData.State;
	case ERH_PlayerDataKinds::Rankings:
		return RankingsData.State;
	default:
		break;
	}

	if (const FRH_PlayerDataState* State = OtherStates.Find(static_cast<uint32>(First)))
	{
		return *State;
	}

	static const FRH_PlayerDataState UnknownState;
	return UnknownState;
}

FRH_PlayerDataState& URH_PlayerInfoV2::GetMutableState(ERH_PlayerDataKinds Kind)
{
	const ERH_PlayerDataKinds First = RH_PlayerData::FirstKind(Kind);
	switch (First)
	{
	case ERH_PlayerDataKinds::Presence:
		return PresenceData.State;
	case ERH_PlayerDataKinds::LinkedPlatforms:
	case ERH_PlayerDataKinds::DisplayName:
		return LinkedPlatformsData.State;
	case ERH_PlayerDataKinds::Sessions:
		return SessionsData.State;
	case ERH_PlayerDataKinds::RecentlyPlayed:
		return RecentlyPlayedData.State;
	case ERH_PlayerDataKinds::Deserter:
		return DeserterData.State;
	case ERH_PlayerDataKinds::Rankings:
		return RankingsData.State;
	default:
		break;
	}

	return OtherStates.FindOrAdd(static_cast<uint32>(First));
}

bool URH_PlayerInfoV2::HasData(ERH_PlayerDataKinds Kinds) const
{
	if ((Kinds & ERH_PlayerDataKinds::All) == ERH_PlayerDataKinds::None)
	{
		return false;
	}

	bool bAll = true;
	RH_PlayerData::ForEachKind(Kinds, [this, &bAll](ERH_PlayerDataKinds Kind)
	{
		bAll = bAll && GetState(Kind).bHasValue;
	});
	return bAll;
}

ERHAPI_OnlineStatus URH_PlayerInfoV2::GetOnlineStatus() const
{
	return PresenceData.Presence.GetStatus(ERHAPI_OnlineStatus::Offline);
}

TArray<FRH_PlayerPlatformId> URH_PlayerInfoV2::GetPlatformIds() const
{
	TArray<FRH_PlayerPlatformId> Out;
	for (const FRHAPI_PortalUserResponse& Portal : LinkedPlatformsData.LinkedPlatforms.GetLinkedPortals())
	{
		const FString* PortalUserId = Portal.GetPortalUserIdOrNull();
		if (PortalUserId != nullptr && !PortalUserId->IsEmpty())
		{
			Out.Add(FRH_PlayerPlatformId(*PortalUserId, Portal.Platform));
		}
	}
	return Out;
}

ERHAPI_Platform URH_PlayerInfoV2::GetLoggedInPlatform() const
{
	// our own player: the credentials know the platform
	if (const URH_PlayerDirectory* Directory = GetDirectory())
	{
		const FAuthContextPtr AuthContext = Directory->GetAuthContext();
		if (AuthContext.IsValid() && AuthContext->IsLoggedIn() && AuthContext->GetLoginResult().IsSet()
			&& AuthContext->GetLoginResult().GetValue().GetActivePlayerUuid() == PlayerUuid)
		{
			return AuthContext->GetLoginResult().GetValue().GetPlatform();
		}
	}

	// anyone else: presence reports the platform
	if (PresenceData.State.bHasValue)
	{
		ERHAPI_Platform Platform = ERHAPI_Platform::Anon;
		if (EnumFromString(PresenceData.Presence.Platform, Platform))
		{
			return Platform;
		}
	}

	return ERHAPI_Platform::Anon;
}

FString URH_PlayerInfoV2::GetDisplayName(ERHAPI_Platform PreferredPlatform) const
{
	if (LinkedPlatformsData.State.bHasValue)
	{
		if (PreferredPlatform == ERHAPI_Platform::Anon)
		{
			PreferredPlatform = GetLoggedInPlatform();
		}

		const TArray<FRHAPI_PortalUserResponse>& Portals = LinkedPlatformsData.LinkedPlatforms.GetLinkedPortals();
		const FString* FirstName = nullptr;
		for (const FRHAPI_PortalUserResponse& Portal : Portals)
		{
			const FString* Name = Portal.GetDisplayNameOrNull();
			if (Name == nullptr || Name->IsEmpty())
			{
				continue;
			}
			if (Portal.Platform == PreferredPlatform)
			{
				return *Name;
			}
			if (FirstName == nullptr)
			{
				FirstName = Name;
			}
		}
		if (FirstName != nullptr)
		{
			return *FirstName;
		}
	}

	// fail forward: presence carries a display name too
	if (PresenceData.State.bHasValue && !PresenceData.Presence.DisplayName.IsEmpty())
	{
		return PresenceData.Presence.DisplayName;
	}

	return FString();
}

void URH_PlayerInfoV2::BeginFetch(ERH_PlayerDataKinds Kinds)
{
	const FDateTime Now = FDateTime::UtcNow();
	RH_PlayerData::ForEachKind(Kinds, [this, &Now](ERH_PlayerDataKinds Kind)
	{
		FRH_PlayerDataState& State = GetMutableState(Kind);
		State.LastAttempted = Now;
		State.bRefreshing = true;
		if (State.Status == ERH_PlayerDataStatus::Unknown)
		{
			State.Status = ERH_PlayerDataStatus::Fetching;
			QueueChanged(GetKindsSharingState(Kind));
		}
	});
}

void URH_PlayerInfoV2::CompleteFetch(ERH_PlayerDataKinds Kinds, bool bSuccess, const FRH_ErrorInfo& ErrorInfo, const FString& ErrorMessage)
{
	const FDateTime Now = FDateTime::UtcNow();
	RH_PlayerData::ForEachKind(Kinds, [&](ERH_PlayerDataKinds Kind)
	{
		FRH_PlayerDataState& State = GetMutableState(Kind);
		const ERH_PlayerDataStatus OldStatus = State.Status;
		State.bRefreshing = false;
		if (bSuccess)
		{
			State.Status = ERH_PlayerDataStatus::Valid;
			State.bHasValue = true;
			State.bStale = false;
			State.LastUpdated = Now;
			State.LastError = FRH_ErrorInfo();
			State.LastErrorMessage.Reset();
		}
		else
		{
			// keep the last good value (fail forward)
			State.Status = ERH_PlayerDataStatus::Failed;
			State.LastError = ErrorInfo;
			State.LastErrorMessage = ErrorMessage;
		}

		if (State.Status != OldStatus)
		{
			QueueChanged(GetKindsSharingState(Kind));
		}
	});
}

URH_PlayerInventoryV2* URH_PlayerInfoV2::GetInventory() const
{
	return Inventory;
}

URH_PlayerNotificationsV2* URH_PlayerInfoV2::GetNotifications() const
{
	return Notifications;
}

URH_PlayerInventoryV2* URH_PlayerInfoV2::GetOrCreateInventory()
{
	if (Inventory == nullptr)
	{
		Inventory = NewObject<URH_PlayerInventoryV2>(this);
		Inventory->Initialize();
	}
	return Inventory;
}

URH_PlayerNotificationsV2* URH_PlayerInfoV2::GetOrCreateNotifications()
{
	if (Notifications == nullptr)
	{
		Notifications = NewObject<URH_PlayerNotificationsV2>(this);
	}
	return Notifications;
}

URH_PlayerSettingsV2* URH_PlayerInfoV2::GetSettings() const
{
	return Settings;
}

URH_PlayerSettingsV2* URH_PlayerInfoV2::GetOrCreateSettings()
{
	if (Settings == nullptr)
	{
		Settings = NewObject<URH_PlayerSettingsV2>(this);
	}
	return Settings;
}

URH_PlayerMatchesV2* URH_PlayerInfoV2::GetMatches() const
{
	return Matches;
}

URH_PlayerMatchesV2* URH_PlayerInfoV2::GetOrCreateMatches()
{
	if (Matches == nullptr)
	{
		Matches = NewObject<URH_PlayerMatchesV2>(this);
	}
	return Matches;
}

URH_PlayerReportsV2* URH_PlayerInfoV2::GetReports() const
{
	return Reports;
}

URH_PlayerReportsV2* URH_PlayerInfoV2::GetOrCreateReports()
{
	if (Reports == nullptr)
	{
		Reports = NewObject<URH_PlayerReportsV2>(this);
	}
	return Reports;
}

TArray<FGuid> URH_PlayerInfoV2::GetRecentlyPlayedPlayerUuids() const
{
	TArray<FGuid> Out;
	for (const FRHAPI_RecentlyPlayedPlayer& Played : RecentlyPlayedData.RecentlyPlayed.GetPlayers())
	{
		if (Played.PlayerUuid.IsValid())
		{
			Out.AddUnique(Played.PlayerUuid);
		}
	}
	return Out;
}

bool URH_PlayerInfoV2::FindDeserterStatus(const FString& DeserterId, FRHAPI_PlayerDeserterStatus& OutStatus) const
{
	for (const FRHAPI_PlayerDeserterStatus& Status : DeserterData.Deserter.DeserterStatuses)
	{
		if (Status.GetDeserterId() == DeserterId)
		{
			OutStatus = Status;
			return true;
		}
	}
	return false;
}

bool URH_PlayerInfoV2::IsDeserter() const
{
	for (const FRHAPI_PlayerDeserterStatus& Status : DeserterData.Deserter.DeserterStatuses)
	{
		if (Status.GetDeserterStatus())
		{
			return true;
		}
	}
	return false;
}

bool URH_PlayerInfoV2::FindRanking(const FString& RankId, FRHAPI_PlayerRankResponseV2& OutRanking) const
{
	for (const FRHAPI_PlayerRankResponseV2& Ranking : RankingsData.Rankings.PlayerRanks)
	{
		if (Ranking.GetRankId() == RankId)
		{
			OutRanking = Ranking;
			return true;
		}
	}
	return false;
}

void URH_PlayerInfoV2::MarkStale(ERH_PlayerDataKinds Kinds)
{
	// kinds cached per viewer keep a state per viewer as well
	if (Settings != nullptr && EnumHasAnyFlags(Kinds, ERH_PlayerDataKinds::Settings))
	{
		Settings->MarkAllViewsStale();
	}
	if (Reports != nullptr && EnumHasAnyFlags(Kinds, ERH_PlayerDataKinds::Reports))
	{
		Reports->MarkAllViewsStale();
	}

	RH_PlayerData::ForEachKind(Kinds, [this](ERH_PlayerDataKinds Kind)
	{
		FRH_PlayerDataState& State = GetMutableState(Kind);
		if (!State.bStale)
		{
			State.bStale = true;
			QueueChanged(GetKindsSharingState(Kind));
		}
	});
}

void URH_PlayerInfoV2::SetPresence(const FRHAPI_PlayerPresence& InPresence, const FString& InETag)
{
	const bool bChanged = !PresenceData.State.bHasValue || !ModelsEqual(PresenceData.Presence, InPresence);
	PresenceData.Presence = InPresence;
	PresenceData.ETag = InETag;
	if (bChanged)
	{
		QueueChanged(ERH_PlayerDataKinds::Presence);
	}
}

void URH_PlayerInfoV2::SetLinkedPlatforms(const FRHAPI_PlayerLinkedPortalsResponse& InLinkedPlatforms)
{
	const bool bChanged = !LinkedPlatformsData.State.bHasValue || !ModelsEqual(LinkedPlatformsData.LinkedPlatforms, InLinkedPlatforms);
	LinkedPlatformsData.LinkedPlatforms = InLinkedPlatforms;
	if (bChanged)
	{
		QueueChanged(ERH_PlayerDataKinds::LinkedPlatforms | ERH_PlayerDataKinds::DisplayName);
	}
}

void URH_PlayerInfoV2::SetSessions(const FRHAPI_PlayerSessions& InSessions, const FString& InETag)
{
	const bool bChanged = !SessionsData.State.bHasValue || !ModelsEqual(SessionsData.Sessions, InSessions);
	SessionsData.Sessions = InSessions;
	SessionsData.ETag = InETag;
	if (bChanged)
	{
		QueueChanged(ERH_PlayerDataKinds::Sessions);
	}
}

void URH_PlayerInfoV2::SetRecentlyPlayed(const FRHAPI_RecentlyPlayedWithResponse& InRecentlyPlayed, const FString& InETag)
{
	const bool bChanged = !RecentlyPlayedData.State.bHasValue || !ModelsEqual(RecentlyPlayedData.RecentlyPlayed, InRecentlyPlayed);
	RecentlyPlayedData.RecentlyPlayed = InRecentlyPlayed;
	RecentlyPlayedData.ETag = InETag;
	if (bChanged)
	{
		QueueChanged(ERH_PlayerDataKinds::RecentlyPlayed);
	}
}

void URH_PlayerInfoV2::SetDeserter(const FRHAPI_AllPlayerDeserterStatuses& InDeserter)
{
	const bool bChanged = !DeserterData.State.bHasValue || !ModelsEqual(DeserterData.Deserter, InDeserter);
	DeserterData.Deserter = InDeserter;
	if (bChanged)
	{
		QueueChanged(ERH_PlayerDataKinds::Deserter);
	}
}

void URH_PlayerInfoV2::SetRankings(const FRHAPI_PlayerRankRequestResponseV2& InRankings)
{
	const bool bChanged = !RankingsData.State.bHasValue || !ModelsEqual(RankingsData.Rankings, InRankings);
	RankingsData.Rankings = InRankings;
	if (bChanged)
	{
		QueueChanged(ERH_PlayerDataKinds::Rankings);
	}
}

void URH_PlayerInfoV2::QueueChanged(ERH_PlayerDataKinds Kinds)
{
	Kinds &= ERH_PlayerDataKinds::All;
	if (Kinds == ERH_PlayerDataKinds::None)
	{
		return;
	}

	const bool bWasQueued = PendingChanged != ERH_PlayerDataKinds::None;
	PendingChanged |= Kinds;
	if (!bWasQueued)
	{
		if (URH_PlayerDirectory* Directory = GetDirectory())
		{
			Directory->QueueChangeNotify(this);
		}
	}
}

void URH_PlayerInfoV2::FlushChanged()
{
	const ERH_PlayerDataKinds Kinds = PendingChanged;
	PendingChanged = ERH_PlayerDataKinds::None;
	if (Kinds == ERH_PlayerDataKinds::None)
	{
		return;
	}

	SCOPED_NAMED_EVENT(RallyHere_BroadcastPlayerDataChanged, FColor::Purple);
	OnDataChanged.Broadcast(this, Kinds);
	BLUEPRINT_OnDataChanged.Broadcast(this, RH_PlayerData::KindsToMask(Kinds));
	if (URH_PlayerDirectory* PlayerDirectory = GetDirectory())
	{
		PlayerDirectory->OnPlayerDataChanged.Broadcast(this, Kinds);
		PlayerDirectory->BLUEPRINT_OnPlayerDataChanged.Broadcast(this, RH_PlayerData::KindsToMask(Kinds));
	}
}
