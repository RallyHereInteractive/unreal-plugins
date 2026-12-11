// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_JoinToken.h"
#include "Common/RH_Logging.h"
#include "Misc/Base64.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if RH_WITH_JOIN_TOKEN_CRYPTO
#define UI UI_ST
THIRD_PARTY_INCLUDES_START
#include <openssl/evp.h>
THIRD_PARTY_INCLUDES_END
#undef UI
#endif

namespace
{
	// The only algorithm this version supports, and the key type and curve that carry it
	constexpr auto EdDSA = TEXT("EdDSA");
	constexpr auto OctetKeyPair = TEXT("OKP");
	constexpr auto Ed25519 = TEXT("Ed25519");
	constexpr int32 Ed25519KeySize = 32;
	constexpr int32 Ed25519SignatureSize = 64;

	// Far longer than any join token, so a client can't make the host decode something huge
	constexpr int32 MaxTokenLength = 8192;

	TSharedPtr<FJsonObject> ParseJsonPart(const FString& Part)
	{
		TArray<uint8> Bytes;
		if (!RH_JoinToken::Base64UrlDecode(Part, Bytes))
		{
			return nullptr;
		}

		FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), Bytes.Num());
		const FString Json(Converted.Length(), Converted.Get());

		TSharedPtr<FJsonObject> Object;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
		if (!FJsonSerializer::Deserialize(Reader, Object))
		{
			return nullptr;
		}
		return Object;
	}

	FString GetStringField(const TSharedPtr<FJsonObject>& Object, const TCHAR* Name)
	{
		FString Value;
		Object->TryGetStringField(Name, Value);
		return Value;
	}
}

///////////////////////////////////////////////////////////////////////////////

void FRH_JoinTokenKeys::SetKeys(const TArray<FRHAPI_JoinTokenPublicKey>& InKeys)
{
	TMap<FString, TArray<uint8>> NewKeys;
	for (const FRHAPI_JoinTokenPublicKey& Key : InKeys)
	{
		// Ignore keys of other types instead of refusing the list, so the environment can add them without breaking older hosts
		if (Key.GetKty() != OctetKeyPair || Key.GetCrv(FString()) != Ed25519)
		{
			UE_LOG(LogRallyHereIntegration, Verbose, TEXT("Ignoring join token key %s of type %s"), *Key.GetKid(), *Key.GetKty());
			continue;
		}

		TArray<uint8> PublicKey;
		if (!RH_JoinToken::Base64UrlDecode(Key.GetX(FString()), PublicKey) || PublicKey.Num() != Ed25519KeySize)
		{
			UE_LOG(LogRallyHereIntegration, Warning, TEXT("Ignoring join token key %s, which could not be read"), *Key.GetKid());
			continue;
		}

		NewKeys.Add(Key.GetKid(), MoveTemp(PublicKey));
	}

	Keys = MoveTemp(NewKeys);
	bLoaded = true;
}

