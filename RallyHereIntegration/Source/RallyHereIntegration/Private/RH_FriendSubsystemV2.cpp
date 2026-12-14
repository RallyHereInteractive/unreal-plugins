// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_FriendSubsystemV2.h"
#include "RallyHereIntegrationModule.h"
#include "RH_IntegrationSettings.h"
#include "RH_GameInstanceSubsystem.h"
#include "RH_LocalPlayerSubsystem.h"
#include "RH_LocalPlayerLoginSubsystem.h"
#include "RH_PlayerDirectory.h"
#include "RH_PlayerInfoV2.h"
#include "RH_PlayerNotifications.h"
#include "RH_PlayerNotificationsV2.h"
#include "RH_PlayerInfoV2.h"
#include "Common/RH_Future.h"
#include "HAL/PlatformTime.h"
#include "OnlineSubsystem.h"
#include "OnlineSubsystemTypes.h"
#include "Interfaces/OnlineFriendsInterface.h"
#include "Interfaces/OnlineIdentityInterface.h"
#include "Interfaces/OnlinePresenceInterface.h"
#include "Interfaces/OnlineExternalUIInterface.h"

namespace
{
	/** Kinds the directory keeps current for watched Rally Here contacts */
	const ERH_PlayerDataKinds WatchedPlayerKinds = ERH_PlayerDataKinds::Presence | ERH_PlayerDataKinds::LinkedPlatforms | ERH_PlayerDataKinds::DisplayName;
	/** Kinds fetched once for every Rally Here contact (names and platform links) */
	const ERH_PlayerDataKinds ContactPlayerKinds = ERH_PlayerDataKinds::LinkedPlatforms | ERH_PlayerDataKinds::DisplayName;

	ERH_RallyHereRelationship ToRallyHereRelationship(ERHAPI_FriendshipStatus Status)
	{
		switch (Status)
		{
		case ERHAPI_FriendshipStatus::Friends:
			return ERH_RallyHereRelationship::Friend;
		case ERHAPI_FriendshipStatus::FriendRequestSent:
			return ERH_RallyHereRelationship::PendingOutgoing;
		case ERHAPI_FriendshipStatus::FriendRequestPending:
			return ERH_RallyHereRelationship::PendingIncoming;
		case ERHAPI_FriendshipStatus::FriendRequestDeclinedByOther:
			// the sender keeps seeing the request as pending; the model carries the real status
			return ERH_RallyHereRelationship::PendingOutgoing;
		default:
			return ERH_RallyHereRelationship::None;
		}
	}

	ERH_PlatformRelationship ToPlatformRelationship(EInviteStatus::Type Status)
	{
		switch (Status)
		{
		case EInviteStatus::Accepted:
			return ERH_PlatformRelationship::Friend;
		case EInviteStatus::PendingInbound:
			return ERH_PlatformRelationship::PendingIncoming;
		case EInviteStatus::PendingOutbound:
			return ERH_PlatformRelationship::PendingOutgoing;
		case EInviteStatus::Suggested:
			return ERH_PlatformRelationship::Suggested;
		default:
			return ERH_PlatformRelationship::None;
		}
	}

	void ApplyPlatformPresence(FRH_PlatformSocialEntry& Entry, const FOnlineUserPresence& Presence)
	{
		Entry.bOnline = Presence.bIsOnline;
		Entry.bPlayingThisGame = Presence.bIsPlayingThisGame;
		Entry.Status = Presence.Status.StatusStr;
	}

	/** Result of a failed API call */
	template<typename ResponsePtrType>
	FRH_SocialActionResult MakeCallFailure(ERH_SocialActions Action, const FRH_SocialContactId& Id, const ResponsePtrType& Response, const TCHAR* What)
	{
		if (!Response.IsValid())
		{
			return FRH_SocialActionResult::Make(Action, Id, false, FString::Printf(TEXT("%s request could not be sent"), What));
		}
		return FRH_SocialActionResult::Make(Action, Id, false,
			FString::Printf(TEXT("%s request failed with code %d"), What, static_cast<int32>(Response->GetHttpResponseCode())), FRH_ErrorInfo(*Response));
	}

	void CompleteAction(const FRH_OnSocialActionCompleteDelegate& OnComplete, const FRH_SocialActionResult& Result)
	{
		if (!Result.bSuccess)
		{
			UE_LOG(LogRallyHereIntegration, Log, TEXT("[URH_FriendSubsystemV2] %s for %s failed: %s"), *RH_Social::ActionsToString(Result.GetAction()), *Result.ContactId.ToString(), *Result.ErrorMessage);
		}
		OnComplete.ExecuteIfBound(Result);
	}
}

FString RH_Social::ActionsToString(ERH_SocialActions Actions)
{
	const UEnum* Enum = StaticEnum<ERH_SocialActions>();
	FString Out;
	uint32 Bits = static_cast<uint32>(Actions & ERH_SocialActions::All);
	while (Bits != 0)
	{
		const uint32 Lowest = Bits & (~Bits + 1);
		if (!Out.IsEmpty())
		{
			Out += TEXT("|");
		}
		Out += Enum != nullptr ? Enum->GetNameStringByValue(static_cast<int64>(Lowest)) : FString::Printf(TEXT("0x%x"), Lowest);
		Bits &= ~Lowest;
	}
	return Out.IsEmpty() ? FString(TEXT("None")) : Out;
}

// Lifecycle

void URH_FriendSubsystemV2::Initialize()
{
	Super::Initialize();

	CurrentScope = DefaultScope;

	if (URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem())
	{
		if (URH_LocalPlayerLoginSubsystem* LoginSubsystem = LPSS->GetLoginSubsystem())
		{
			CrossplayChangedHandle = LoginSubsystem->OnCrossplaySettingChanged.AddUObject(this, &URH_FriendSubsystemV2::HandleCrossplaySettingChanged);
		}
	}

	TickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &URH_FriendSubsystemV2::OnTick), FMath::Max(0.1f, TickIntervalSeconds));

	StartForCurrentUser();
	RefreshScope();
}

void URH_FriendSubsystemV2::Deinitialize()
{
	if (TickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(TickerHandle);
		TickerHandle.Reset();
	}
	if (DirtyTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(DirtyTickerHandle);
		DirtyTickerHandle.Reset();
	}

	StopForCurrentUser();

	if (URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem())
	{
		if (URH_LocalPlayerLoginSubsystem* LoginSubsystem = LPSS->GetLoginSubsystem())
		{
			LoginSubsystem->OnCrossplaySettingChanged.Remove(CrossplayChangedHandle);
		}
	}
	CrossplayChangedHandle.Reset();

	ClearState();
	Watchers.Reset();

	Super::Deinitialize();
}

void URH_FriendSubsystemV2::OnUserChanged()
{
	Super::OnUserChanged();

	StopForCurrentUser();
	ClearState();
	++UserGeneration;

	const URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
	if (LPSS == nullptr || !LPSS->IsLoggedIn())
	{
		// the privilege is asked again at the next login
		bCrossplayAnswered = false;
	}

	StartForCurrentUser();
	RefreshScope();
	MarkDirty();
}

void URH_FriendSubsystemV2::StartForCurrentUser()
{
	URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
	if (LPSS == nullptr || !LPSS->IsLoggedIn())
	{
		return;
	}

	LocalPlayerUuid = LPSS->GetPlayerUuid();

	// logs once if the directory is off
	GetPlayerDirectory();

	BindNotifications();
	BindPlatform();
	RefreshRallyHere(true);
	RefreshPlatform();
}

void URH_FriendSubsystemV2::StopForCurrentUser()
{
	UnbindNotifications();
	UnbindPlatform();

	if (URH_PlayerDirectory* PlayerDirectory = GetPlayerDirectory())
	{
		PlayerDirectory->UnwatchAll(this);
	}
	DirectoryWatchedPlayers.Reset();
	UnbindContactPlayers();
}

void URH_FriendSubsystemV2::ClearState()
{
	RallyHereFriends.Reset();
	RallyHereRelationshipETags.Reset();
	RallyHereBlocked.Reset();
	FriendsListETag.Reset();
	BlockedListETag.Reset();
	bFriendsListInFlight = false;
	bBlockedListInFlight = false;
	LastRallyHereRefreshTime = 0.0;

	PlatformEntries.Reset();
	PlatformEntriesPlatform = ERHAPI_Platform::Anon;
	LookedUpPlatformIds.Reset();
	LastPlatformRefreshTime = 0.0;

	AllContacts.Reset();
	VisibleContacts.Reset();
	LocalPlayerUuid.Invalidate();
}

bool URH_FriendSubsystemV2::OnTick(float DeltaTime)
{
	const double Now = FPlatformTime::Seconds();

	const int32 WatcherCountBefore = Watchers.Num();
	Watchers.RemoveAll([](const TWeakObjectPtr<const UObject>& Watcher) { return !Watcher.IsValid(); });
	if (WatcherCountBefore > 0 && Watchers.Num() == 0)
	{
		UpdateDirectoryWatch();
	}

	const URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
	if (LPSS == nullptr || !LPSS->IsLoggedIn())
	{
		return true;
	}

	// the V1 stream can appear after login (its player info is created on demand)
	if (!HasBoundNotifications())
	{
		BindNotifications();
	}

	const float RallyHereInterval = HasBoundNotifications() ? RallyHereFallbackPollIntervalSeconds : RallyHerePollIntervalSeconds;
	if (RallyHereInterval > 0.0f && Now - LastRallyHereRefreshTime >= RallyHereInterval)
	{
		RefreshRallyHere(false);
	}

	if (IsWatched() && PlatformRefreshIntervalSeconds > 0.0f && Now - LastPlatformRefreshTime >= PlatformRefreshIntervalSeconds)
	{
		RefreshPlatform();
	}

	return true;
}

