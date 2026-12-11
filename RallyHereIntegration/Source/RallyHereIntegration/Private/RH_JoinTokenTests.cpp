// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "RH_JoinToken.h"
#include "Misc/Base64.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace RHJoinTokenTests
{
	// A key made only for this test, and a token signed with it by jwcrypto, the library session-api signs with
	constexpr auto TestKeyId = TEXT("test-key-1");
	constexpr auto TestKeyX = TEXT("A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg");
	constexpr auto TestToken = TEXT("eyJhbGciOiJFZERTQSIsImtpZCI6InRlc3Qta2V5LTEiLCJ0eXAiOiJyaC1qb2luK2p3dCJ9.eyJhdWQiOiJpbnN0LTEiLCJkaXNwbGF5X25hbWUiOiJcdTAwZGNuXHUwMGVmY1x1MDBmOGRcdTAwZTkgXHU1NDBkXHU1MjRkIiwiZXhwIjoxODAwMDAwMTIwLCJpYXQiOjE4MDAwMDAwMDAsImluc3RhbmNlX2lkIjoiaW5zdC0xIiwiaXNzIjoidGVzdC5yYWxseS1oZXJlLmlvIiwianRpIjoiOGYwYTJiOGUtMWQ2Yy00YzU2LTlhOGUtMmI3ZDhmNmMxZTAxIiwibmJmIjoxODAwMDAwMDAwLCJwbGF0Zm9ybSI6IkFub24iLCJwbGF0Zm9ybV91c2VyX2lkIjoiYWJjIiwic2Vzc2lvbl9pZCI6InNlc3MtMSIsInN1YiI6IjZhMWYzYzJlLThiNGQtNGU1Zi05YTFiLTJjM2Q0ZTVmNmE3YiIsInRlYW1faWQiOjF9.b2AmniRAOfEihTADKUF5jSp0yzud_A2fOELHzq4v7WruWGzR9dSR-i4OCyeR9y6F2Ym7veWjePu4j-rwv62DCg");
	// The same claims with the header type JWT
	constexpr auto WrongTypeToken = TEXT("eyJhbGciOiJFZERTQSIsImtpZCI6InRlc3Qta2V5LTEiLCJ0eXAiOiJKV1QifQ.eyJhdWQiOiJpbnN0LTEiLCJkaXNwbGF5X25hbWUiOiJcdTAwZGNuXHUwMGVmY1x1MDBmOGRcdTAwZTkgXHU1NDBkXHU1MjRkIiwiZXhwIjoxODAwMDAwMTIwLCJpYXQiOjE4MDAwMDAwMDAsImluc3RhbmNlX2lkIjoiaW5zdC0xIiwiaXNzIjoidGVzdC5yYWxseS1oZXJlLmlvIiwianRpIjoiOGYwYTJiOGUtMWQ2Yy00YzU2LTlhOGUtMmI3ZDhmNmMxZTAxIiwibmJmIjoxODAwMDAwMDAwLCJwbGF0Zm9ybSI6IkFub24iLCJwbGF0Zm9ybV91c2VyX2lkIjoiYWJjIiwic2Vzc2lvbl9pZCI6InNlc3MtMSIsInN1YiI6IjZhMWYzYzJlLThiNGQtNGU1Zi05YTFiLTJjM2Q0ZTVmNmE3YiIsInRlYW1faWQiOjF9.LRJsOzm2k1QsnRhFeSO7XX-YBhRQaZYYnMRrM2lvnR3-8you6vlE8NUCIKa_C9KOc3CeqdaW86Q7NslINlO7Dg");
	constexpr auto TestPlayer = TEXT("6a1f3c2e-8b4d-4e5f-9a1b-2c3d4e5f6a7b");
	constexpr int64 TestIssuedAt = 1800000000;

	TArray<uint8> Hex(const TCHAR* Text)
	{
		TArray<uint8> Bytes;
		Bytes.SetNumUninitialized(FCString::Strlen(Text) / 2);
		HexToBytes(FString(Text), Bytes.GetData());
		return Bytes;
	}

	FRHAPI_JoinTokenPublicKey MakeKey(const FString& KeyId, const FString& Type, const FString& Curve, const FString& X)
	{
		FRHAPI_JoinTokenPublicKey Key;
		Key.SetKid(KeyId);
		Key.SetKty(Type);
		if (!Curve.IsEmpty())
		{
			Key.SetCrv(Curve);
		}
		if (!X.IsEmpty())
		{
			Key.SetX(X);
		}
		return Key;
	}

	FRH_JoinTokenKeys MakeKeys()
	{
		FRH_JoinTokenKeys Keys;
		Keys.SetKeys({
			// A key type this version does not support is ignored, not an error
			MakeKey(TEXT("rsa-key"), TEXT("RSA"), FString(), FString()),
			MakeKey(TestKeyId, TEXT("OKP"), TEXT("Ed25519"), TestKeyX),
		});
		return Keys;
	}

	FRH_JoinTokenExpectations MakeExpectations()
	{
		FRH_JoinTokenExpectations Expected;
		Expected.Issuer = TEXT("test.rally-here.io");
		Expected.SessionId = TEXT("sess-1");
		Expected.InstanceId = TEXT("inst-1");
		Expected.Now = FDateTime::FromUnixTimestamp(TestIssuedAt + 10);
		return Expected;
	}

	FString ReplacePart(const FString& Token, int32 Index, const FString& NewPart)
	{
		TArray<FString> Parts;
		Token.ParseIntoArray(Parts, TEXT("."), false);
		Parts[Index] = NewPart;
		return FString::Join(Parts, TEXT("."));
	}

	FString Base64UrlEncode(const FString& Text)
	{
		const FTCHARToUTF8 Utf8(*Text);
		FString Encoded = FBase64::Encode(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		Encoded.ReplaceInline(TEXT("+"), TEXT("-"));
		Encoded.ReplaceInline(TEXT("/"), TEXT("_"));
		Encoded.ReplaceInline(TEXT("="), TEXT(""));
		return Encoded;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRHJoinTokenEd25519Test, "RallyHere.JoinToken.Ed25519", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ServerContext | EAutomationTestFlags::EngineFilter)
bool FRHJoinTokenEd25519Test::RunTest(const FString& Parameters)
{
	using namespace RHJoinTokenTests;

	if (!RH_JoinToken::IsSupported())
	{
		AddInfo(TEXT("Join tokens are not supported on this platform"));
		return true;
	}

	// RFC 8032 section 7.1, tests 1 and 2
	const TArray<uint8> Key1 = Hex(TEXT("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"));
	const TArray<uint8> Sig1 = Hex(TEXT("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"));
	TestTrue(TEXT("RFC 8032 test 1 verifies"), RH_JoinToken::VerifyEd25519(Key1, Sig1, TArrayView<const uint8>()));

	const TArray<uint8> Key2 = Hex(TEXT("3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c"));
	const TArray<uint8> Sig2 = Hex(TEXT("92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"));
	const uint8 Message2[] = { 0x72 };
	TestTrue(TEXT("RFC 8032 test 2 verifies"), RH_JoinToken::VerifyEd25519(Key2, Sig2, Message2));

	TestFalse(TEXT("Wrong key is refused"), RH_JoinToken::VerifyEd25519(Key2, Sig1, TArrayView<const uint8>()));
	TArray<uint8> ChangedSig = Sig2;
	ChangedSig[5] ^= 1;
	TestFalse(TEXT("Changed signature is refused"), RH_JoinToken::VerifyEd25519(Key2, ChangedSig, Message2));
	const uint8 ChangedMessage[] = { 0x73 };
	TestFalse(TEXT("Changed message is refused"), RH_JoinToken::VerifyEd25519(Key2, Sig2, ChangedMessage));
	TestFalse(TEXT("Short signature is refused"), RH_JoinToken::VerifyEd25519(Key2, TArrayView<const uint8>(Sig2.GetData(), 63), Message2));
	TestFalse(TEXT("Short key is refused"), RH_JoinToken::VerifyEd25519(TArrayView<const uint8>(Key2.GetData(), 31), Sig2, Message2));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRHJoinTokenVerifyTest, "RallyHere.JoinToken.Verify", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ServerContext | EAutomationTestFlags::EngineFilter)
bool FRHJoinTokenVerifyTest::RunTest(const FString& Parameters)
{
	using namespace RHJoinTokenTests;

	if (!RH_JoinToken::IsSupported())
	{
		AddInfo(TEXT("Join tokens are not supported on this platform"));
		return true;
	}

	auto TestResult = [this](const TCHAR* What, ERH_JoinTokenResult Actual, ERH_JoinTokenResult Expected)
	{
		TestEqual(What, RH_JoinToken::GetRejectReason(Actual), RH_JoinToken::GetRejectReason(Expected));
	};

	const FRH_JoinTokenKeys Keys = MakeKeys();
	TestEqual(TEXT("Only the Ed25519 key is kept"), Keys.Num(), 1);

	FRH_JoinTokenClaims Claims;
	FString KeyId;

	// A valid token, and the values read from it
	TestResult(TEXT("Valid token"), Keys.Verify(TestToken, MakeExpectations(), Claims, KeyId), ERH_JoinTokenResult::Valid);
	TestEqual(TEXT("Key ID"), KeyId, FString(TestKeyId));
	FGuid Player;
	FGuid::Parse(TestPlayer, Player);
	TestTrue(TEXT("Player"), Claims.PlayerUuid == Player);
	TestEqual(TEXT("Session"), Claims.SessionId, FString(TEXT("sess-1")));
	TestEqual(TEXT("Instance"), Claims.InstanceId, FString(TEXT("inst-1")));
	TestEqual(TEXT("Team"), Claims.TeamId, 1);
	TestEqual(TEXT("Platform"), Claims.Platform, FString(TEXT("Anon")));
	TestEqual(TEXT("Platform user"), Claims.PlatformUserId, FString(TEXT("abc")));
	TestEqual(TEXT("Non-Latin display name"), Claims.DisplayName, FString(TEXT("\u00DCn\u00EFc\u00F8d\u00E9 \u540D\u524D")));
	TestEqual(TEXT("Token ID"), Claims.TokenId, FString(TEXT("8f0a2b8e-1d6c-4c56-9a8e-2b7d8f6c1e01")));
	TestTrue(TEXT("Expiry"), Claims.ExpiresAt == FDateTime::FromUnixTimestamp(TestIssuedAt + 120));

	// The claimed player must match the token's
	FRH_JoinTokenExpectations Expected = MakeExpectations();
	Expected.ClaimedPlayerUuid = Player;
	TestResult(TEXT("Matching claimed player"), Keys.Verify(TestToken, Expected, Claims, KeyId), ERH_JoinTokenResult::Valid);
	Expected.ClaimedPlayerUuid = FGuid::NewGuid();
	TestResult(TEXT("Other claimed player"), Keys.Verify(TestToken, Expected, Claims, KeyId), ERH_JoinTokenResult::WrongPlayer);

	// Expiry, with the 30 second tolerance either side
	Expected = MakeExpectations();
	Expected.Now = FDateTime::FromUnixTimestamp(TestIssuedAt + 120 + 29);
	TestResult(TEXT("Expired within tolerance"), Keys.Verify(TestToken, Expected, Claims, KeyId), ERH_JoinTokenResult::Valid);
	Expected.Now = FDateTime::FromUnixTimestamp(TestIssuedAt + 120 + 31);
	TestResult(TEXT("Expired"), Keys.Verify(TestToken, Expected, Claims, KeyId), ERH_JoinTokenResult::Expired);
	Expected.Now = FDateTime::FromUnixTimestamp(TestIssuedAt - 31);
	TestResult(TEXT("Not valid yet"), Keys.Verify(TestToken, Expected, Claims, KeyId), ERH_JoinTokenResult::Expired);

	// Each value the host checks
	Expected = MakeExpectations();
	Expected.Issuer = TEXT("other.rally-here.io");
	TestResult(TEXT("Other environment"), Keys.Verify(TestToken, Expected, Claims, KeyId), ERH_JoinTokenResult::WrongIssuer);
	Expected = MakeExpectations();
	Expected.InstanceId = TEXT("inst-2");
	TestResult(TEXT("Other instance"), Keys.Verify(TestToken, Expected, Claims, KeyId), ERH_JoinTokenResult::WrongInstance);
	Expected = MakeExpectations();
	Expected.SessionId = TEXT("sess-2");
	TestResult(TEXT("Other session"), Keys.Verify(TestToken, Expected, Claims, KeyId), ERH_JoinTokenResult::WrongSession);
	TestResult(TEXT("Not a join token"), Keys.Verify(WrongTypeToken, MakeExpectations(), Claims, KeyId), ERH_JoinTokenResult::WrongType);

	// Changing any part breaks the signature
	const FString ChangedClaims = ReplacePart(TestToken, 1, Base64UrlEncode(FString::Printf(TEXT("{\"sub\":\"%s\",\"aud\":\"inst-1\"}"), *FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens))));
	TestResult(TEXT("Changed claims"), Keys.Verify(ChangedClaims, MakeExpectations(), Claims, KeyId), ERH_JoinTokenResult::BadSignature);
	const FString NoneAlgorithm = ReplacePart(TestToken, 0, Base64UrlEncode(TEXT("{\"alg\":\"none\",\"kid\":\"test-key-1\",\"typ\":\"rh-join+jwt\"}")));
	TestResult(TEXT("Algorithm none"), Keys.Verify(NoneAlgorithm, MakeExpectations(), Claims, KeyId), ERH_JoinTokenResult::UnsupportedAlgorithm);
	const FString HmacAlgorithm = ReplacePart(TestToken, 0, Base64UrlEncode(TEXT("{\"alg\":\"HS256\",\"kid\":\"test-key-1\",\"typ\":\"rh-join+jwt\"}")));
	TestResult(TEXT("Algorithm HS256"), Keys.Verify(HmacAlgorithm, MakeExpectations(), Claims, KeyId), ERH_JoinTokenResult::UnsupportedAlgorithm);
	const FString OtherKey = ReplacePart(TestToken, 0, Base64UrlEncode(TEXT("{\"alg\":\"EdDSA\",\"kid\":\"rsa-key\",\"typ\":\"rh-join+jwt\"}")));
	TestResult(TEXT("Key of an unsupported type"), Keys.Verify(OtherKey, MakeExpectations(), Claims, KeyId), ERH_JoinTokenResult::UnknownKey);
	const FString UnknownKey = ReplacePart(TestToken, 0, Base64UrlEncode(TEXT("{\"alg\":\"EdDSA\",\"kid\":\"new-key\",\"typ\":\"rh-join+jwt\"}")));
	TestResult(TEXT("Unknown key"), Keys.Verify(UnknownKey, MakeExpectations(), Claims, KeyId), ERH_JoinTokenResult::UnknownKey);
	TestEqual(TEXT("Unknown key ID is reported"), KeyId, FString(TEXT("new-key")));

	// Malformed input
	TestResult(TEXT("Empty"), Keys.Verify(FString(), MakeExpectations(), Claims, KeyId), ERH_JoinTokenResult::Missing);
	TestResult(TEXT("Two parts"), Keys.Verify(TEXT("abc.def"), MakeExpectations(), Claims, KeyId), ERH_JoinTokenResult::Malformed);
	TestResult(TEXT("Not base64url"), Keys.Verify(TEXT("a+b.c/d.e=f"), MakeExpectations(), Claims, KeyId), ERH_JoinTokenResult::Malformed);
	TestResult(TEXT("Too long"), Keys.Verify(FString::ChrN(9000, TEXT('a')), MakeExpectations(), Claims, KeyId), ERH_JoinTokenResult::Malformed);

	// A key list with no usable key accepts nothing
	FRH_JoinTokenKeys NoKeys;
	NoKeys.SetKeys({});
	TestTrue(TEXT("Empty list is loaded"), NoKeys.HasLoaded());
	TestResult(TEXT("Empty list"), NoKeys.Verify(TestToken, MakeExpectations(), Claims, KeyId), ERH_JoinTokenResult::UnknownKey);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRHJoinTokenHelpersTest, "RallyHere.JoinToken.Helpers", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ServerContext | EAutomationTestFlags::EngineFilter)
bool FRHJoinTokenHelpersTest::RunTest(const FString& Parameters)
{
	using namespace RHJoinTokenTests;

	TestEqual(TEXT("Tokens removed from a login URL"),
		RH_JoinToken::RemoveTokensFromURL(TEXT("1.2.3.4:7777/Game/Map?RHPlayerUuid=abc?RHSecurityToken=secret?RHJoinToken=a.b.c?Name=x")),
		FString(TEXT("1.2.3.4:7777/Game/Map?RHPlayerUuid=abc?RHSecurityToken=[removed]?RHJoinToken=[removed]?Name=x")));
	TestEqual(TEXT("Issuer read from an access token"), RH_JoinToken::GetIssuerFromAccessToken(TestToken), FString(TEXT("test.rally-here.io")));
	TestEqual(TEXT("No issuer in a non-token"), RH_JoinToken::GetIssuerFromAccessToken(TEXT("not-a-token")), FString());
	TestEqual(TEXT("Reject reason"), RH_JoinToken::GetRejectReason(ERH_JoinTokenResult::Expired), FString(TEXT("join_token_expired")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
