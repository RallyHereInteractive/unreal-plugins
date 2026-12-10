// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0


#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Common/RH_AsyncWeb.h"
#include "RH_PlayerInventory.h"
#include "RH_PlayerInfoSubsystem.h"
#include "RH_GameInstanceSessionSubsystem.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRH_ConformingDelegateBlockTest, "RHAutomation.DelegateBlocks.Conforming", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ServerContext | EAutomationTestFlags::EngineFilter)

bool FRH_ConformingDelegateBlockTest::RunTest(const FString& Parameters)
{
	// conforming native delegate receives success, payload and error info
	{
		bool bGotSuccess = false;
		FString GotName;
		int32 GotCode = 0;
		const FRH_PlayerInfoGetDisplayNameBlock Block(FRH_PlayerInfoGetDisplayNameBlock::FDelegate::CreateLambda([&](bool bSuccess, const FString& DisplayName, const FRH_ErrorInfo& ErrorInfo)
			{
				bGotSuccess = bSuccess;
				GotName = DisplayName;
				GotCode = ErrorInfo.ResponseCode;
			}));
		TestTrue(TEXT("Conforming block is bound"), Block.IsBound());

		FRH_ErrorInfo ErrorInfo;
		ErrorInfo.ResponseCode = 404;
		Block.ExecuteIfBound(false, TEXT("Name"), ErrorInfo);
		TestFalse(TEXT("Success passed"), bGotSuccess);
		TestEqual(TEXT("Payload passed"), GotName, FString(TEXT("Name")));
		TestEqual(TEXT("Error info passed"), GotCode, 404);
	}

	// payload-only old shape gains a leading success flag
	{
		bool bGotSuccess = false;
		int32 GotCount = -1;
		const FRH_GetInventoryCountBlock Block(FRH_GetInventoryCountBlock::FDelegate::CreateLambda([&](bool bSuccess, int32 Count, const FRH_ErrorInfo& ErrorInfo)
			{
				bGotSuccess = bSuccess;
				GotCount = Count;
			}));
		Block.ExecuteIfBound(true, 3, FRH_ErrorInfo());
		TestTrue(TEXT("Count success passed"), bGotSuccess);
		TestEqual(TEXT("Count passed"), GotCount, 3);
	}

	// an unbound block does nothing
	{
		const FRH_CatalogCallBlock Block;
		TestFalse(TEXT("Default block is unbound"), Block.IsBound());
		Block.ExecuteIfBound(true, FRH_ErrorInfo());
	}

#if RH_ALLOW_LEGACY_DELEGATE_BLOCKS
	// old native shape still binds, and still receives the old argument list
	{
		bool bGotSuccess = false;
		FString GotName;
		const FRH_PlayerInfoGetDisplayNameBlock Block(FRH_PlayerInfoGetDisplayNameDelegate::CreateLambda([&](bool bSuccess, const FString& DisplayName)
			{
				bGotSuccess = bSuccess;
				GotName = DisplayName;
			}));
		TestTrue(TEXT("Legacy block is bound"), Block.IsBound());
		Block.ExecuteIfBound(true, TEXT("Legacy"), FRH_ErrorInfo());
		TestTrue(TEXT("Legacy success passed"), bGotSuccess);
		TestEqual(TEXT("Legacy payload passed"), GotName, FString(TEXT("Legacy")));
	}

	// firing with the old argument list reaches a conforming binding with empty error info
	{
		bool bGotSuccess = true;
		int32 GotCode = -1;
		const FRH_PlayerInfoGetDisplayNameBlock Block(FRH_PlayerInfoGetDisplayNameBlock::FDelegate::CreateLambda([&](bool bSuccess, const FString& DisplayName, const FRH_ErrorInfo& ErrorInfo)
			{
				bGotSuccess = bSuccess;
				GotCode = ErrorInfo.ResponseCode;
			}));
		Block.ExecuteIfBound(false, TEXT("Old"));
		TestFalse(TEXT("Old-argument success passed"), bGotSuccess);
		TestEqual(TEXT("Old-argument error info is empty"), GotCode, 0);
	}

	// payload-only old argument list reports success
	{
		bool bGotSuccess = false;
		const FRH_GetInventoryCountBlock Block(FRH_GetInventoryCountBlock::FDelegate::CreateLambda([&](bool bSuccess, int32 Count, const FRH_ErrorInfo& ErrorInfo)
			{
				bGotSuccess = bSuccess;
			}));
		Block.ExecuteIfBound(5);
		TestTrue(TEXT("Old payload-only argument list reports success"), bGotSuccess);
	}

	// session sync: old order (Session, bSuccess, Error) maps to (bSuccess, Session, Error, ErrorInfo) both ways
	{
		bool bLegacySuccess = false;
		FString LegacyError;
		const FRH_GameInstanceSessionSyncBlock LegacyBlock(FRH_GameInstanceSessionSyncDelegate::CreateLambda([&](URH_JoinedSession* Session, bool bSuccess, const FString& Error)
			{
				bLegacySuccess = bSuccess;
				LegacyError = Error;
			}));
		LegacyBlock.ExecuteIfBound(true, nullptr, TEXT("Joined"), FRH_ErrorInfo());
		TestTrue(TEXT("Session sync legacy success"), bLegacySuccess);
		TestEqual(TEXT("Session sync legacy error"), LegacyError, FString(TEXT("Joined")));

		bool bNewSuccess = true;
		const FRH_GameInstanceSessionSyncBlock NewBlock(FRH_GameInstanceSessionSyncBlock::FDelegate::CreateLambda([&](bool bSuccess, URH_JoinedSession* Session, const FString& Error, const FRH_ErrorInfo& ErrorInfo)
			{
				bNewSuccess = bSuccess;
			}));
		NewBlock.ExecuteIfBound(static_cast<URH_JoinedSession*>(nullptr), false, FString(TEXT("Failed")));
		TestFalse(TEXT("Session sync old-argument success"), bNewSuccess);
	}
#endif

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
