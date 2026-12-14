// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "Misc/Guid.h"
#include "UObject/Class.h"
#include "RH_Common.h"
#include "Common/RH_AsyncWeb.h"
#include "FriendRelationship.h"
#include "BlockedPlayer.h"
#include "Platform.h"

#include "RH_SocialTypes.generated.h"

/** @defgroup FriendsV2 RallyHere Friends V2
 *  @{
 */

/**
 * @brief Which friend sources the social list shows and acts on.
 * Blocks from both sources always apply, whatever the scope.
 */
UENUM(BlueprintType)
enum class ERH_SocialScope : uint8
{
	/** Rally Here and platform relationships, merged into one contact per player */
	Merged,
	/** Only the relationships of the platform the local player logged in with */
	PlatformOnly,
	/** Only Rally Here relationships */
	RallyHereOnly,
};

/**
 * @brief The Rally Here relationship of the local player with a contact.
 */
UENUM(BlueprintType)
enum class ERH_RallyHereRelationship : uint8
{
	/** No Rally Here relationship */
	None,
	/** Friends */
	Friend,
	/** The contact sent the local player a friend request */
	PendingIncoming,
	/** The local player sent the contact a friend request (also shown while a request was declined by the other) */
	PendingOutgoing,
};

/**
 * @brief The platform relationship of the local player with a contact (from the login online subsystem).
 */
UENUM(BlueprintType)
enum class ERH_PlatformRelationship : uint8
{
	/** No platform relationship */
	None,
	/** Platform friends */
	Friend,
	/** The contact invited the local player on the platform */
	PendingIncoming,
	/** The local player invited the contact on the platform */
	PendingOutgoing,
	/** The platform suggests the contact as a friend */
	Suggested,
};

/**
 * @brief Actions on a contact. Bit flags; GetAvailableActions returns the set the scope and relationship allow.
 * Not BlueprintType (Blueprint enums must be uint8 and there are more than eight actions): Blueprints see it as an int32
 * bitmask with BitmaskEnum = "/Script/RallyHereIntegration.ERH_SocialActions".
 */
UENUM(Meta = (Bitflags, UseEnumValuesAsMaskValuesInEditor = "true"))
enum class ERH_SocialActions : uint32
{
	None = 0 UMETA(Hidden),
	/** Send a Rally Here friend request */
	AddFriend = 1 << 0,
	/** Accept an incoming Rally Here friend request */
	AcceptRequest = 1 << 1,
	/** Reject an incoming Rally Here friend request */
	RejectRequest = 1 << 2,
	/** Cancel an outgoing Rally Here friend request */
	CancelRequest = 1 << 3,
	/** End a Rally Here friendship */
	RemoveFriend = 1 << 4,
	/** Block the player on Rally Here */
	Block = 1 << 5,
	/** Lift a Rally Here block (platform blocks are lifted on the platform) */
	Unblock = 1 << 6,
	/** Set or clear the notes on a Rally Here relationship */
	SetNotes = 1 << 7,
	/** The contact can be invited to a party (a Rally Here player, not blocked, a friend in scope); the party system decides the rest */
	InviteToParty = 1 << 8,
	/** Open the contact's profile in the platform UI */
	ViewPlatformProfile = 1 << 9,
	/** Every action */
	All = 0x03FF UMETA(Hidden),
};
ENUM_CLASS_FLAGS(ERH_SocialActions);

namespace RH_Social
{
	/** Converts a Blueprint bitmask to actions, dropping unknown bits */
	FORCEINLINE ERH_SocialActions ActionsFromMask(int32 Mask) { return static_cast<ERH_SocialActions>(static_cast<uint32>(Mask)) & ERH_SocialActions::All; }
	/** Converts actions to a Blueprint bitmask */
	FORCEINLINE int32 ActionsToMask(ERH_SocialActions Actions) { return static_cast<int32>(static_cast<uint32>(Actions)); }
	/** Names of the actions set, separated by '|', for logs and errors */
	RALLYHEREINTEGRATION_API FString ActionsToString(ERH_SocialActions Actions);
}

/**
 * @brief Identifies a contact: by Rally Here player UUID, by platform user id, or both.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_SocialContactId
{
	GENERATED_BODY()

	/** @brief The Rally Here player, if known (platform contacts get one once the directory links their platform id). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Friends V2")
	FGuid PlayerUuid;

	/** @brief The user id on Platform, if the contact is known on a platform. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Friends V2")
	FString PlatformUserId;

	/** @brief The platform of PlatformUserId. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Friends V2")
	ERHAPI_Platform Platform = ERHAPI_Platform::Anon;

	FRH_SocialContactId() = default;
	explicit FRH_SocialContactId(const FGuid& InPlayerUuid) : PlayerUuid(InPlayerUuid) {}
	explicit FRH_SocialContactId(const FRH_PlayerPlatformId& InPlatformId) : PlatformUserId(InPlatformId.UserId), Platform(InPlatformId.PlatformType) {}

	/** @brief True if the id names a player or a platform user. */
	bool IsValid() const { return PlayerUuid.IsValid() || !PlatformUserId.IsEmpty(); }
	/** @brief True if a platform user id is set. */
	bool HasPlatformId() const { return !PlatformUserId.IsEmpty(); }
	/** @brief The platform id as the SDK's common type. */
	FRH_PlayerPlatformId GetPlatformId() const { return FRH_PlayerPlatformId(PlatformUserId, Platform); }

	/** @brief True if both ids name the same player: the same UUID, or the same platform id. */
	bool Matches(const FRH_SocialContactId& Other) const
	{
		if (PlayerUuid.IsValid() && Other.PlayerUuid.IsValid())
		{
			return PlayerUuid == Other.PlayerUuid;
		}
		return HasPlatformId() && Other.HasPlatformId() && Platform == Other.Platform && PlatformUserId == Other.PlatformUserId;
	}

	FString ToString() const
	{
		return FString::Printf(TEXT("%s/%s:%s"), *PlayerUuid.ToString(EGuidFormats::DigitsWithHyphensLower), *UEnum::GetValueAsString(Platform), *PlatformUserId);
	}
};