// Helpers

FGuid URH_FriendSubsystemV2::GetLocalPlayerUuid() const
{
	const URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
	return (LPSS != nullptr && LPSS->IsLoggedIn()) ? LPSS->GetPlayerUuid() : FGuid();
}

URH_PlayerDirectory* URH_FriendSubsystemV2::GetPlayerDirectory() const
{
	const URH_GameInstanceSubsystem* GISS = GetGameInstanceSubsystem();
	URH_PlayerDirectory* PlayerDirectory = GISS != nullptr ? GISS->GetPlayerDirectory() : nullptr;
	if (PlayerDirectory == nullptr && !bLoggedNoDirectory && GISS != nullptr)
	{
		bLoggedNoDirectory = true;
		UE_LOG(LogRallyHereIntegration, Log, TEXT("[%s] The player directory (bPlayerDirectoryEnabled) is off: Friends V2 works on player UUIDs and platform ids without names, presence or platform links"), ANSI_TO_TCHAR(__FUNCTION__));
	}
	return PlayerDirectory;
}

IOnlineSubsystem* URH_FriendSubsystemV2::GetLoginOSS() const
{
	const URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
	const URH_LocalPlayerLoginSubsystem* LoginSubsystem = LPSS != nullptr ? LPSS->GetLoginSubsystem() : nullptr;
	return LoginSubsystem != nullptr ? LoginSubsystem->GetLoginOSS() : nullptr;
}

int32 URH_FriendSubsystemV2::GetOSSLocalUserNum() const
{
	const URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
	if (LPSS == nullptr)
	{
		return INDEX_NONE;
	}
#if RH_FROM_ENGINE_VERSION(5,0)
	const IOnlineSubsystem* OSS = GetLoginOSS();
	const IOnlineIdentityPtr Identity = OSS != nullptr ? OSS->GetIdentityInterface() : nullptr;
	if (Identity.IsValid())
	{
		return Identity->GetLocalUserNumFromPlatformUserId(LPSS->GetPlatformUserId());
	}
	return LPSS->GetPlatformUserId().GetInternalId();
#else
	return LPSS->GetPlatformUserId();
#endif
}

ERHAPI_Platform URH_FriendSubsystemV2::GetLoginPlatform() const
{
	const IOnlineSubsystem* OSS = GetLoginOSS();
	if (OSS == nullptr)
	{
		return ERHAPI_Platform::Anon;
	}
	return RH_GetPlatformFromOSSName(OSS->GetSubsystemName()).Get(ERHAPI_Platform::Anon);
}

FRH_OnSocialActionCompleteDelegate URH_FriendSubsystemV2::WrapDynamic(const FRH_OnSocialActionCompleteDynamicDelegate& OnComplete)
{
	if (!OnComplete.IsBound())
	{
		return FRH_OnSocialActionCompleteDelegate();
	}
	return FRH_OnSocialActionCompleteDelegate::CreateLambda([OnComplete](const FRH_SocialActionResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	});
}

// Scope

ERH_SocialScope URH_FriendSubsystemV2::ResolveScope() const
{
	const ERHAPI_Platform LoginPlatform = GetLoginPlatform();
	if (const ERH_SocialScope* Override = PlatformScopeOverrides.Find(LoginPlatform))
	{
		return *Override;
	}

	if (bPlatformOnlyWhenCrossplayDenied && bCrossplayAnswered)
	{
		const URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
		const URH_LocalPlayerLoginSubsystem* LoginSubsystem = LPSS != nullptr ? LPSS->GetLoginSubsystem() : nullptr;
		if (LoginSubsystem != nullptr && !LoginSubsystem->IsCrossplayEnabled())
		{
			return ERH_SocialScope::PlatformOnly;
		}
	}

	return DefaultScope;
}

FString URH_FriendSubsystemV2::GetScopeReason() const
{
	const ERHAPI_Platform LoginPlatform = GetLoginPlatform();
	if (const ERH_SocialScope* Override = PlatformScopeOverrides.Find(LoginPlatform))
	{
		return FString::Printf(TEXT("PlatformScopeOverrides[%s] = %s"), *UEnum::GetValueAsString(LoginPlatform), *UEnum::GetValueAsString(*Override));
	}
	if (!bPlatformOnlyWhenCrossplayDenied)
	{
		return FString::Printf(TEXT("DefaultScope = %s (bPlatformOnlyWhenCrossplayDenied is off)"), *UEnum::GetValueAsString(DefaultScope));
	}
	if (!bCrossplayAnswered)
	{
		return FString::Printf(TEXT("DefaultScope = %s (cross-play privilege not answered yet)"), *UEnum::GetValueAsString(DefaultScope));
	}
	const URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
	const URH_LocalPlayerLoginSubsystem* LoginSubsystem = LPSS != nullptr ? LPSS->GetLoginSubsystem() : nullptr;
	if (LoginSubsystem != nullptr && !LoginSubsystem->IsCrossplayEnabled())
	{
		return TEXT("PlatformOnly (login OSS denied cross-play)");
	}
	return FString::Printf(TEXT("DefaultScope = %s (cross-play allowed)"), *UEnum::GetValueAsString(DefaultScope));
}

void URH_FriendSubsystemV2::RefreshScope()
{
	const ERH_SocialScope NewScope = ResolveScope();
	if (NewScope == CurrentScope)
	{
		return;
	}

	const ERH_SocialScope OldScope = CurrentScope;
	CurrentScope = NewScope;
	UE_LOG(LogRallyHereIntegration, Log, TEXT("[%s] Social scope %s -> %s"), ANSI_TO_TCHAR(__FUNCTION__), *UEnum::GetValueAsString(OldScope), *UEnum::GetValueAsString(NewScope));

	if (NewScope == ERH_SocialScope::PlatformOnly && (!bUsePlatformFriends || GetLoginOSS() == nullptr || !GetLoginOSS()->GetFriendsInterface().IsValid()))
	{
		UE_LOG(LogRallyHereIntegration, Warning, TEXT("[%s] Scope is PlatformOnly but there is no platform friends source; only blocks will show"), ANSI_TO_TCHAR(__FUNCTION__));
	}

	// getters reflect the new scope at once; OnContactsChanged follows on the next tick
	RebuildContacts();
	OnScopeChanged.Broadcast(OldScope, NewScope);
	BLUEPRINT_OnScopeChanged.Broadcast(OldScope, NewScope);
	MarkDirty();
}

void URH_FriendSubsystemV2::HandleCrossplaySettingChanged()
{
	bCrossplayAnswered = true;
	RefreshScope();
}

// Contacts

const FRH_SocialContact* URH_FriendSubsystemV2::FindContactPtr(const FRH_SocialContactId& Id) const
{
	if (!Id.IsValid())
	{
		return nullptr;
	}
	return VisibleContacts.FindByPredicate([&Id](const FRH_SocialContact& Contact) { return Contact.Id.Matches(Id); });
}

bool URH_FriendSubsystemV2::FindContact(const FRH_SocialContactId& Id, FRH_SocialContact& OutContact) const
{
	if (const FRH_SocialContact* Found = FindContactPtr(Id))
	{
		OutContact = *Found;
		return true;
	}
	OutContact = FRH_SocialContact();
	return false;
}

bool URH_FriendSubsystemV2::IsPlayerBlocked(const FGuid& PlayerUuid) const
{
	if (!PlayerUuid.IsValid())
	{
		return false;
	}
	if (RallyHereBlocked.Contains(PlayerUuid))
	{
		return true;
	}
	for (const FRH_SocialContact& Contact : AllContacts)
	{
		if (Contact.Id.PlayerUuid == PlayerUuid && Contact.bBlocked)
		{
			return true;
		}
	}
	// a platform block of a player linked in the directory but not merged yet
	if (const URH_PlayerDirectory* PlayerDirectory = GetPlayerDirectory())
	{
		if (const URH_PlayerInfoV2* Player = PlayerDirectory->FindPlayer(PlayerUuid))
		{
			for (const FRH_PlayerPlatformId& PlatformId : Player->GetPlatformIds())
			{
				if (PlatformId.PlatformType == PlatformEntriesPlatform)
				{
					const FRH_PlatformSocialEntry* Entry = PlatformEntries.Find(PlatformId.UserId);
					if (Entry != nullptr && Entry->IsBlocked())
					{
						return true;
					}
				}
			}
		}
	}
	return false;
}

bool URH_FriendSubsystemV2::IsContactBlocked(const FRH_SocialContactId& Id) const
{
	if (Id.PlayerUuid.IsValid() && IsPlayerBlocked(Id.PlayerUuid))
	{
		return true;
	}
	if (Id.HasPlatformId() && Id.Platform == PlatformEntriesPlatform)
	{
		const FRH_PlatformSocialEntry* Entry = PlatformEntries.Find(Id.PlatformUserId);
		return Entry != nullptr && Entry->IsBlocked();
	}
	return false;
}

URH_PlayerInfoV2* URH_FriendSubsystemV2::GetContactPlayer(const FRH_SocialContact& Contact) const
{
	const URH_PlayerDirectory* PlayerDirectory = Contact.Id.PlayerUuid.IsValid() ? GetPlayerDirectory() : nullptr;
	return PlayerDirectory != nullptr ? PlayerDirectory->FindPlayer(Contact.Id.PlayerUuid) : nullptr;
}

FString URH_FriendSubsystemV2::GetContactDisplayName(const FRH_SocialContact& Contact) const
{
	if (const URH_PlayerInfoV2* Player = GetContactPlayer(Contact))
	{
		FString Name = Player->GetDisplayName(GetLoginPlatform());
		if (!Name.IsEmpty())
		{
			return Name;
		}
	}
	return Contact.PlatformDisplayName;
}