ERH_JoinTokenResult FRH_JoinTokenKeys::Verify(const FString& Token, const FRH_JoinTokenExpectations& Expected, FRH_JoinTokenClaims& OutClaims, FString& OutKeyId) const
{
	OutClaims = FRH_JoinTokenClaims();
	OutKeyId.Empty();

	if (Token.IsEmpty())
	{
		return ERH_JoinTokenResult::Missing;
	}
	if (Token.Len() > MaxTokenLength)
	{
		return ERH_JoinTokenResult::Malformed;
	}

	TArray<FString> Parts;
	if (Token.ParseIntoArray(Parts, TEXT("."), false) != 3 || Parts[0].IsEmpty() || Parts[1].IsEmpty() || Parts[2].IsEmpty())
	{
		return ERH_JoinTokenResult::Malformed;
	}

	const TSharedPtr<FJsonObject> Header = ParseJsonPart(Parts[0]);
	if (!Header.IsValid())
	{
		return ERH_JoinTokenResult::Malformed;
	}

	OutKeyId = GetStringField(Header, TEXT("kid"));
	const TArray<uint8>* PublicKey = Keys.Find(OutKeyId);
	if (PublicKey == nullptr)
	{
		return ERH_JoinTokenResult::UnknownKey;
	}

	// Every usable key is Ed25519, so EdDSA is the only algorithm a token may name. The header can't choose another
	if (GetStringField(Header, TEXT("alg")) != EdDSA)
	{
		return ERH_JoinTokenResult::UnsupportedAlgorithm;
	}

	TArray<uint8> Signature;
	if (!RH_JoinToken::Base64UrlDecode(Parts[2], Signature))
	{
		return ERH_JoinTokenResult::Malformed;
	}

	// The signed bytes are the first two parts as sent, including the dot between them
	const FString SignedPart = Parts[0] + TEXT(".") + Parts[1];
	const FTCHARToUTF8 SignedBytes(*SignedPart, SignedPart.Len());
	if (!RH_JoinToken::VerifyEd25519(*PublicKey, Signature, TArrayView<const uint8>(reinterpret_cast<const uint8*>(SignedBytes.Get()), SignedBytes.Length())))
	{
		return ERH_JoinTokenResult::BadSignature;
	}

	// Only now is the content trusted
	if (GetStringField(Header, TEXT("typ")) != RH_JoinToken::TokenType)
	{
		return ERH_JoinTokenResult::WrongType;
	}

	const TSharedPtr<FJsonObject> Claims = ParseJsonPart(Parts[1]);
	if (!Claims.IsValid())
	{
		return ERH_JoinTokenResult::Malformed;
	}

	if (Expected.Issuer.IsEmpty() || GetStringField(Claims, TEXT("iss")) != Expected.Issuer)
	{
		return ERH_JoinTokenResult::WrongIssuer;
	}

	int64 ExpiresAt = 0;
	if (!Claims->TryGetNumberField(TEXT("exp"), ExpiresAt))
	{
		return ERH_JoinTokenResult::Malformed;
	}
	const int64 Now = Expected.Now.ToUnixTimestamp();
	const int64 Tolerance = static_cast<int64>(Expected.ClockTolerance.GetTotalSeconds());
	if (Now > ExpiresAt + Tolerance)
	{
		return ERH_JoinTokenResult::Expired;
	}
	int64 NotBefore = 0;
	if (Claims->TryGetNumberField(TEXT("nbf"), NotBefore) && Now + Tolerance < NotBefore)
	{
		return ERH_JoinTokenResult::Expired;
	}

	// The token names its instance twice: as the audience, and for the game to read
	const FString InstanceId = GetStringField(Claims, TEXT("instance_id"));
	if (Expected.InstanceId.IsEmpty() || GetStringField(Claims, TEXT("aud")) != Expected.InstanceId || InstanceId != Expected.InstanceId)
	{
		return ERH_JoinTokenResult::WrongInstance;
	}

	const FString SessionId = GetStringField(Claims, TEXT("session_id"));
	if (Expected.SessionId.IsEmpty() || SessionId != Expected.SessionId)
	{
		return ERH_JoinTokenResult::WrongSession;
	}

	FGuid PlayerUuid;
	if (!FGuid::Parse(GetStringField(Claims, TEXT("sub")), PlayerUuid) || !PlayerUuid.IsValid())
	{
		return ERH_JoinTokenResult::Malformed;
	}
	if (Expected.ClaimedPlayerUuid.IsValid() && Expected.ClaimedPlayerUuid != PlayerUuid)
	{
		return ERH_JoinTokenResult::WrongPlayer;
	}

	OutClaims.PlayerUuid = PlayerUuid;
	OutClaims.SessionId = SessionId;
	OutClaims.InstanceId = InstanceId;
	Claims->TryGetNumberField(TEXT("team_id"), OutClaims.TeamId);
	OutClaims.Platform = GetStringField(Claims, TEXT("platform"));
	OutClaims.PlatformUserId = GetStringField(Claims, TEXT("platform_user_id"));
	OutClaims.PlatformEnvironment = GetStringField(Claims, TEXT("platform_environment"));
	OutClaims.DisplayName = GetStringField(Claims, TEXT("display_name"));
	OutClaims.TokenId = GetStringField(Claims, TEXT("jti"));
	OutClaims.ExpiresAt = FDateTime::FromUnixTimestamp(ExpiresAt);
	return ERH_JoinTokenResult::Valid;
}

///////////////////////////////////////////////////////////////////////////////

