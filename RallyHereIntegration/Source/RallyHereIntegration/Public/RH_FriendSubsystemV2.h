// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"
#include "Containers/Ticker.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "RH_SubsystemPluginBase.h"
#include "RH_SocialTypes.h"
#include "RH_PlayerDataTypes.h"
#include "FriendRelationship.h"
#include "BlockedPlayer.h"
#include "FriendsAPI.h"

#include "RH_FriendSubsystemV2.generated.h"

class URH_FriendSubsystemV2;
class URH_PlayerDirectory;
class URH_PlayerInfoV2;
class URH_PlayerNotifications;
class URH_PlayerNotificationsV2;
class URH_PlayerInfoV2;
struct FRH_NotificationRoute;
class IOnlineSubsystem;
class FUniqueNetId;
class FOnlineUserPresence;
struct FRHAPI_Notification;

/** @addtogroup FriendsV2
 *  @{
 */

/** Fired at most once per frame when the contacts (or their directory data, such as presence) change. */
DECLARE_MULTICAST_DELEGATE_OneParam(FRH_OnSocialContactsChangedNative, URH_FriendSubsystemV2* /*FriendSubsystem*/);
/** Fired at most once per frame when the contacts (or their directory data, such as presence) change. */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FRH_OnSocialContactsChangedDynamic, URH_FriendSubsystemV2*, FriendSubsystem);
/** Fired when the social scope changes; the contacts are rebuilt (OnContactsChanged follows). */
DECLARE_MULTICAST_DELEGATE_TwoParams(FRH_OnSocialScopeChangedNative, ERH_SocialScope /*OldScope*/, ERH_SocialScope /*NewScope*/);
/** Fired when the social scope changes; the contacts are rebuilt (OnContactsChanged follows). */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FRH_OnSocialScopeChangedDynamic, ERH_SocialScope, OldScope, ERH_SocialScope, NewScope);

/**
 * @brief A friend or block from the platform (login online subsystem), as last read.
 */
struct RALLYHEREINTEGRATION_API FRH_PlatformSocialEntry
{
	/** User id on the platform */
	FString UserId;
	/** Relationship from the friends list */
	ERH_PlatformRelationship Relationship = ERH_PlatformRelationship::None;
	/** The friends list reports the user as blocked */
	bool bBlockedByFriendsList = false;
	/** On the platform block list */
	bool bOnBlockList = false;
	/** Name the platform shows */
	FString DisplayName;
	/** Platform presence */
	bool bOnline = false;
	bool bPlayingThisGame = false;
	FString Status;

	/** Blocked by either platform list */
	bool IsBlocked() const { return bBlockedByFriendsList || bOnBlockList; }
	/** True if the entry still carries a relationship or block */
	bool IsUsed() const { return Relationship != ERH_PlatformRelationship::None || IsBlocked(); }
};

/**
 * @brief Friends V2: one list of contacts built from the Rally Here friends API and the platform (the local player's
 * login online subsystem), filtered by a social scope. Created for each local player when bFriendSubsystemV2Enabled.
 * Does not share a base with URH_FriendSubsystem and does not use V1 objects.
 *
 * - Rally Here: friends list (requests both ways, notes) and block list, with ETags. Refreshed on the "friends" and
 *   "blocked" notifications when the V1 notification stream exists, else polled.
 * - Platform: OSS friends list and block list. Platform ids are linked to Rally Here players through the player directory.
 * - Scope (ERH_SocialScope): per-platform override, else PlatformOnly when the login OSS denies cross-play (and
 *   bPlatformOnlyWhenCrossplayDenied), else DefaultScope. Blocks from both sources always apply.
 * - WatchContacts(Owner): while any live owner watches, the directory keeps presence and names of the visible Rally Here
 *   contacts current and the platform list is refreshed every PlatformRefreshIntervalSeconds.
 */
