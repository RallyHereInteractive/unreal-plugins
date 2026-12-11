// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "CoreMinimal.h"
#include "JoinTokenPublicKey.h"

#include "RH_JoinToken.generated.h"

/** @defgroup JoinToken RallyHere Join Tokens
 *  @{
 */

/**
 * @brief Result of checking an instance join token.
 * A join token is a short-lived token that session-api signs for one player and one instance. The player sends it to the host
 * when connecting, and the host checks it with the environment's public keys, without calling the backend.
 */
UENUM(BlueprintType)
enum class ERH_JoinTokenResult : uint8
{
	/** The token is valid for this instance */
	Valid,
	/** No token was sent */
	Missing,
	/** The token could not be read */
	Malformed,
	/** The token uses an algorithm that the key it names does not, or one this host does not support */
	UnsupportedAlgorithm,
	/** The token names a key that is not in the environment's list */
	UnknownKey,
	/** The signature does not match */
	BadSignature,
	/** The token is not a join token */
	WrongType,
	/** The token was issued by another environment */
	WrongIssuer,
	/** The token has expired, or is not valid yet */
	Expired,
	/** The token is for another instance */
	WrongInstance,
	/** The token is for another session */
	WrongSession,
	/** The token is for a different player than the one connecting */
	WrongPlayer,
};

/** @brief The values a host reads from a valid join token. */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_JoinTokenClaims
{
	GENERATED_BODY()

	/** @brief The player the token was issued to (sub) */
	UPROPERTY(BlueprintReadOnly, Category = "Session|JoinToken")
	FGuid PlayerUuid;

	/** @brief The session the token was issued for */
	UPROPERTY(BlueprintReadOnly, Category = "Session|JoinToken")
	FString SessionId;

	/** @brief The instance the token was issued for */
	UPROPERTY(BlueprintReadOnly, Category = "Session|JoinToken")
	FString InstanceId;

	/** @brief The player's team in the session when the token was issued */
	UPROPERTY(BlueprintReadOnly, Category = "Session|JoinToken")
	int32 TeamId = 0;

	/** @brief The platform the player logged in with */
	UPROPERTY(BlueprintReadOnly, Category = "Session|JoinToken")
	FString Platform;

	/** @brief The player's user ID on that platform */
	UPROPERTY(BlueprintReadOnly, Category = "Session|JoinToken")
	FString PlatformUserId;

	/** @brief The platform environment the player logged in to, if the platform has one */
	UPROPERTY(BlueprintReadOnly, Category = "Session|JoinToken")
	FString PlatformEnvironment;

	/** @brief The player's display name, if they have one */
	UPROPERTY(BlueprintReadOnly, Category = "Session|JoinToken")
	FString DisplayName;

	/** @brief Unique ID of the token (jti) */
	UPROPERTY(BlueprintReadOnly, Category = "Session|JoinToken")
	FString TokenId;

	/** @brief When the token expires */
	UPROPERTY(BlueprintReadOnly, Category = "Session|JoinToken")
	FDateTime ExpiresAt;
};

/** @brief What a host expects of a join token. */
struct RALLYHEREINTEGRATION_API FRH_JoinTokenExpectations
{
	/** @brief Issuer of the host's own access token, which comes from the same environment */
	FString Issuer;
	/** @brief The host's session */
	FString SessionId;
	/** @brief The host's instance */
	FString InstanceId;
	/** @brief The player the connection claims to be, if it says. Checked against the token when valid */
	FGuid ClaimedPlayerUuid;
	/** @brief The current time, from the server time when it is known */
	FDateTime Now;
	/** @brief How far the host's clock may be from the issuer's */
	FTimespan ClockTolerance = FTimespan::FromSeconds(30);
};

/**
 * @brief The public keys a host checks join tokens with.
 * Every key listed by the environment is accepted, chosen by the token's key ID. The algorithm comes from the key, never from the
 * token. Keys of a type this version does not support are ignored.
 */
class RALLYHEREINTEGRATION_API FRH_JoinTokenKeys
{
public:
	/** @brief Replace the keys with the environment's current list */
	void SetKeys(const TArray<FRHAPI_JoinTokenPublicKey>& InKeys);
	/** @brief Whether a key list has been loaded, even an empty one */
	bool HasLoaded() const { return bLoaded; }
	/** @brief Number of usable keys */
	int32 Num() const { return Keys.Num(); }
	/** @brief Whether a key with this ID is usable */
	bool HasKey(const FString& KeyId) const { return Keys.Contains(KeyId); }
	/** @brief Forget the keys, for example when the host stops hosting */
	void Reset() { Keys.Reset(); bLoaded = false; }

	/**
	 * @brief Check a join token.
	 * @param [in] Token The token as the client sent it
	 * @param [in] Expected What the token must match
	 * @param [out] OutClaims The token's values, filled in when it is valid
	 * @param [out] OutKeyId The key ID the token names, when it could be read
	 * @return Valid, or the first reason the token was refused
	 */
	ERH_JoinTokenResult Verify(const FString& Token, const FRH_JoinTokenExpectations& Expected, FRH_JoinTokenClaims& OutClaims, FString& OutKeyId) const;

private:
	/** Ed25519 public keys by key ID */
	TMap<FString, TArray<uint8>> Keys;
	bool bLoaded = false;
};

namespace RH_JoinToken
{
	/** @brief Header value marking a token as a join token */
	static constexpr auto TokenType = TEXT("rh-join+jwt");
	/** @brief Login option the client sends its join token in */
	static constexpr auto LoginOptionName = TEXT("RHJoinToken");

	/** @brief Short name for a result, used as the reject reason, such as join_token_expired */
	RALLYHEREINTEGRATION_API FString GetRejectReason(ERH_JoinTokenResult Result);

	/** @brief Decode base64url without padding, as JWTs use */
	RALLYHEREINTEGRATION_API bool Base64UrlDecode(const FString& Source, TArray<uint8>& OutBytes);

	/** @brief Read the issuer (iss) from a JWT access token, without checking it */
	RALLYHEREINTEGRATION_API FString GetIssuerFromAccessToken(const FString& AccessToken);

	/** @brief Whether this platform can check join tokens */
	RALLYHEREINTEGRATION_API bool IsSupported();

	/**
	 * @brief Check an Ed25519 signature.
	 * @param [in] PublicKey The 32 byte public key
	 * @param [in] Signature The 64 byte signature
	 * @param [in] Message The signed bytes
	 */
	RALLYHEREINTEGRATION_API bool VerifyEd25519(TArrayView<const uint8> PublicKey, TArrayView<const uint8> Signature, TArrayView<const uint8> Message);

	/** @brief Remove join and security tokens from a login URL, so it can be logged */
	RALLYHEREINTEGRATION_API FString RemoveTokensFromURL(const FString& URL);
}

/** @} */