void URH_FriendSubsystemV2::MarkDirty()
{
	if (!DirtyTickerHandle.IsValid())
	{
		DirtyTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &URH_FriendSubsystemV2::OnDirtyTick), 0.0f);
	}
}

bool URH_FriendSubsystemV2::OnDirtyTick(float DeltaTime)
{
	DirtyTickerHandle.Reset();
	RebuildContacts();

	SCOPED_NAMED_EVENT(RallyHere_BroadcastSocialContactsChanged, FColor::Purple);
	OnContactsChanged.Broadcast(this);
	BLUEPRINT_OnContactsChanged.Broadcast(this);
	return false;
}

void URH_FriendSubsystemV2::RebuildContacts()
{
	const URH_PlayerDirectory* PlayerDirectory = GetPlayerDirectory();
	const FGuid SelfUuid = LocalPlayerUuid;
	const ERHAPI_Platform LoginPlatform = GetLoginPlatform();

	TArray<FRH_SocialContact> NewContacts;
	TMap<FGuid, int32> IndexByUuid;
	auto FindOrAddByUuid = [&NewContacts, &IndexByUuid](const FGuid& Uuid) -> int32
	{
		if (const int32* Existing = IndexByUuid.Find(Uuid))
		{
			return *Existing;
		}
		const int32 NewIndex = NewContacts.AddDefaulted();
		NewContacts[NewIndex].Id.PlayerUuid = Uuid;
		IndexByUuid.Add(Uuid, NewIndex);
		return NewIndex;
	};

	// Rally Here
	for (const TPair<FGuid, FRHAPI_FriendRelationship>& Pair : RallyHereFriends)
	{
		if (!Pair.Key.IsValid() || Pair.Key == SelfUuid)
		{
			continue;
		}
		const ERH_RallyHereRelationship Relationship = ToRallyHereRelationship(Pair.Value.GetStatus());
		if (Relationship == ERH_RallyHereRelationship::None)
		{
			continue;
		}
		FRH_SocialContact& Contact = NewContacts[FindOrAddByUuid(Pair.Key)];
		Contact.RallyHereRelationship = Relationship;
		Contact.RallyHereFriendship = Pair.Value;
	}
	for (const TPair<FGuid, FRHAPI_BlockedPlayer>& Pair : RallyHereBlocked)
	{
		if (!Pair.Key.IsValid() || Pair.Key == SelfUuid)
		{
			continue;
		}
		FRH_SocialContact& Contact = NewContacts[FindOrAddByUuid(Pair.Key)];
		Contact.bRallyHereBlocked = true;
		Contact.RallyHereBlock = Pair.Value;
	}

	// Platform, merged into the Rally Here contact of the linked player
	for (const TPair<FString, FRH_PlatformSocialEntry>& Pair : PlatformEntries)
	{
		const FRH_PlatformSocialEntry& Entry = Pair.Value;
		if (!Entry.IsUsed())
		{
			continue;
		}

		FGuid LinkedUuid;
		if (PlayerDirectory != nullptr)
		{
			if (const URH_PlayerInfoV2* Player = PlayerDirectory->FindPlayerByPlatformId(FRH_PlayerPlatformId(Entry.UserId, PlatformEntriesPlatform)))
			{
				LinkedUuid = Player->GetPlayerUuid();
			}
		}
		if (LinkedUuid.IsValid() && LinkedUuid == SelfUuid)
		{
			continue;
		}

		const int32 Index = LinkedUuid.IsValid() ? FindOrAddByUuid(LinkedUuid) : NewContacts.AddDefaulted();
		FRH_SocialContact& Contact = NewContacts[Index];
		Contact.Id.PlatformUserId = Entry.UserId;
		Contact.Id.Platform = PlatformEntriesPlatform;
		Contact.PlatformRelationship = Entry.Relationship;
		Contact.bPlatformBlocked = Entry.IsBlocked();
		Contact.PlatformDisplayName = Entry.DisplayName;
		Contact.bPlatformOnline = Entry.bOnline;
		Contact.bPlatformPlayingThisGame = Entry.bPlayingThisGame;
		Contact.PlatformStatus = Entry.Status;
	}

	for (FRH_SocialContact& Contact : NewContacts)
	{
		// Rally Here contacts with an account on the login platform get its id (for the platform profile)
		if (!Contact.Id.HasPlatformId() && Contact.Id.PlayerUuid.IsValid() && PlayerDirectory != nullptr && LoginPlatform != ERHAPI_Platform::Anon)
		{
			if (const URH_PlayerInfoV2* Player = PlayerDirectory->FindPlayer(Contact.Id.PlayerUuid))
			{
				for (const FRH_PlayerPlatformId& PlatformId : Player->GetPlatformIds())
				{
					if (PlatformId.PlatformType == LoginPlatform)
					{
						Contact.Id.PlatformUserId = PlatformId.UserId;
						Contact.Id.Platform = PlatformId.PlatformType;
						break;
					}
				}
			}
		}
		Contact.bBlocked = Contact.bRallyHereBlocked || Contact.bPlatformBlocked;
	}

	AllContacts = MoveTemp(NewContacts);

	VisibleContacts.Reset();
	for (const FRH_SocialContact& Contact : AllContacts)
	{
		FRH_SocialContact Filtered;
		if (FilterForScope(Contact, Filtered))
		{
			VisibleContacts.Add(MoveTemp(Filtered));
		}
	}

	BindContactPlayers();
	UpdateDirectoryWatch();
}

bool URH_FriendSubsystemV2::FilterForScope(const FRH_SocialContact& Contact, FRH_SocialContact& OutContact) const
{
	OutContact = Contact;
	if (!ScopeAllowsRallyHere())
	{
		OutContact.RallyHereRelationship = ERH_RallyHereRelationship::None;
		OutContact.RallyHereFriendship = FRHAPI_FriendRelationship();
	}
	if (!ScopeAllowsPlatform())
	{
		OutContact.PlatformRelationship = ERH_PlatformRelationship::None;
	}
	// blocks always apply, so blocked contacts stay in every scope
	return OutContact.HasAnyRelationship();
}

void URH_FriendSubsystemV2::BindContactPlayers()
{
	URH_PlayerDirectory* PlayerDirectory = GetPlayerDirectory();
	if (PlayerDirectory == nullptr)
	{
		return;
	}

	TArray<FGuid> NewPlayers;
	for (const FRH_SocialContact& Contact : AllContacts)
	{
		if (!Contact.Id.PlayerUuid.IsValid())
		{
			continue;
		}
		URH_PlayerInfoV2* Player = PlayerDirectory->GetOrCreatePlayer(Contact.Id.PlayerUuid);
		if (Player == nullptr || Player->OnDataChanged.IsBoundToObject(this))
		{
			continue;
		}
		Player->OnDataChanged.AddUObject(this, &URH_FriendSubsystemV2::OnPlayerDataChanged);
		BoundPlayers.Add(Player);
		NewPlayers.Add(Contact.Id.PlayerUuid);
	}

	if (NewPlayers.Num() > 0)
	{
		// names and platform links (served from the cache if held); OnDataChanged rebuilds when they arrive
		FRH_PlayerRequestOptions Options;
		Options.AuthContext = GetAuthContext();
		PlayerDirectory->RequestAsync(NewPlayers, ContactPlayerKinds, Options);
	}
}

void URH_FriendSubsystemV2::UnbindContactPlayers()
{
	for (const TWeakObjectPtr<URH_PlayerInfoV2>& Bound : BoundPlayers)
	{
		if (URH_PlayerInfoV2* Player = Bound.Get())
		{
			Player->OnDataChanged.RemoveAll(this);
		}
	}
	BoundPlayers.Reset();
}

void URH_FriendSubsystemV2::OnPlayerDataChanged(URH_PlayerInfoV2* Player, ERH_PlayerDataKinds Kinds)
{
	MarkDirty();
}

void URH_FriendSubsystemV2::UpdateDirectoryWatch()
{
	URH_PlayerDirectory* PlayerDirectory = GetPlayerDirectory();
	if (PlayerDirectory == nullptr)
	{
		DirectoryWatchedPlayers.Reset();
		return;
	}

	TSet<FGuid> Wanted;
	if (IsWatched())
	{
		for (const FRH_SocialContact& Contact : VisibleContacts)
		{
			if (Contact.Id.PlayerUuid.IsValid())
			{
				Wanted.Add(Contact.Id.PlayerUuid);
			}
		}
	}

	TArray<FGuid> ToRemove;
	for (const FGuid& Uuid : DirectoryWatchedPlayers)
	{
		if (!Wanted.Contains(Uuid))
		{
			ToRemove.Add(Uuid);
		}
	}
	TArray<FGuid> ToAdd;
	for (const FGuid& Uuid : Wanted)
	{
		if (!DirectoryWatchedPlayers.Contains(Uuid))
		{
			ToAdd.Add(Uuid);
		}
	}

	// an empty list would mean every player, so only call with players
	if (ToRemove.Num() > 0)
	{
		PlayerDirectory->Unwatch(this, ToRemove, WatchedPlayerKinds);
	}
	if (ToAdd.Num() > 0)
	{
		FRH_PlayerRequestOptions Options;
		Options.AuthContext = GetAuthContext();
		PlayerDirectory->Watch(this, ToAdd, WatchedPlayerKinds, Options);
	}
	DirectoryWatchedPlayers = MoveTemp(Wanted);
}

// Watches

void URH_FriendSubsystemV2::WatchContacts(const UObject* Owner)
{
	if (Owner == nullptr)
	{
		return;
	}

	const bool bWasWatched = IsWatched();
	Watchers.AddUnique(TWeakObjectPtr<const UObject>(Owner));
	if (bWasWatched)
	{
		return;
	}

	UpdateDirectoryWatch();
	if (LastPlatformRefreshTime <= 0.0 || FPlatformTime::Seconds() - LastPlatformRefreshTime >= PlatformRefreshIntervalSeconds)
	{
		RefreshPlatform();
	}
}