UCLASS(BlueprintType, Config = RallyHereIntegration, DefaultConfig)
class RALLYHEREINTEGRATION_API URH_FriendSubsystemV2 : public URH_LocalPlayerSubsystemPlugin
{
	GENERATED_BODY()

public:
	/** @brief Type of the Get Friends List call. */
	typedef RallyHereAPI::Traits_GetFriendsListForPlayerV2 GetFriendsListType;
	/** @brief Type of the Get Friend Relationship call. */
	typedef RallyHereAPI::Traits_GetFriendRelationshipV2 GetFriendRelationshipType;
	/** @brief Type of the Add Friend call. */
	typedef RallyHereAPI::Traits_AddFriendV2 AddFriendType;
	/** @brief Type of the Delete Friend call. */
	typedef RallyHereAPI::Traits_DeleteFriendV2 DeleteFriendType;
	/** @brief Type of the Add Notes call. */
	typedef RallyHereAPI::Traits_AddNotesV2 AddNotesType;
	/** @brief Type of the Delete Notes call. */
	typedef RallyHereAPI::Traits_DeleteNotesV2 DeleteNotesType;
	/** @brief Type of the Get Blocked List call. */
	typedef RallyHereAPI::Traits_GetBlockedListForPlayerV2 GetBlockedListType;
	/** @brief Type of the Block call. */
	typedef RallyHereAPI::Traits_BlockV2 BlockType;
	/** @brief Type of the Unblock call. */
	typedef RallyHereAPI::Traits_UnblockV2 UnblockType;

	virtual void Initialize() override;
	virtual void Deinitialize() override;
	virtual void OnUserChanged() override;

	// Scope

	/** @brief The scope in effect. */
	UFUNCTION(BlueprintPure, Category = "Friends V2")
	ERH_SocialScope GetScope() const { return CurrentScope; }

	/** @brief Why ResolveScope gives the scope it does (per-platform override, cross-play denial or default), for debugging. */
	UFUNCTION(BlueprintPure, Category = "Friends V2")
	FString GetScopeReason() const;

	/** @brief True once the login OSS has answered the cross-play privilege check for this login. */
	UFUNCTION(BlueprintPure, Category = "Friends V2")
	bool IsCrossplayAnswered() const { return bCrossplayAnswered; }

	/** @brief Resolves the scope again (per-platform override, cross-play, default) and rebuilds the list if it changed. */
	UFUNCTION(BlueprintCallable, Category = "Friends V2")
	void RefreshScope();

	/** @brief True if the scope shows Rally Here relationships. */
	UFUNCTION(BlueprintPure, Category = "Friends V2")
	bool ScopeAllowsRallyHere() const { return CurrentScope != ERH_SocialScope::PlatformOnly; }

	/** @brief True if the scope shows platform relationships. */
	UFUNCTION(BlueprintPure, Category = "Friends V2")
	bool ScopeAllowsPlatform() const { return CurrentScope != ERH_SocialScope::RallyHereOnly; }

	/** @brief The platform of the login online subsystem (Anon if it has none). */
	UFUNCTION(BlueprintPure, Category = "Friends V2")
	ERHAPI_Platform GetLoginPlatform() const;

	// Contacts

	/** @brief The contacts the scope shows (relationships of a source outside the scope read as None), blocked ones included. */
	UFUNCTION(BlueprintPure, Category = "Friends V2")
	const TArray<FRH_SocialContact>& GetContacts() const { return VisibleContacts; }

	/** @brief Every contact of both sources, not filtered by scope. */
	const TArray<FRH_SocialContact>& GetAllContacts() const { return AllContacts; }

	/** @brief The contact (as the scope shows it) with a matching id. */
	UFUNCTION(BlueprintPure, Category = "Friends V2")
	bool FindContact(const FRH_SocialContactId& Id, FRH_SocialContact& OutContact) const;

	/** @brief The contact (as the scope shows it) with a matching id, or null. */
	const FRH_SocialContact* FindContactPtr(const FRH_SocialContactId& Id) const;

	/** @brief True if the player is blocked by either source (whatever the scope). */
	UFUNCTION(BlueprintPure, Category = "Friends V2")
	bool IsPlayerBlocked(const FGuid& PlayerUuid) const;

	/** @brief True if the contact is blocked by either source (whatever the scope). */
	UFUNCTION(BlueprintPure, Category = "Friends V2")
	bool IsContactBlocked(const FRH_SocialContactId& Id) const;