/**
 * @brief One player the local player has a relationship with, from either source. Rally Here data is the generated
 * API model; the platform part is what the online subsystem reports. A contact read through GetContacts is already
 * filtered by the scope: relationships of a source outside the scope read as None.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_SocialContact
{
	GENERATED_BODY()

	/** @brief Who the contact is. */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2")
	FRH_SocialContactId Id;

	// Rally Here

	/** @brief The Rally Here relationship. */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2|Rally Here")
	ERH_RallyHereRelationship RallyHereRelationship = ERH_RallyHereRelationship::None;

	/** @brief The Rally Here relationship as the API reports it (status, notes, last modified). Default unless RallyHereRelationship is set. */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2|Rally Here")
	FRHAPI_FriendRelationship RallyHereFriendship;

	/** @brief True if the local player blocked the contact on Rally Here. */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2|Rally Here")
	bool bRallyHereBlocked = false;

	/** @brief The Rally Here block as the API reports it. Default unless bRallyHereBlocked. */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2|Rally Here")
	FRHAPI_BlockedPlayer RallyHereBlock;

	// Platform

	/** @brief The platform relationship. */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2|Platform")
	ERH_PlatformRelationship PlatformRelationship = ERH_PlatformRelationship::None;

	/** @brief True if the local player blocked the contact on the platform. */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2|Platform")
	bool bPlatformBlocked = false;

	/** @brief The name the platform shows for the contact (empty if the platform did not give one). */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2|Platform")
	FString PlatformDisplayName;

	/** @brief Online on the platform. */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2|Platform")
	bool bPlatformOnline = false;

	/** @brief Playing this game, per the platform. */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2|Platform")
	bool bPlatformPlayingThisGame = false;

	/** @brief The platform's rich presence text. */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2|Platform")
	FString PlatformStatus;

	// Combined

	/** @brief Blocked by either source. Blocks always apply, whatever the scope. */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2")
	bool bBlocked = false;

	/** @brief True if the contact is a friend in either source (after scope filtering). */
	bool IsFriend() const { return RallyHereRelationship == ERH_RallyHereRelationship::Friend || PlatformRelationship == ERH_PlatformRelationship::Friend; }
	/** @brief True if the contact has any relationship or block. */
	bool HasAnyRelationship() const { return RallyHereRelationship != ERH_RallyHereRelationship::None || PlatformRelationship != ERH_PlatformRelationship::None || bBlocked; }
	/** @brief The notes on the Rally Here relationship (empty if none). */
	const FString& GetNotes() const { return RallyHereFriendship.GetNotes(); }
};

/**
 * @brief The outcome of a social action.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_SocialActionResult
{
	GENERATED_BODY()

	/** @brief Whether the action succeeded. */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2")
	bool bSuccess = false;

	/** @brief The action (one ERH_SocialActions bit). */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2", Meta = (Bitmask, BitmaskEnum = "/Script/RallyHereIntegration.ERH_SocialActions"))
	int32 Action = 0;

	/** @brief The contact acted on. */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2")
	FRH_SocialContactId ContactId;

	/** @brief Error of the failed call, if the failure came from the API. */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2")
	FRH_ErrorInfo ErrorInfo;

	/** @brief Description of the failure (also set when the action was refused before any call). */
	UPROPERTY(BlueprintReadOnly, Category = "Friends V2")
	FString ErrorMessage;

	ERH_SocialActions GetAction() const { return RH_Social::ActionsFromMask(Action); }

	static FRH_SocialActionResult Make(ERH_SocialActions InAction, const FRH_SocialContactId& InId, bool bInSuccess, const FString& InMessage = FString(), const FRH_ErrorInfo& InErrorInfo = FRH_ErrorInfo())
	{
		FRH_SocialActionResult Result;
		Result.bSuccess = bInSuccess;
		Result.Action = RH_Social::ActionsToMask(InAction);
		Result.ContactId = InId;
		Result.ErrorInfo = InErrorInfo;
		Result.ErrorMessage = InMessage;
		return Result;
	}
};

/** Completion of a social action. Can run before the action call returns (for example when it is refused). */
DECLARE_DELEGATE_OneParam(FRH_OnSocialActionCompleteDelegate, const FRH_SocialActionResult& /*Result*/);
/** Completion of a social action (Blueprint). */
DECLARE_DYNAMIC_DELEGATE_OneParam(FRH_OnSocialActionCompleteDynamicDelegate, const FRH_SocialActionResult&, Result);

/** @} */