FString RH_JoinToken::GetRejectReason(ERH_JoinTokenResult Result)
{
	switch (Result)
	{
	case ERH_JoinTokenResult::Valid: return TEXT("join_token_valid");
	case ERH_JoinTokenResult::Missing: return TEXT("join_token_missing");
	case ERH_JoinTokenResult::Malformed: return TEXT("join_token_malformed");
	case ERH_JoinTokenResult::UnsupportedAlgorithm: return TEXT("join_token_unsupported_algorithm");
	case ERH_JoinTokenResult::UnknownKey: return TEXT("join_token_unknown_key");
	case ERH_JoinTokenResult::BadSignature: return TEXT("join_token_bad_signature");
	case ERH_JoinTokenResult::WrongType: return TEXT("join_token_wrong_type");
	case ERH_JoinTokenResult::WrongIssuer: return TEXT("join_token_wrong_issuer");
	case ERH_JoinTokenResult::Expired: return TEXT("join_token_expired");
	case ERH_JoinTokenResult::WrongInstance: return TEXT("join_token_wrong_instance");
	case ERH_JoinTokenResult::WrongSession: return TEXT("join_token_wrong_session");
	case ERH_JoinTokenResult::WrongPlayer: return TEXT("join_token_wrong_player");
	}
	return TEXT("join_token_invalid");
}

bool RH_JoinToken::Base64UrlDecode(const FString& Source, TArray<uint8>& OutBytes)
{
	OutBytes.Reset();

	// Translate to standard base64 here, so this works on engine versions whose decoder has no URL-safe mode
	FString Standard;
	Standard.Reserve(Source.Len() + 3);
	for (const TCHAR Char : Source)
	{
		if (Char == TEXT('-'))
		{
			Standard.AppendChar(TEXT('+'));
		}
		else if (Char == TEXT('_'))
		{
			Standard.AppendChar(TEXT('/'));
		}
		else if (Char < 128 && FChar::IsAlnum(Char))
		{
			Standard.AppendChar(Char);
		}
		else
		{
			// Includes '+', '/' and '=', which are not base64url, and padding, which JWTs leave out
			return false;
		}
	}

	switch (Standard.Len() % 4)
	{
	case 0: break;
	case 2: Standard += TEXT("=="); break;
	case 3: Standard += TEXT("="); break;
	default: return false;
	}

	return FBase64::Decode(Standard, OutBytes);
}

FString RH_JoinToken::GetIssuerFromAccessToken(const FString& AccessToken)
{
	TArray<FString> Parts;
	if (AccessToken.ParseIntoArray(Parts, TEXT("."), false) != 3)
	{
		return FString();
	}

	const TSharedPtr<FJsonObject> Claims = ParseJsonPart(Parts[1]);
	return Claims.IsValid() ? GetStringField(Claims, TEXT("iss")) : FString();
}

bool RH_JoinToken::IsSupported()
{
	return RH_WITH_JOIN_TOKEN_CRYPTO != 0;
}

bool RH_JoinToken::VerifyEd25519(TArrayView<const uint8> PublicKey, TArrayView<const uint8> Signature, TArrayView<const uint8> Message)
{
#if RH_WITH_JOIN_TOKEN_CRYPTO
	if (PublicKey.Num() != Ed25519KeySize || Signature.Num() != Ed25519SignatureSize)
	{
		return false;
	}

	EVP_PKEY* Key = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, PublicKey.GetData(), PublicKey.Num());
	EVP_MD_CTX* Context = EVP_MD_CTX_new();

	bool bValid = false;
	if (Key != nullptr && Context != nullptr && EVP_DigestVerifyInit(Context, nullptr, nullptr, nullptr, Key) == 1)
	{
		bValid = EVP_DigestVerify(Context, Signature.GetData(), Signature.Num(), Message.GetData(), Message.Num()) == 1;
	}

	EVP_MD_CTX_free(Context);
	EVP_PKEY_free(Key);
	return bValid;
#else
	return false;
#endif
}

FString RH_JoinToken::RemoveTokensFromURL(const FString& URL)
{
	static const TCHAR* TokenOptions[] = { TEXT("RHJoinToken="), TEXT("RHSecurityToken=") };

	FString Result = URL;
	for (const TCHAR* Option : TokenOptions)
	{
		int32 SearchFrom = 0;
		for (;;)
		{
			const int32 Start = Result.Find(Option, ESearchCase::IgnoreCase, ESearchDir::FromStart, SearchFrom);
			if (Start == INDEX_NONE)
			{
				break;
			}

			const int32 ValueStart = Start + FCString::Strlen(Option);
			int32 ValueEnd = Result.Find(TEXT("?"), ESearchCase::CaseSensitive, ESearchDir::FromStart, ValueStart);
			if (ValueEnd == INDEX_NONE)
			{
				ValueEnd = Result.Len();
			}

			Result = Result.Left(ValueStart) + TEXT("[removed]") + Result.Mid(ValueEnd);
			SearchFrom = ValueStart;
		}
	}
	return Result;
}