	/** @brief The directory handle of the contact's player, if the contact has a player UUID and the directory exists. */
	UFUNCTION(BlueprintPure, Category = "Friends V2")
	URH_PlayerInfoV2* GetContactPlayer(const FRH_SocialContact& Contact) const;

	/** @brief The name to show: the directory's display name (preferring the login platform), else the platform name. */
	UFUNCTION(BlueprintPure, Category = "Friends V2")
	FString GetContactDisplayName(const FRH_SocialContact& Contact) const;

	// Actions

	/** @brief The actions the scope and the contact's relationships allow. */
	ERH_SocialActions GetAvailableActions(const FRH_SocialContact& Contact) const;

	/** @brief The actions the scope and the contact's relationships allow (ERH_SocialActions bitmask). */
	UFUNCTION(BlueprintPure, Category = "Friends V2", Meta = (DisplayName = "Get Available Actions"))
	int32 BLUEPRINT_GetAvailableActions(const FRH_SocialContact& Contact) const { return RH_Social::ActionsToMask(GetAvailableActions(Contact)); }

	/** @brief True if Actions contains any of Test (both ERH_SocialActions bitmasks). */
	UFUNCTION(BlueprintPure, Category = "Friends V2")
	static bool SocialActionsContain(int32 Actions, UPARAM(Meta = (Bitmask, BitmaskEnum = "/Script/RallyHereIntegration.ERH_SocialActions")) int32 Test) { return (Actions & Test) != 0; }

	/** @brief Sends a Rally Here friend request. Refused unless AddFriend is available for the contact. */
	void AddFriend(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete = FRH_OnSocialActionCompleteDelegate());
	/** @brief Accepts an incoming Rally Here friend request. */
	void AcceptRequest(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete = FRH_OnSocialActionCompleteDelegate());
	/** @brief Rejects an incoming Rally Here friend request. */
	void RejectRequest(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete = FRH_OnSocialActionCompleteDelegate());
	/** @brief Cancels an outgoing Rally Here friend request. */
	void CancelRequest(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete = FRH_OnSocialActionCompleteDelegate());
	/** @brief Ends a Rally Here friendship. */
	void RemoveFriend(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete = FRH_OnSocialActionCompleteDelegate());
	/** @brief Blocks the player on Rally Here. */
	void Block(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete = FRH_OnSocialActionCompleteDelegate());
	/** @brief Lifts a Rally Here block. */
	void Unblock(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete = FRH_OnSocialActionCompleteDelegate());
	/** @brief Sets the notes on a Rally Here relationship; empty notes delete them. */
	void SetNotes(const FRH_SocialContactId& Id, const FString& Notes, const FRH_OnSocialActionCompleteDelegate& OnComplete = FRH_OnSocialActionCompleteDelegate());