void URH_FriendSubsystemV2::UnwatchContacts(const UObject* Owner)
{
	Watchers.RemoveAll([Owner](const TWeakObjectPtr<const UObject>& Watcher) { return !Watcher.IsValid() || Watcher.Get() == Owner; });
	if (!IsWatched())
	{
		UpdateDirectoryWatch();
	}
}

bool URH_FriendSubsystemV2::IsWatched() const
{
	for (const TWeakObjectPtr<const UObject>& Watcher : Watchers)
	{
		if (Watcher.IsValid())
		{
			return true;
		}
	}
	return false;
}

// Rally Here

void URH_FriendSubsystemV2::RefreshRallyHere(bool bForce)
{
	LastRallyHereRefreshTime = FPlatformTime::Seconds();
	FetchFriendsList(bForce);
	FetchBlockedList(bForce);
}

void URH_FriendSubsystemV2::FetchFriendsList(bool bForce)
{
	const FGuid SelfUuid = GetLocalPlayerUuid();
	const FAuthContextPtr AuthContext = GetAuthContext();
	if (!SelfUuid.IsValid() || !AuthContext.IsValid() || bFriendsListInFlight)
	{
		return;
	}

	GetFriendsListType::Request Request;
	Request.AuthContext = AuthContext;
	Request.PlayerUuid = SelfUuid;
	Request.Page.Emplace(0);
	Request.Limit.Emplace(ListPageLimit);
	if (!bForce)
	{
		FRH_ObjectVersionCheck::ApplyDefaultGetBehavior(Request, FriendsListETag);
	}

	bFriendsListInFlight = true;
	const int32 Generation = UserGeneration;
	RH::Then(RH::CallAPI<GetFriendsListType>(RH_APIs::GetFriendsAPI(), Request, GetDefault<URH_IntegrationSettings>()->FetchFriendListPriority), this,
		[this, Generation](RH::TAPIResponse<GetFriendsListType> Response)
		{
			OnFriendsListResponse(Response, Generation);
		});
}

void URH_FriendSubsystemV2::OnFriendsListResponse(const TSharedPtr<const GetFriendsListType::Response>& Response, int32 Generation)
{
	if (Generation != UserGeneration)
	{
		return;
	}
	bFriendsListInFlight = false;

	if (!Response.IsValid())
	{
		UE_LOG(LogRallyHereIntegration, Warning, TEXT("[%s] Friends list request could not be sent"), ANSI_TO_TCHAR(__FUNCTION__));
		return;
	}
	if (Response->GetHttpResponseCode() == EHttpResponseCodes::NotModified)
	{
		return;
	}
	const FRHAPI_FriendsList* Content = Response->IsSuccessful() ? Response->TryGetDefaultContentAsPointer() : nullptr;
	if (Content == nullptr)
	{
		UE_LOG(LogRallyHereIntegration, Warning, TEXT("[%s] Friends list request failed with code %d"), ANSI_TO_TCHAR(__FUNCTION__), static_cast<int32>(Response->GetHttpResponseCode()));
		return;
	}

	FriendsListETag = Response->TryGetDefaultHeaderAsOptional_ETag().Get(FString());

	TMap<FGuid, FRHAPI_FriendRelationship> NewFriends;
	for (const FRHAPI_FriendRelationship& Relationship : Content->Friends)
	{
		const FGuid& Other = Relationship.GetFriendsPlayerUuid();
		if (!Other.IsValid())
		{
			continue;
		}
		// a relationship that changed has a new ETag; read it again before the next write
		const FRHAPI_FriendRelationship* Old = RallyHereFriends.Find(Other);
		if (Old == nullptr || Old->GetStatus() != Relationship.GetStatus() || Old->GetLastModifiedOn() != Relationship.GetLastModifiedOn())
		{
			RallyHereRelationshipETags.Remove(Other);
		}
		NewFriends.Add(Other, Relationship);
	}
	for (const TPair<FGuid, FRHAPI_FriendRelationship>& Pair : RallyHereFriends)
	{
		if (!NewFriends.Contains(Pair.Key))
		{
			RallyHereRelationshipETags.Remove(Pair.Key);
		}
	}
	RallyHereFriends = MoveTemp(NewFriends);
	MarkDirty();
}

void URH_FriendSubsystemV2::FetchBlockedList(bool bForce)
{
	const FGuid SelfUuid = GetLocalPlayerUuid();
	const FAuthContextPtr AuthContext = GetAuthContext();
	if (!SelfUuid.IsValid() || !AuthContext.IsValid() || bBlockedListInFlight)
	{
		return;
	}

	GetBlockedListType::Request Request;
	Request.AuthContext = AuthContext;
	Request.PlayerUuid = SelfUuid;
	Request.Page.Emplace(0);
	Request.Limit.Emplace(ListPageLimit);
	if (!bForce)
	{
		FRH_ObjectVersionCheck::ApplyDefaultGetBehavior(Request, BlockedListETag);
	}

	bBlockedListInFlight = true;
	const int32 Generation = UserGeneration;
	RH::Then(RH::CallAPI<GetBlockedListType>(RH_APIs::GetFriendsAPI(), Request, GetDefault<URH_IntegrationSettings>()->FetchBlockedListPriority), this,
		[this, Generation](RH::TAPIResponse<GetBlockedListType> Response)
		{
			OnBlockedListResponse(Response, Generation);
		});
}

void URH_FriendSubsystemV2::OnBlockedListResponse(const TSharedPtr<const GetBlockedListType::Response>& Response, int32 Generation)
{
	if (Generation != UserGeneration)
	{
		return;
	}
	bBlockedListInFlight = false;

	if (!Response.IsValid())
	{
		UE_LOG(LogRallyHereIntegration, Warning, TEXT("[%s] Blocked list request could not be sent"), ANSI_TO_TCHAR(__FUNCTION__));
		return;
	}
	if (Response->GetHttpResponseCode() == EHttpResponseCodes::NotModified)
	{
		return;
	}
	const FRHAPI_BlockedList* Content = Response->IsSuccessful() ? Response->TryGetDefaultContentAsPointer() : nullptr;
	if (Content == nullptr)
	{
		UE_LOG(LogRallyHereIntegration, Warning, TEXT("[%s] Blocked list request failed with code %d"), ANSI_TO_TCHAR(__FUNCTION__), static_cast<int32>(Response->GetHttpResponseCode()));
		return;
	}

	BlockedListETag = Response->TryGetDefaultHeaderAsOptional_ETag().Get(FString());

	RallyHereBlocked.Reset();
	for (const FRHAPI_BlockedPlayer& Blocked : Content->Blocked)
	{
		if (Blocked.GetBlockedPlayerUuid().IsValid())
		{
			RallyHereBlocked.Add(Blocked.GetBlockedPlayerUuid(), Blocked);
		}
	}
	MarkDirty();
}

void URH_FriendSubsystemV2::StoreRelationship(const FRHAPI_FriendRelationship& Relationship, const TOptional<FString>& ETag)
{
	const FGuid& Other = Relationship.GetFriendsPlayerUuid();
	if (!Other.IsValid())
	{
		return;
	}

	if (Relationship.GetStatus() == ERHAPI_FriendshipStatus::None)
	{
		RallyHereFriends.Remove(Other);
		RallyHereRelationshipETags.Remove(Other);
	}
	else
	{
		RallyHereFriends.Add(Other, Relationship);
		if (ETag.IsSet() && !ETag.GetValue().IsEmpty())
		{
			RallyHereRelationshipETags.Add(Other, ETag.GetValue());
		}
		else
		{
			RallyHereRelationshipETags.Remove(Other);
		}
	}
	MarkDirty();
}

TFuture<TOptional<FString>> URH_FriendSubsystemV2::GetRelationshipETagAsync(const FGuid& OtherPlayerUuid)
{
	if (const FString* Cached = RallyHereRelationshipETags.Find(OtherPlayerUuid))
	{
		return MakeFulfilledPromise<TOptional<FString>>(TOptional<FString>(*Cached)).GetFuture();
	}

	GetFriendRelationshipType::Request Request;
	Request.AuthContext = GetAuthContext();
	Request.PlayerUuid = GetLocalPlayerUuid();
	Request.OtherPlayerUuid = OtherPlayerUuid;

	const int32 Generation = UserGeneration;
	return RH::Then(RH::CallAPI<GetFriendRelationshipType>(RH_APIs::GetFriendsAPI(), Request, GetDefault<URH_IntegrationSettings>()->FetchFriendPriority), this,
		[this, Generation](RH::TAPIResponse<GetFriendRelationshipType> Response) -> TOptional<FString>
		{
			// no relationship (404) or a failed read: the write goes without If-Match
			if (!Response.IsValid() || !Response->IsSuccessful())
			{
				return TOptional<FString>();
			}
			const TOptional<FString> ETag = Response->TryGetDefaultHeaderAsOptional_ETag();
			if (Generation == UserGeneration)
			{
				if (const FRHAPI_FriendRelationship* Content = Response->TryGetDefaultContentAsPointer())
				{
					StoreRelationship(*Content, ETag);
				}
			}
			return ETag;
		});
}

// Actions

FRH_SocialContactId URH_FriendSubsystemV2::ResolveId(const FRH_SocialContactId& Id) const
{
	FRH_SocialContactId Resolved = Id;
	if (!Resolved.PlayerUuid.IsValid() && Resolved.HasPlatformId())
	{
		if (const FRH_SocialContact* Found = FindContactPtr(Id))
		{
			Resolved.PlayerUuid = Found->Id.PlayerUuid;
		}
		if (!Resolved.PlayerUuid.IsValid())
		{
			if (const URH_PlayerDirectory* PlayerDirectory = GetPlayerDirectory())
			{
				if (const URH_PlayerInfoV2* Player = PlayerDirectory->FindPlayerByPlatformId(Resolved.GetPlatformId()))
				{
					Resolved.PlayerUuid = Player->GetPlayerUuid();
				}
			}
		}
	}
	return Resolved;
}