	/** @brief Sends a Rally Here friend request. */
	UFUNCTION(BlueprintCallable, Category = "Friends V2|Actions", Meta = (DisplayName = "Add Friend", AutoCreateRefTerm = "OnComplete"))
	void BLUEPRINT_AddFriend(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDynamicDelegate& OnComplete) { AddFriend(Id, WrapDynamic(OnComplete)); }
	/** @brief Accepts an incoming Rally Here friend request. */
	UFUNCTION(BlueprintCallable, Category = "Friends V2|Actions", Meta = (DisplayName = "Accept Friend Request", AutoCreateRefTerm = "OnComplete"))
	void BLUEPRINT_AcceptRequest(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDynamicDelegate& OnComplete) { AcceptRequest(Id, WrapDynamic(OnComplete)); }
	/** @brief Rejects an incoming Rally Here friend request. */
	UFUNCTION(BlueprintCallable, Category = "Friends V2|Actions", Meta = (DisplayName = "Reject Friend Request", AutoCreateRefTerm = "OnComplete"))
	void BLUEPRINT_RejectRequest(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDynamicDelegate& OnComplete) { RejectRequest(Id, WrapDynamic(OnComplete)); }
	/** @brief Cancels an outgoing Rally Here friend request. */
	UFUNCTION(BlueprintCallable, Category = "Friends V2|Actions", Meta = (DisplayName = "Cancel Friend Request", AutoCreateRefTerm = "OnComplete"))
	void BLUEPRINT_CancelRequest(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDynamicDelegate& OnComplete) { CancelRequest(Id, WrapDynamic(OnComplete)); }
	/** @brief Ends a Rally Here friendship. */
	UFUNCTION(BlueprintCallable, Category = "Friends V2|Actions", Meta = (DisplayName = "Remove Friend", AutoCreateRefTerm = "OnComplete"))
	void BLUEPRINT_RemoveFriend(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDynamicDelegate& OnComplete) { RemoveFriend(Id, WrapDynamic(OnComplete)); }
	/** @brief Blocks the player on Rally Here. */
	UFUNCTION(BlueprintCallable, Category = "Friends V2|Actions", Meta = (DisplayName = "Block Player", AutoCreateRefTerm = "OnComplete"))
	void BLUEPRINT_Block(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDynamicDelegate& OnComplete) { Block(Id, WrapDynamic(OnComplete)); }
	/** @brief Lifts a Rally Here block. */
	UFUNCTION(BlueprintCallable, Category = "Friends V2|Actions", Meta = (DisplayName = "Unblock Player", AutoCreateRefTerm = "OnComplete"))
	void BLUEPRINT_Unblock(const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDynamicDelegate& OnComplete) { Unblock(Id, WrapDynamic(OnComplete)); }
	/** @brief Sets the notes on a Rally Here relationship; empty notes delete them. */
	UFUNCTION(BlueprintCallable, Category = "Friends V2|Actions", Meta = (DisplayName = "Set Friend Notes", AutoCreateRefTerm = "OnComplete"))
	void BLUEPRINT_SetNotes(const FRH_SocialContactId& Id, const FString& Notes, const FRH_OnSocialActionCompleteDynamicDelegate& OnComplete) { SetNotes(Id, Notes, WrapDynamic(OnComplete)); }

	/** @brief Opens the contact's profile in the platform UI. False if ViewPlatformProfile is not available or the UI refused. */
	UFUNCTION(BlueprintCallable, Category = "Friends V2|Actions")
	bool ViewPlatformProfile(const FRH_SocialContactId& Id);

	// Refresh

	/** @brief Fetches the Rally Here friends and block lists (with ETags unless bForce). */
	UFUNCTION(BlueprintCallable, Category = "Friends V2")
	void RefreshRallyHere(bool bForce = false);

	/** @brief Reads the platform friends and block lists from the login online subsystem. */
	UFUNCTION(BlueprintCallable, Category = "Friends V2")
	void RefreshPlatform();

	// Watches

	/**
	 * @brief Keeps the contacts current while Owner (default: self) lives: presence and names of the visible Rally Here
	 * contacts through the player directory, the platform list on a timer. An owner that is hidden but alive should call
	 * UnwatchContacts. Watches of a destroyed owner are dropped at the next tick.
	 */
	UFUNCTION(BlueprintCallable, Category = "Friends V2", Meta = (DefaultToSelf = "Owner"))
	void WatchContacts(const UObject* Owner);

	/** @brief Ends Owner's (default: self) watch. */
	UFUNCTION(BlueprintCallable, Category = "Friends V2", Meta = (DefaultToSelf = "Owner"))
	void UnwatchContacts(const UObject* Owner);

	/** @brief True while at least one live owner watches. */
	UFUNCTION(BlueprintPure, Category = "Friends V2")
	bool IsWatched() const;

	// Events

	/** @brief Fired at most once per frame when the contacts or their directory data change. */
	FRH_OnSocialContactsChangedNative OnContactsChanged;
	/** @brief Fired at most once per frame when the contacts or their directory data change. */
	UPROPERTY(BlueprintAssignable, Category = "Friends V2", Meta = (DisplayName = "On Contacts Changed"))
	FRH_OnSocialContactsChangedDynamic BLUEPRINT_OnContactsChanged;