FRH_SocialContact URH_FriendSubsystemV2::MakeContactForId(const FRH_SocialContactId& Id) const
{
	if (const FRH_SocialContact* Found = FindContactPtr(Id))
	{
		FRH_SocialContact Contact = *Found;
		if (!Contact.Id.PlayerUuid.IsValid())
		{
			Contact.Id.PlayerUuid = Id.PlayerUuid;
		}
		return Contact;
	}

	// no relationship in scope; blocks still apply
	FRH_SocialContact Contact;
	Contact.Id = Id;
	Contact.bRallyHereBlocked = Id.PlayerUuid.IsValid() && RallyHereBlocked.Contains(Id.PlayerUuid);
	Contact.bBlocked = IsContactBlocked(Id);
	Contact.bPlatformBlocked = Contact.bBlocked && !Contact.bRallyHereBlocked;
	return Contact;
}

ERH_SocialActions URH_FriendSubsystemV2::GetAvailableActions(const FRH_SocialContact& Contact) const
{
	ERH_SocialActions Actions = ERH_SocialActions::None;

	const FGuid SelfUuid = GetLocalPlayerUuid();
	if (!SelfUuid.IsValid())
	{
		return Actions;
	}

	const bool bHasPlayer = Contact.Id.PlayerUuid.IsValid() && Contact.Id.PlayerUuid != SelfUuid;
	const bool bRallyHere = ScopeAllowsRallyHere();
	const bool bPlatform = ScopeAllowsPlatform();

	if (bHasPlayer && bRallyHere)
	{
		switch (Contact.RallyHereRelationship)
		{
		case ERH_RallyHereRelationship::None:
			if (!Contact.bBlocked)
			{
				Actions |= ERH_SocialActions::AddFriend;
			}
			break;
		case ERH_RallyHereRelationship::Friend:
			Actions |= ERH_SocialActions::RemoveFriend | ERH_SocialActions::SetNotes;
			break;
		case ERH_RallyHereRelationship::PendingIncoming:
			Actions |= ERH_SocialActions::RejectRequest | ERH_SocialActions::SetNotes;
			if (!Contact.bBlocked)
			{
				Actions |= ERH_SocialActions::AcceptRequest;
			}
			break;
		case ERH_RallyHereRelationship::PendingOutgoing:
			Actions |= ERH_SocialActions::CancelRequest | ERH_SocialActions::SetNotes;
			break;
		default:
			break;
		}
	}

	// blocking is a safety action: available in every scope
	if (bHasPlayer)
	{
		Actions |= Contact.bRallyHereBlocked ? ERH_SocialActions::Unblock : ERH_SocialActions::Block;
	}

	if (bHasPlayer && !Contact.bBlocked
		&& ((bRallyHere && Contact.RallyHereRelationship == ERH_RallyHereRelationship::Friend)
			|| (bPlatform && Contact.PlatformRelationship == ERH_PlatformRelationship::Friend)))
	{
		Actions |= ERH_SocialActions::InviteToParty;
	}

	if (bPlatform && Contact.Id.HasPlatformId() && Contact.Id.Platform != ERHAPI_Platform::Anon && Contact.Id.Platform == GetLoginPlatform())
	{
		const IOnlineSubsystem* OSS = GetLoginOSS();
		if (OSS != nullptr && RH_PlatformSupportsViewProfile(OSS->GetSubsystemName()))
		{
			Actions |= ERH_SocialActions::ViewPlatformProfile;
		}
	}

	return Actions;
}

bool URH_FriendSubsystemV2::CheckAction(ERH_SocialActions Action, const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete, FRH_SocialContactId& OutId) const
{
	OutId = ResolveId(Id);

	if (!GetLocalPlayerUuid().IsValid() || !GetAuthContext().IsValid())
	{
		CompleteAction(OnComplete, FRH_SocialActionResult::Make(Action, OutId, false, TEXT("The local player is not logged in")));
		return false;
	}

	const FRH_SocialContact Contact = MakeContactForId(OutId);
	// The API treats these as the same call, and callers (V1-style "add back", "remove" on a pending request) rely on it:
	// AddFriend on an incoming request accepts it; RemoveFriend on a pending request cancels or rejects it.
	ERH_SocialActions AcceptedActions = Action;
	if (Action == ERH_SocialActions::AddFriend)
	{
		AcceptedActions |= ERH_SocialActions::AcceptRequest;
	}
	else if (Action == ERH_SocialActions::RemoveFriend)
	{
		AcceptedActions |= ERH_SocialActions::CancelRequest | ERH_SocialActions::RejectRequest;
	}
	if (!EnumHasAnyFlags(GetAvailableActions(Contact), AcceptedActions))
	{
		const FString Reason = FString::Printf(TEXT("%s is not available (scope %s, Rally Here %s, platform %s, blocked %s%s)"),
			*RH_Social::ActionsToString(Action),
			*UEnum::GetValueAsString(CurrentScope),
			*UEnum::GetValueAsString(Contact.RallyHereRelationship),
			*UEnum::GetValueAsString(Contact.PlatformRelationship),
			Contact.bBlocked ? TEXT("yes") : TEXT("no"),
			OutId.PlayerUuid.IsValid() ? TEXT("") : TEXT(", no Rally Here player known"));
		CompleteAction(OnComplete, FRH_SocialActionResult::Make(Action, OutId, false, Reason));
		return false;
	}

	OutId = Contact.Id;
	return true;
}

void URH_FriendSubsystemV2::AddFriend(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete)
{
	FRH_SocialContactId Target;
	if (CheckAction(ERH_SocialActions::AddFriend, Id, OnComplete, Target))
	{
		SendAddFriend(ERH_SocialActions::AddFriend, Target, ETagRetryCount, OnComplete);
	}
}

void URH_FriendSubsystemV2::AcceptRequest(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete)
{
	FRH_SocialContactId Target;
	if (CheckAction(ERH_SocialActions::AcceptRequest, Id, OnComplete, Target))
	{
		SendAddFriend(ERH_SocialActions::AcceptRequest, Target, ETagRetryCount, OnComplete);
	}
}

void URH_FriendSubsystemV2::RejectRequest(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete)
{
	FRH_SocialContactId Target;
	if (CheckAction(ERH_SocialActions::RejectRequest, Id, OnComplete, Target))
	{
		SendDeleteFriend(ERH_SocialActions::RejectRequest, Target, ETagRetryCount, OnComplete);
	}
}

void URH_FriendSubsystemV2::CancelRequest(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete)
{
	FRH_SocialContactId Target;
	if (CheckAction(ERH_SocialActions::CancelRequest, Id, OnComplete, Target))
	{
		SendDeleteFriend(ERH_SocialActions::CancelRequest, Target, ETagRetryCount, OnComplete);
	}
}

void URH_FriendSubsystemV2::RemoveFriend(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete)
{
	FRH_SocialContactId Target;
	if (CheckAction(ERH_SocialActions::RemoveFriend, Id, OnComplete, Target))
	{
		SendDeleteFriend(ERH_SocialActions::RemoveFriend, Target, ETagRetryCount, OnComplete);
	}
}

void URH_FriendSubsystemV2::Block(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete)
{
	FRH_SocialContactId Target;
	if (CheckAction(ERH_SocialActions::Block, Id, OnComplete, Target))
	{
		SendBlock(Target, OnComplete);
	}
}

void URH_FriendSubsystemV2::Unblock(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete)
{
	FRH_SocialContactId Target;
	if (CheckAction(ERH_SocialActions::Unblock, Id, OnComplete, Target))
	{
		SendUnblock(Target, OnComplete);
	}
}

void URH_FriendSubsystemV2::SetNotes(const FRH_SocialContactId& Id, const FString& Notes, const FRH_OnSocialActionCompleteDelegate& OnComplete)
{
	FRH_SocialContactId Target;
	if (CheckAction(ERH_SocialActions::SetNotes, Id, OnComplete, Target))
	{
		if (Notes.IsEmpty())
		{
			SendDeleteNotes(Target, ETagRetryCount, OnComplete);
		}
		else
		{
			SendAddNotes(Target, Notes, ETagRetryCount, OnComplete);
		}
	}
}

void URH_FriendSubsystemV2::SendAddFriend(ERH_SocialActions Action, const FRH_SocialContactId& Id, int32 RetriesLeft, FRH_OnSocialActionCompleteDelegate OnComplete)
{
	const int32 Generation = UserGeneration;
	RH::Then(GetRelationshipETagAsync(Id.PlayerUuid), this, [this, Action, Id, RetriesLeft, OnComplete, Generation](TOptional<FString> ETag)
	{
		if (Generation != UserGeneration)
		{
			CompleteAction(OnComplete, FRH_SocialActionResult::Make(Action, Id, false, TEXT("The local player changed")));
			return;
		}

		AddFriendType::Request Request;
		Request.AuthContext = GetAuthContext();
		Request.PlayerUuid = GetLocalPlayerUuid();
		Request.OtherPlayerUuid = Id.PlayerUuid;
		Request.IfMatch = ETag;

		RH::Then(RH::CallAPI<AddFriendType>(RH_APIs::GetFriendsAPI(), Request, GetDefault<URH_IntegrationSettings>()->AddFriendPriority), this,
			[this, Action, Id, RetriesLeft, OnComplete, Generation](RH::TAPIResponse<AddFriendType> Response)
			{
				if (Generation != UserGeneration)
				{
					CompleteAction(OnComplete, FRH_SocialActionResult::Make(Action, Id, false, TEXT("The local player changed")));
					return;
				}
				if (Response.IsValid() && Response->IsSuccessful())
				{
					if (const FRHAPI_FriendRelationship* Content = Response->TryGetDefaultContentAsPointer())
					{
						StoreRelationship(*Content, Response->TryGetDefaultHeaderAsOptional_ETag());
					}
					CompleteAction(OnComplete, FRH_SocialActionResult::Make(Action, Id, true));
					return;
				}
				if (Response.IsValid() && Response->GetHttpResponseCode() == EHttpResponseCodes::PrecondFailed && RetriesLeft > 0)
				{
					RallyHereRelationshipETags.Remove(Id.PlayerUuid);
					SendAddFriend(Action, Id, RetriesLeft - 1, OnComplete);
					return;
				}
				CompleteAction(OnComplete, MakeCallFailure(Action, Id, Response, TEXT("Add friend")));
			});
	});
}