	/** @brief Fired when the scope changes. */
	FRH_OnSocialScopeChangedNative OnScopeChanged;
	/** @brief Fired when the scope changes. */
	UPROPERTY(BlueprintAssignable, Category = "Friends V2", Meta = (DisplayName = "On Scope Changed"))
	FRH_OnSocialScopeChangedDynamic BLUEPRINT_OnScopeChanged;

protected:
	/** @brief Resolves the scope: per-platform override, else PlatformOnly when cross-play is denied (if enabled), else DefaultScope. */
	virtual ERH_SocialScope ResolveScope() const;

	/** @brief Wraps a Blueprint completion in a native one. */
	static FRH_OnSocialActionCompleteDelegate WrapDynamic(const FRH_OnSocialActionCompleteDynamicDelegate& OnComplete);

	/** @brief The logged-in player's UUID (invalid when logged out). */
	FGuid GetLocalPlayerUuid() const;
	/** @brief The game instance's player directory, or null (logged once). */
	URH_PlayerDirectory* GetPlayerDirectory() const;
	/** @brief The login online subsystem, or null. */
	IOnlineSubsystem* GetLoginOSS() const;
	/** @brief The OSS local user number of this local player. */
	int32 GetOSSLocalUserNum() const;

	// Lifecycle

	/** @brief Binds sources and fetches everything for the logged-in player. */
	void StartForCurrentUser();
	/** @brief Unbinds sources and drops the directory watch. */
	void StopForCurrentUser();
	/** @brief Clears every cached relationship. */
	void ClearState();
	/** @brief Periodic work: drop dead watchers, polls that are due, late notification binding. */
	bool OnTick(float DeltaTime);

	// Rally Here

	void FetchFriendsList(bool bForce);
	void FetchBlockedList(bool bForce);
	void OnFriendsListResponse(const TSharedPtr<const GetFriendsListType::Response>& Response, int32 Generation);
	void OnBlockedListResponse(const TSharedPtr<const GetBlockedListType::Response>& Response, int32 Generation);
	/** @brief Stores a relationship from an API response (status None removes it) and its ETag, if any. */
	void StoreRelationship(const FRHAPI_FriendRelationship& Relationship, const TOptional<FString>& ETag);
	/** @brief The relationship's ETag: cached, else fetched (unset if there is no relationship or the fetch failed). */
	TFuture<TOptional<FString>> GetRelationshipETagAsync(const FGuid& OtherPlayerUuid);

	void SendAddFriend(ERH_SocialActions Action, const FRH_SocialContactId& Id, int32 RetriesLeft, FRH_OnSocialActionCompleteDelegate OnComplete);
	void SendDeleteFriend(ERH_SocialActions Action, const FRH_SocialContactId& Id, int32 RetriesLeft, FRH_OnSocialActionCompleteDelegate OnComplete);
	void SendAddNotes(const FRH_SocialContactId& Id, const FString& Notes, int32 RetriesLeft, FRH_OnSocialActionCompleteDelegate OnComplete);
	void SendDeleteNotes(const FRH_SocialContactId& Id, int32 RetriesLeft, FRH_OnSocialActionCompleteDelegate OnComplete);
	void SendBlock(const FRH_SocialContactId& Id, FRH_OnSocialActionCompleteDelegate OnComplete);
	void SendUnblock(const FRH_SocialContactId& Id, FRH_OnSocialActionCompleteDelegate OnComplete);

	/**
	 * @brief Checks that Action is available for the contact under the scope and that the player is logged in. On refusal
	 * completes OnComplete with the reason and returns false. OutId is Id with the player UUID filled in from the
	 * directory when only a platform id was given.
	 */
	bool CheckAction(ERH_SocialActions Action, const FRH_SocialContactId& Id, const FRH_OnSocialActionCompleteDelegate& OnComplete, FRH_SocialContactId& OutId) const;
	/** @brief The contact for Id as the scope shows it, or a contact with no relationship (blocks still applied) if there is none. */
	FRH_SocialContact MakeContactForId(const FRH_SocialContactId& Id) const;
	/** @brief Id with the player UUID filled in from the directory when only a platform id is set. */
	FRH_SocialContactId ResolveId(const FRH_SocialContactId& Id) const;
	/** @brief Binds OnDataChanged of the directory handles of Rally Here contacts and fetches names of new ones. */
	void BindContactPlayers();
	/** @brief Unbinds every bound handle. */
	void UnbindContactPlayers();