void URH_FriendSubsystemV2::SendDeleteFriend(ERH_SocialActions Action, const FRH_SocialContactId& Id, int32 RetriesLeft, FRH_OnSocialActionCompleteDelegate OnComplete)
{
	const int32 Generation = UserGeneration;
	RH::Then(GetRelationshipETagAsync(Id.PlayerUuid), this, [this, Action, Id, RetriesLeft, OnComplete, Generation](TOptional<FString> ETag)
	{
		if (Generation != UserGeneration)
		{
			CompleteAction(OnComplete, FRH_SocialActionResult::Make(Action, Id, false, TEXT("The local player changed")));
			return;
		}

		DeleteFriendType::Request Request;
		Request.AuthContext = GetAuthContext();
		Request.PlayerUuid = GetLocalPlayerUuid();
		Request.OtherPlayerUuid = Id.PlayerUuid;
		Request.IfMatch = ETag;

		RH::Then(RH::CallAPI<DeleteFriendType>(RH_APIs::GetFriendsAPI(), Request, GetDefault<URH_IntegrationSettings>()->RemoveFriendPriority), this,
			[this, Action, Id, RetriesLeft, OnComplete, Generation](RH::TAPIResponse<DeleteFriendType> Response)
			{
				if (Generation != UserGeneration)
				{
					CompleteAction(OnComplete, FRH_SocialActionResult::Make(Action, Id, false, TEXT("The local player changed")));
					return;
				}
				if (Response.IsValid() && Response->IsSuccessful())
				{
					RallyHereFriends.Remove(Id.PlayerUuid);
					RallyHereRelationshipETags.Remove(Id.PlayerUuid);
					MarkDirty();
					CompleteAction(OnComplete, FRH_SocialActionResult::Make(Action, Id, true));
					return;
				}
				if (Response.IsValid() && Response->GetHttpResponseCode() == EHttpResponseCodes::PrecondFailed && RetriesLeft > 0)
				{
					RallyHereRelationshipETags.Remove(Id.PlayerUuid);
					SendDeleteFriend(Action, Id, RetriesLeft - 1, OnComplete);
					return;
				}
				CompleteAction(OnComplete, MakeCallFailure(Action, Id, Response, TEXT("Delete friend")));
			});
	});
}

void URH_FriendSubsystemV2::SendAddNotes(const FRH_SocialContactId& Id, const FString& Notes, int32 RetriesLeft, FRH_OnSocialActionCompleteDelegate OnComplete)
{
	const ERH_SocialActions Action = ERH_SocialActions::SetNotes;
	const int32 Generation = UserGeneration;
	RH::Then(GetRelationshipETagAsync(Id.PlayerUuid), this, [this, Action, Id, Notes, RetriesLeft, OnComplete, Generation](TOptional<FString> ETag)
	{
		if (Generation != UserGeneration)
		{
			CompleteAction(OnComplete, FRH_SocialActionResult::Make(Action, Id, false, TEXT("The local player changed")));
			return;
		}

		AddNotesType::Request Request;
		Request.AuthContext = GetAuthContext();
		Request.PlayerUuid = GetLocalPlayerUuid();
		Request.OtherPlayerUuid = Id.PlayerUuid;
		Request.Notes.SetNotes(Notes);
		Request.IfMatch = ETag;

		RH::Then(RH::CallAPI<AddNotesType>(RH_APIs::GetFriendsAPI(), Request, GetDefault<URH_IntegrationSettings>()->AddFriendNotesPriority), this,
			[this, Action, Id, Notes, RetriesLeft, OnComplete, Generation](RH::TAPIResponse<AddNotesType> Response)
			{
				if (Generation != UserGeneration)
				{
					CompleteAction(OnComplete, FRH_SocialActionResult::Make(Action, Id, false, TEXT("The local player changed")));
					return;
				}
				if (Response.IsValid() && Response->IsSuccessful())
				{
					if (const FRHAPI_FriendRelationship* Content = Response->TryGetDefaultContentAsPointer())
					{
						StoreRelationship(*Content, Response->TryGetDefaultHeaderAsOptional_ETag());
					}
					CompleteAction(OnComplete, FRH_SocialActionResult::Make(Action, Id, true));
					return;
				}
				if (Response.IsValid() && Response->GetHttpResponseCode() == EHttpResponseCodes::PrecondFailed && RetriesLeft > 0)
				{
					RallyHereRelationshipETags.Remove(Id.PlayerUuid);
					SendAddNotes(Id, Notes, RetriesLeft - 1, OnComplete);
					return;
				}
				CompleteAction(OnComplete, MakeCallFailure(Action, Id, Response, TEXT("Add notes")));
			});
	});
}

void URH_FriendSubsystemV2::SendDeleteNotes(const FRH_SocialContactId& Id, int32 RetriesLeft, FRH_OnSocialActionCompleteDelegate OnComplete)
{
	const ERH_SocialActions Action = ERH_SocialActions::SetNotes;
	const int32 Generation = UserGeneration;
	RH::Then(GetRelationshipETagAsync(Id.PlayerUuid), this, [this, Action, Id, RetriesLeft, OnComplete, Generation](TOptional<FString> ETag)
	{
		if (Generation != UserGeneration)
		{
			CompleteAction(OnComplete, FRH_SocialActionResult::Make(Action, Id, false, TEXT("The local player changed")));
			return;
		}

		DeleteNotesType::Request Request;
		Request.AuthContext = GetAuthContext();
		Request.PlayerUuid = GetLocalPlayerUuid();
		Request.OtherPlayerUuid = Id.PlayerUuid;
		Request.IfMatch = ETag;

		RH::Then(RH::CallAPI<DeleteNotesType>(RH_APIs::GetFriendsAPI(), Request, GetDefault<URH_IntegrationSettings>()->DeleteFriendNotesPriority), this,
			[this, Action, Id, RetriesLeft, OnComplete, Generation](RH::TAPIResponse<DeleteNotesType> Response)
			{
				if (Generation != UserGeneration)
				{
					CompleteAction(OnComplete, FRH_SocialActionResult::Make(Action, Id, false, TEXT("The local player changed")));
					return;
				}
				if (Response.IsValid() && Response->IsSuccessful())
				{
					if (FRHAPI_FriendRelationship* Relationship = RallyHereFriends.Find(Id.PlayerUuid))
					{
						Relationship->Notes_Optional.Reset();
						Relationship->Notes_IsSet = false;
					}
					// the response carries no ETag; the old one is stale
					RallyHereRelationshipETags.Remove(Id.PlayerUuid);
					MarkDirty();
					CompleteAction(OnComplete, FRH_SocialActionResult::Make(Action, Id, true));
					return;
				}
				if (Response.IsValid() && Response->GetHttpResponseCode() == EHttpResponseCodes::PrecondFailed && RetriesLeft > 0)
				{
					RallyHereRelationshipETags.Remove(Id.PlayerUuid);
					SendDeleteNotes(Id, RetriesLeft - 1, OnComplete);
					return;
				}
				CompleteAction(OnComplete, MakeCallFailure(Action, Id, Response, TEXT("Delete notes")));
			});
	});
}

void URH_FriendSubsystemV2::SendBlock(const FRH_SocialContactId& Id, FRH_OnSocialActionCompleteDelegate OnComplete)
{
	BlockType::Request Request;
	Request.AuthContext = GetAuthContext();
	Request.PlayerUuid = GetLocalPlayerUuid();
	Request.OtherPlayerUuid = Id.PlayerUuid;

	const int32 Generation = UserGeneration;
	RH::Then(RH::CallAPI<BlockType>(RH_APIs::GetFriendsAPI(), Request, GetDefault<URH_IntegrationSettings>()->BlockUnblockPlayerPriority), this,
		[this, Id, OnComplete, Generation](RH::TAPIResponse<BlockType> Response)
		{
			if (Generation != UserGeneration)
			{
				CompleteAction(OnComplete, FRH_SocialActionResult::Make(ERH_SocialActions::Block, Id, false, TEXT("The local player changed")));
				return;
			}
			if (Response.IsValid() && Response->IsSuccessful())
			{
				FRHAPI_BlockedPlayer Blocked;
				if (const FRHAPI_BlockedPlayer* Content = Response->TryGetDefaultContentAsPointer())
				{
					Blocked = *Content;
				}
				Blocked.BlockedPlayerUuid = Id.PlayerUuid;
				RallyHereBlocked.Add(Id.PlayerUuid, Blocked);
				MarkDirty();
				// a block can end the friendship on the backend
				FetchFriendsList(false);
				CompleteAction(OnComplete, FRH_SocialActionResult::Make(ERH_SocialActions::Block, Id, true));
				return;
			}
			CompleteAction(OnComplete, MakeCallFailure(ERH_SocialActions::Block, Id, Response, TEXT("Block")));
		});
}

void URH_FriendSubsystemV2::SendUnblock(const FRH_SocialContactId& Id, FRH_OnSocialActionCompleteDelegate OnComplete)
{
	UnblockType::Request Request;
	Request.AuthContext = GetAuthContext();
	Request.PlayerUuid = GetLocalPlayerUuid();
	Request.OtherPlayerUuid = Id.PlayerUuid;

	const int32 Generation = UserGeneration;
	RH::Then(RH::CallAPI<UnblockType>(RH_APIs::GetFriendsAPI(), Request, GetDefault<URH_IntegrationSettings>()->BlockUnblockPlayerPriority), this,
		[this, Id, OnComplete, Generation](RH::TAPIResponse<UnblockType> Response)
		{
			if (Generation != UserGeneration)
			{
				CompleteAction(OnComplete, FRH_SocialActionResult::Make(ERH_SocialActions::Unblock, Id, false, TEXT("The local player changed")));
				return;
			}
			if (Response.IsValid() && Response->IsSuccessful())
			{
				RallyHereBlocked.Remove(Id.PlayerUuid);
				MarkDirty();
				CompleteAction(OnComplete, FRH_SocialActionResult::Make(ERH_SocialActions::Unblock, Id, true));
				return;
			}
			CompleteAction(OnComplete, MakeCallFailure(ERH_SocialActions::Unblock, Id, Response, TEXT("Unblock")));
		});
}

bool URH_FriendSubsystemV2::ViewPlatformProfile(const FRH_SocialContactId& Id)
{
	const FRH_SocialContact Contact = MakeContactForId(ResolveId(Id));
	if (!EnumHasAnyFlags(GetAvailableActions(Contact), ERH_SocialActions::ViewPlatformProfile))
	{
		UE_LOG(LogRallyHereIntegration, Log, TEXT("[%s] ViewPlatformProfile is not available for %s (scope %s)"), ANSI_TO_TCHAR(__FUNCTION__), *Contact.Id.ToString(), *UEnum::GetValueAsString(CurrentScope));
		return false;
	}

	IOnlineSubsystem* OSS = GetLoginOSS();
	const URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
	if (OSS == nullptr || LPSS == nullptr)
	{
		return false;
	}
	const IOnlineExternalUIPtr ExternalUI = OSS->GetExternalUIInterface();
	const IOnlineIdentityPtr Identity = OSS->GetIdentityInterface();
	const FUniqueNetIdWrapper LocalId = LPSS->GetOSSUniqueId();
	if (!ExternalUI.IsValid() || !Identity.IsValid() || !LocalId.IsValid())
	{
		return false;
	}

	const FUniqueNetIdPtr Requestee = Identity->CreateUniquePlayerId(Contact.Id.PlatformUserId);
	if (!Requestee.IsValid())
	{
		return false;
	}
	return ExternalUI->ShowProfileUI(*LocalId.GetUniqueNetId(), *Requestee);
}

// Notifications

void URH_FriendSubsystemV2::BindNotifications()
{
	if (HasBoundNotifications())
	{
		return;
	}

	URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
	if (LPSS == nullptr || !LPSS->IsLoggedIn())
	{
		return;
	}

	// Prefer the V2 stream: it exists whenever the directory streams for this player, with or without V1 PlayerInfo
	if (URH_PlayerDirectory* PlayerDirectory = GetPlayerDirectory())
	{
		URH_PlayerInfoV2* LocalPlayer = PlayerDirectory->FindPlayer(LPSS->GetPlayerUuid());
		URH_PlayerNotificationsV2* NotificationsV2 = LocalPlayer != nullptr ? LocalPlayer->GetNotifications() : nullptr;
		if (NotificationsV2 != nullptr && NotificationsV2->IsStreaming())
		{
			NotificationsV2->OnRouted(TEXT("friends")).AddUObject(this, &URH_FriendSubsystemV2::HandleRoutedNotification);
			NotificationsV2->OnRouted(TEXT("blocked")).AddUObject(this, &URH_FriendSubsystemV2::HandleRoutedNotification);
			BoundNotificationsV2 = NotificationsV2;
			return;
		}
	}

	if (!GetDefault<URH_IntegrationSettings>()->bPlayerInfoSubsystemEnabled)
	{
		return;
	}

	URH_PlayerNotifications* Notifications = LPSS->GetPlayerNotifications();
	if (Notifications == nullptr)
	{
		return;
	}

	Notifications->OnNotificationStreamedByAPI.FindOrAdd(TEXT("friends")).AddUObject(this, &URH_FriendSubsystemV2::HandleNotification);
	Notifications->OnNotificationStreamedByAPI.FindOrAdd(TEXT("blocked")).AddUObject(this, &URH_FriendSubsystemV2::HandleNotification);
	BoundNotifications = Notifications;
}

void URH_FriendSubsystemV2::UnbindNotifications()
{
	if (URH_PlayerNotifications* Notifications = BoundNotifications.Get())
	{
		if (FRH_OnNotificationStreamedDelegate* FriendsDelegate = Notifications->OnNotificationStreamedByAPI.Find(TEXT("friends")))
		{
			FriendsDelegate->RemoveAll(this);
		}
		if (FRH_OnNotificationStreamedDelegate* BlockedDelegate = Notifications->OnNotificationStreamedByAPI.Find(TEXT("blocked")))
		{
			BlockedDelegate->RemoveAll(this);
		}
	}
	BoundNotifications.Reset();

	if (URH_PlayerNotificationsV2* NotificationsV2 = BoundNotificationsV2.Get())
	{
		NotificationsV2->OnRouted(TEXT("friends")).RemoveAll(this);
		NotificationsV2->OnRouted(TEXT("blocked")).RemoveAll(this);
	}
	BoundNotificationsV2.Reset();
}

void URH_FriendSubsystemV2::HandleRoutedNotification(URH_PlayerInfoV2* Player, const FRHAPI_Notification& Notification, const FRH_NotificationRoute& Route)
{
	HandleNotification(Notification, Route.Api, TArray<FString>());
}

void URH_FriendSubsystemV2::HandleNotification(const FRHAPI_Notification& Notification, const FString& APIName, const TArray<FString>& APIParams)
{
	if (APIName == TEXT("friends"))
	{
		// which relationship changed is not certain from the route; re-read ETags before the next write
		RallyHereRelationshipETags.Reset();
		FetchFriendsList(false);
	}
	else if (APIName == TEXT("blocked"))
	{
		FetchBlockedList(false);
	}
}

// Platform

void URH_FriendSubsystemV2::BindPlatform()
{
	if (!bUsePlatformFriends || BoundOSSLocalUserNum != INDEX_NONE)
	{
		return;
	}

	IOnlineSubsystem* OSS = GetLoginOSS();
	const IOnlineFriendsPtr Friends = OSS != nullptr ? OSS->GetFriendsInterface() : nullptr;
	if (!Friends.IsValid())
	{
		return;
	}

	const int32 LocalUserNum = GetOSSLocalUserNum();
	if (LocalUserNum < 0 || LocalUserNum >= MAX_LOCAL_PLAYERS)
	{
		UE_LOG(LogRallyHereIntegration, Warning, TEXT("[%s] No OSS local user number for this local player; platform friends are off"), ANSI_TO_TCHAR(__FUNCTION__));
		return;
	}

	BoundOSSName = OSS->GetSubsystemName();
	BoundOSSLocalUserNum = LocalUserNum;
	PlatformEntriesPlatform = RH_GetPlatformFromOSSName(BoundOSSName).Get(ERHAPI_Platform::Anon);

	OSSFriendsChangeHandle = Friends->AddOnFriendsChangeDelegate_Handle(LocalUserNum, FOnFriendsChangeDelegate::CreateUObject(this, &URH_FriendSubsystemV2::OnOSSFriendsChanged));
	OSSBlockListChangeHandle = Friends->AddOnBlockListChangeDelegate_Handle(LocalUserNum, FOnBlockListChangeDelegate::CreateUObject(this, &URH_FriendSubsystemV2::OnOSSBlockListChanged));
	OSSQueryBlockedHandle = Friends->AddOnQueryBlockedPlayersCompleteDelegate_Handle(FOnQueryBlockedPlayersCompleteDelegate::CreateUObject(this, &URH_FriendSubsystemV2::OnOSSQueryBlockedPlayersComplete));

	const IOnlinePresencePtr PresenceInterface = OSS->GetPresenceInterface();
	if (PresenceInterface.IsValid())
	{
		OSSPresenceHandle = PresenceInterface->AddOnPresenceReceivedDelegate_Handle(FOnPresenceReceivedDelegate::CreateUObject(this, &URH_FriendSubsystemV2::OnOSSPresenceReceived));
	}
}

void URH_FriendSubsystemV2::UnbindPlatform()
{
	if (BoundOSSLocalUserNum != INDEX_NONE)
	{
		IOnlineSubsystem* OSS = GetLoginOSS();
		if (OSS != nullptr && OSS->GetSubsystemName() == BoundOSSName)
		{
			const IOnlineFriendsPtr Friends = OSS->GetFriendsInterface();
			if (Friends.IsValid())
			{
				Friends->ClearOnFriendsChangeDelegate_Handle(BoundOSSLocalUserNum, OSSFriendsChangeHandle);
				Friends->ClearOnBlockListChangeDelegate_Handle(BoundOSSLocalUserNum, OSSBlockListChangeHandle);
				Friends->ClearOnQueryBlockedPlayersCompleteDelegate_Handle(OSSQueryBlockedHandle);
			}
			const IOnlinePresencePtr PresenceInterface = OSS->GetPresenceInterface();
			if (PresenceInterface.IsValid())
			{
				PresenceInterface->ClearOnPresenceReceivedDelegate_Handle(OSSPresenceHandle);
			}
		}
	}

	OSSFriendsChangeHandle.Reset();
	OSSBlockListChangeHandle.Reset();
	OSSQueryBlockedHandle.Reset();
	OSSPresenceHandle.Reset();
	BoundOSSName = NAME_None;
	BoundOSSLocalUserNum = INDEX_NONE;
}