	/** @brief Binds the V1 notification stream for "friends" and "blocked", if it exists. */
	void BindNotifications();
	void UnbindNotifications();
	void HandleNotification(const FRHAPI_Notification& Notification, const FString& APIName, const TArray<FString>& APIParams);
	void HandleRoutedNotification(URH_PlayerInfoV2* Player, const FRHAPI_Notification& Notification, const FRH_NotificationRoute& Route);
	bool HasBoundNotifications() const { return BoundNotifications.IsValid() || BoundNotificationsV2.IsValid(); }

	// Platform

	void BindPlatform();
	void UnbindPlatform();
	void OnOSSReadFriendsListComplete(int32 LocalUserNum, bool bWasSuccessful, const FString& ListName, const FString& ErrorStr);
	void OnOSSQueryBlockedPlayersComplete(const FUniqueNetId& UserId, bool bWasSuccessful, const FString& ErrorStr);
	void OnOSSFriendsChanged();
	void OnOSSBlockListChanged(int32 LocalUserNum, const FString& ListName);
	void OnOSSPresenceReceived(const FUniqueNetId& UserId, const TSharedRef<FOnlineUserPresence>& Presence);
	/** @brief Copies the OSS friends list into PlatformEntries (keeps block flags). */
	void ReadPlatformFriendsFromOSS();
	/** @brief Copies the OSS block list into PlatformEntries. */
	void ReadPlatformBlocksFromOSS();
	/** @brief Looks up the Rally Here players of platform ids the directory does not know yet. */
	void LinkPlatformIds();

	// Cross-play

	void HandleCrossplaySettingChanged();

	// Contacts

	/** @brief Queues a rebuild and OnContactsChanged for the next tick. */
	void MarkDirty();
	bool OnDirtyTick(float DeltaTime);
	/** @brief Merges both sources into AllContacts, filters VisibleContacts and updates the directory watch. */
	void RebuildContacts();
	/** @brief The contact as the scope shows it; false if the scope hides it entirely. */
	bool FilterForScope(const FRH_SocialContact& Contact, FRH_SocialContact& OutContact) const;
	/** @brief Points the directory watch (and handle bindings) at the visible Rally Here contacts, or drops it when unwatched. */
	void UpdateDirectoryWatch();
	void OnPlayerDataChanged(URH_PlayerInfoV2* Player, ERH_PlayerDataKinds Kinds);

	// Config

	/** @brief Scope when no override or cross-play rule applies. */
	UPROPERTY(Config, EditAnywhere, Category = "Friends V2")
	ERH_SocialScope DefaultScope = ERH_SocialScope::Merged;

	/** @brief Use PlatformOnly when the login OSS answered that the user may not cross-play. */
	UPROPERTY(Config, EditAnywhere, Category = "Friends V2")
	bool bPlatformOnlyWhenCrossplayDenied = true;

	/** @brief Scope per login platform; wins over the cross-play rule and DefaultScope. */
	UPROPERTY(Config, EditAnywhere, Category = "Friends V2")
	TMap<ERHAPI_Platform, ERH_SocialScope> PlatformScopeOverrides;

	/** @brief Read friends and blocks from the login online subsystem. */
	UPROPERTY(Config, EditAnywhere, Category = "Friends V2")
	bool bUsePlatformFriends = true;

	/** @brief OSS friends list name. */
	UPROPERTY(Config, EditAnywhere, Category = "Friends V2")
	FString PlatformFriendsListName = TEXT("Default");

	/** @brief Seconds between Rally Here list polls when there is no notification stream (zero: no polling). */
	UPROPERTY(Config, EditAnywhere, Category = "Friends V2")
	float RallyHerePollIntervalSeconds = 30.0f;

	/** @brief Seconds between Rally Here list polls while notifications drive refreshes (zero: none). */
	UPROPERTY(Config, EditAnywhere, Category = "Friends V2")
	float RallyHereFallbackPollIntervalSeconds = 300.0f;

	/** @brief Seconds between platform list refreshes while the contacts are watched (zero: only on platform events). */
	UPROPERTY(Config, EditAnywhere, Category = "Friends V2")
	float PlatformRefreshIntervalSeconds = 60.0f;