void URH_FriendSubsystemV2::RefreshPlatform()
{
	LastPlatformRefreshTime = FPlatformTime::Seconds();

	const URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
	if (!bUsePlatformFriends || LPSS == nullptr || !LPSS->IsLoggedIn())
	{
		return;
	}

	BindPlatform();
	if (BoundOSSLocalUserNum == INDEX_NONE)
	{
		return;
	}

	IOnlineSubsystem* OSS = GetLoginOSS();
	const IOnlineFriendsPtr Friends = OSS != nullptr ? OSS->GetFriendsInterface() : nullptr;
	if (!Friends.IsValid())
	{
		return;
	}

	Friends->ReadFriendsList(BoundOSSLocalUserNum, PlatformFriendsListName, FOnReadFriendsListComplete::CreateUObject(this, &URH_FriendSubsystemV2::OnOSSReadFriendsListComplete));

	const FUniqueNetIdWrapper LocalId = LPSS->GetOSSUniqueId();
	if (LocalId.IsValid())
	{
		Friends->QueryBlockedPlayers(*LocalId.GetUniqueNetId());
	}
}

void URH_FriendSubsystemV2::OnOSSReadFriendsListComplete(int32 LocalUserNum, bool bWasSuccessful, const FString& ListName, const FString& ErrorStr)
{
	if (LocalUserNum != BoundOSSLocalUserNum)
	{
		return;
	}
	if (!bWasSuccessful)
	{
		UE_LOG(LogRallyHereIntegration, Warning, TEXT("[%s] Reading the platform friends list failed: %s"), ANSI_TO_TCHAR(__FUNCTION__), *ErrorStr);
		return;
	}
	ReadPlatformFriendsFromOSS();
	LinkPlatformIds();
	MarkDirty();
}

void URH_FriendSubsystemV2::OnOSSQueryBlockedPlayersComplete(const FUniqueNetId& UserId, bool bWasSuccessful, const FString& ErrorStr)
{
	const URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
	const FUniqueNetIdWrapper LocalId = LPSS != nullptr ? LPSS->GetOSSUniqueId() : FUniqueNetIdWrapper();
	if (!LocalId.IsValid() || !(*LocalId.GetUniqueNetId() == UserId))
	{
		return;
	}
	if (!bWasSuccessful)
	{
		UE_LOG(LogRallyHereIntegration, Warning, TEXT("[%s] Reading the platform block list failed: %s"), ANSI_TO_TCHAR(__FUNCTION__), *ErrorStr);
		return;
	}
	ReadPlatformBlocksFromOSS();
	LinkPlatformIds();
	MarkDirty();
}

void URH_FriendSubsystemV2::OnOSSFriendsChanged()
{
	// read the cached list; some platforms fire this from inside ReadFriendsList
	ReadPlatformFriendsFromOSS();
	LinkPlatformIds();
	MarkDirty();
}

void URH_FriendSubsystemV2::OnOSSBlockListChanged(int32 LocalUserNum, const FString& ListName)
{
	if (LocalUserNum != BoundOSSLocalUserNum)
	{
		return;
	}
	ReadPlatformBlocksFromOSS();
	LinkPlatformIds();
	MarkDirty();
}

void URH_FriendSubsystemV2::OnOSSPresenceReceived(const FUniqueNetId& UserId, const TSharedRef<FOnlineUserPresence>& Presence)
{
	FRH_PlatformSocialEntry* Entry = PlatformEntries.Find(UserId.ToString());
	if (Entry != nullptr)
	{
		ApplyPlatformPresence(*Entry, *Presence);
		MarkDirty();
	}
}

void URH_FriendSubsystemV2::ReadPlatformFriendsFromOSS()
{
	IOnlineSubsystem* OSS = GetLoginOSS();
	const IOnlineFriendsPtr Friends = OSS != nullptr ? OSS->GetFriendsInterface() : nullptr;
	if (!Friends.IsValid() || BoundOSSLocalUserNum == INDEX_NONE)
	{
		return;
	}

	TArray<TSharedRef<FOnlineFriend>> OnlineFriends;
	if (!Friends->GetFriendsList(BoundOSSLocalUserNum, PlatformFriendsListName, OnlineFriends))
	{
		UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s] The platform friends list is not available"), ANSI_TO_TCHAR(__FUNCTION__));
		return;
	}

	// a full read: forget the old friends list, keep the block list
	for (TPair<FString, FRH_PlatformSocialEntry>& Pair : PlatformEntries)
	{
		Pair.Value.Relationship = ERH_PlatformRelationship::None;
		Pair.Value.bBlockedByFriendsList = false;
	}

	const IOnlinePresencePtr PresenceInterface = OSS->GetPresenceInterface();
	for (const TSharedRef<FOnlineFriend>& OnlineFriend : OnlineFriends)
	{
		const FString UserId = OnlineFriend->GetUserId()->ToString();
		if (UserId.IsEmpty())
		{
			continue;
		}

		FRH_PlatformSocialEntry& Entry = PlatformEntries.FindOrAdd(UserId);
		Entry.UserId = UserId;
		const EInviteStatus::Type InviteStatus = OnlineFriend->GetInviteStatus();
		Entry.Relationship = ToPlatformRelationship(InviteStatus);
		Entry.bBlockedByFriendsList = InviteStatus == EInviteStatus::Blocked;
		Entry.DisplayName = OnlineFriend->GetDisplayName();

		TSharedPtr<FOnlineUserPresence> CachedPresence;
		if (PresenceInterface.IsValid() && PresenceInterface->GetCachedPresence(*OnlineFriend->GetUserId(), CachedPresence) == EOnlineCachedResult::Success && CachedPresence.IsValid())
		{
			ApplyPlatformPresence(Entry, *CachedPresence);
		}
		else
		{
			ApplyPlatformPresence(Entry, OnlineFriend->GetPresence());
		}
	}

	for (auto It = PlatformEntries.CreateIterator(); It; ++It)
	{
		if (!It->Value.IsUsed())
		{
			It.RemoveCurrent();
		}
	}
}

void URH_FriendSubsystemV2::ReadPlatformBlocksFromOSS()
{
	IOnlineSubsystem* OSS = GetLoginOSS();
	const IOnlineFriendsPtr Friends = OSS != nullptr ? OSS->GetFriendsInterface() : nullptr;
	const URH_LocalPlayerSubsystem* LPSS = GetLocalPlayerSubsystem();
	const FUniqueNetIdWrapper LocalId = LPSS != nullptr ? LPSS->GetOSSUniqueId() : FUniqueNetIdWrapper();
	if (!Friends.IsValid() || !LocalId.IsValid())
	{
		return;
	}

	TArray<TSharedRef<FOnlineBlockedPlayer>> BlockedPlayers;
	if (!Friends->GetBlockedPlayers(*LocalId.GetUniqueNetId(), BlockedPlayers))
	{
		UE_LOG(LogRallyHereIntegration, Verbose, TEXT("[%s] The platform block list is not available"), ANSI_TO_TCHAR(__FUNCTION__));
		return;
	}

	for (TPair<FString, FRH_PlatformSocialEntry>& Pair : PlatformEntries)
	{
		Pair.Value.bOnBlockList = false;
	}

	for (const TSharedRef<FOnlineBlockedPlayer>& BlockedPlayer : BlockedPlayers)
	{
		const FString UserId = BlockedPlayer->GetUserId()->ToString();
		if (UserId.IsEmpty())
		{
			continue;
		}
		FRH_PlatformSocialEntry& Entry = PlatformEntries.FindOrAdd(UserId);
		Entry.UserId = UserId;
		Entry.bOnBlockList = true;
		if (Entry.DisplayName.IsEmpty())
		{
			Entry.DisplayName = BlockedPlayer->GetDisplayName();
		}
	}

	for (auto It = PlatformEntries.CreateIterator(); It; ++It)
	{
		if (!It->Value.IsUsed())
		{
			It.RemoveCurrent();
		}
	}
}

void URH_FriendSubsystemV2::LinkPlatformIds()
{
	URH_PlayerDirectory* PlayerDirectory = GetPlayerDirectory();
	if (PlayerDirectory == nullptr || PlatformEntriesPlatform == ERHAPI_Platform::Anon)
	{
		return;
	}

	TArray<FRH_PlayerPlatformId> ToLookup;
	for (const TPair<FString, FRH_PlatformSocialEntry>& Pair : PlatformEntries)
	{
		const FRH_PlayerPlatformId PlatformId(Pair.Key, PlatformEntriesPlatform);
		if (LookedUpPlatformIds.Contains(Pair.Key) || PlayerDirectory->FindPlayerByPlatformId(PlatformId) != nullptr)
		{
			continue;
		}
		LookedUpPlatformIds.Add(Pair.Key);
		ToLookup.Add(PlatformId);
	}
	if (ToLookup.Num() == 0)
	{
		return;
	}

	FRH_PlayerRequestOptions Options;
	Options.AuthContext = GetAuthContext();
	const int32 Generation = UserGeneration;
	RH::Then(PlayerDirectory->LookupPlayersAsync(TArray<FString>(), ToLookup, Options), this,
		[this, Generation, ToLookup](const FRH_PlayerLookupResult& Result)
		{
			if (Generation != UserGeneration)
			{
				return;
			}
			if (!Result.bSuccess)
			{
				// try these again at the next platform read
				for (const FRH_PlayerPlatformId& PlatformId : ToLookup)
				{
					LookedUpPlatformIds.Remove(PlatformId.UserId);
				}
			}
			MarkDirty();
		});
}