	/** @brief Seconds between checks of watchers and polls. */
	UPROPERTY(Config, EditAnywhere, Category = "Friends V2")
	float TickIntervalSeconds = 1.0f;

	/** @brief Page size of the Rally Here list calls (one page is read). */
	UPROPERTY(Config, EditAnywhere, Category = "Friends V2")
	int32 ListPageLimit = 10000;

	/** @brief Retries of a write that fails its ETag check (412). */
	UPROPERTY(Config, EditAnywhere, Category = "Friends V2")
	int32 ETagRetryCount = 1;

	// State

	/** @brief The scope in effect. */
	UPROPERTY(Transient, VisibleInstanceOnly, Category = "Friends V2")
	ERH_SocialScope CurrentScope = ERH_SocialScope::Merged;

	/** @brief Every contact, both sources merged. */
	UPROPERTY(Transient, VisibleInstanceOnly, Category = "Friends V2")
	TArray<FRH_SocialContact> AllContacts;

	/** @brief The contacts the scope shows. */
	UPROPERTY(Transient, VisibleInstanceOnly, Category = "Friends V2")
	TArray<FRH_SocialContact> VisibleContacts;

	/** @brief Rally Here relationships by other player. */
	TMap<FGuid, FRHAPI_FriendRelationship> RallyHereFriends;
	/** @brief ETags of single relationships (from relationship reads and writes). */
	TMap<FGuid, FString> RallyHereRelationshipETags;
	/** @brief Rally Here blocks by blocked player. */
	TMap<FGuid, FRHAPI_BlockedPlayer> RallyHereBlocked;
	FString FriendsListETag;
	FString BlockedListETag;
	bool bFriendsListInFlight = false;
	bool bBlockedListInFlight = false;
	double LastRallyHereRefreshTime = 0.0;

	/** @brief Platform friends and blocks by platform user id. */
	TMap<FString, FRH_PlatformSocialEntry> PlatformEntries;
	/** @brief Platform of PlatformEntries. */
	ERHAPI_Platform PlatformEntriesPlatform = ERHAPI_Platform::Anon;
	/** @brief Platform ids already looked up (found or not); cleared on user change. */
	TSet<FString> LookedUpPlatformIds;
	double LastPlatformRefreshTime = 0.0;

	/** @brief Login generation; responses from an earlier login are dropped. */
	int32 UserGeneration = 0;
	/** @brief The player the state belongs to. */
	FGuid LocalPlayerUuid;

	/** @brief True once the login OSS answered the cross-play privilege check for this login. */
	bool bCrossplayAnswered = false;

	/** @brief Live and dead watchers; dead ones are dropped at the next tick. */
	TArray<TWeakObjectPtr<const UObject>> Watchers;
	/** @brief Players watched in the directory (owner: this subsystem). */
	TSet<FGuid> DirectoryWatchedPlayers;
	/** @brief Handles whose OnDataChanged is bound. */
	TArray<TWeakObjectPtr<URH_PlayerInfoV2>> BoundPlayers;
	/** @brief True once the missing directory was logged. */
	mutable bool bLoggedNoDirectory = false;

	/** @brief Notification stream bound for "friends" and "blocked". */
	TWeakObjectPtr<URH_PlayerNotifications> BoundNotifications;
	/** @brief V2 notification stream bound for "friends" and "blocked" (preferred over V1 when the directory streams). */
	TWeakObjectPtr<URH_PlayerNotificationsV2> BoundNotificationsV2;

	/** @brief OSS bindings (made on the login OSS for BoundOSSLocalUserNum). */
	FName BoundOSSName;
	int32 BoundOSSLocalUserNum = INDEX_NONE;
	FDelegateHandle OSSFriendsChangeHandle;
	FDelegateHandle OSSBlockListChangeHandle;
	FDelegateHandle OSSQueryBlockedHandle;
	FDelegateHandle OSSPresenceHandle;
	FDelegateHandle CrossplayChangedHandle;

	FTSTicker::FDelegateHandle TickerHandle;
	FTSTicker::FDelegateHandle DirtyTickerHandle;
};

/** @} */
