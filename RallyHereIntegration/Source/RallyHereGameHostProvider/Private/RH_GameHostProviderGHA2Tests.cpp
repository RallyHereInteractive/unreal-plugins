// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "CoreMinimal.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "RH_GameHostProviderGHA2.h"

#if WITH_DEV_AUTOMATION_TESTS && defined(WITH_RALLYHERE_GAME_HOST_ADAPTER)

// These run against a real version 2 library with its "local" provider, which needs no hosting system.
// The library does not ship with the plugin, so they are skipped unless the process was started with -rh.ghaversion=2 and -gamehostadapterlibpath=

namespace RHGameHostProviderGHA2Tests
{
	bool IsEnabled(FAutomationTestBase& Test)
	{
		int32 Version = 1;
		FParse::Value(FCommandLine::Get(), TEXT("rh.ghaversion="), Version);
		if (Version != 2)
		{
			Test.AddInfo(TEXT("Skipped, needs -rh.ghaversion=2 and -gamehostadapterlibpath=<version 2 library>"));
			return false;
		}
		return Test.TestTrue(TEXT("The version 2 library loads"), FRH_GameHostProviderGHA2::IsAvailable());
	}

	/** A provider that records its callbacks in order */
	struct FHarness
	{
		TUniquePtr<FRH_GameHostProviderGHA2> Provider;
		TArray<FString> Calls;
		FRH_GameHostAllocationInfo Info;
		int32 StatsRequests = 0;

		explicit FHarness(const FString& Arguments)
		{
			Provider.Reset(IRH_GameHostProviderInterface::Create<FRH_GameHostProviderGHA2>(TEXT("-gha2.provider=local ") + Arguments));
			if (!Provider.IsValid())
			{
				return;
			}

			auto Record = [this](const TCHAR* Name, bool bSuccess) { Calls.Add(FString::Printf(TEXT("%s:%d"), Name, bSuccess ? 1 : 0)); };
			Provider->OnProviderConnectComplete.BindLambda([Record](bool bSuccess) { Record(TEXT("connect"), bSuccess); });
			Provider->OnProviderRegisterComplete.BindLambda([Record](bool bSuccess) { Record(TEXT("register"), bSuccess); });
			Provider->OnProviderSelfAllocateComplete.BindLambda([Record](bool bSuccess) { Record(TEXT("selfallocate"), bSuccess); });
			Provider->OnProviderReservationComplete.BindLambda([this, Record](bool bSuccess, const FRH_GameHostAllocationInfo& InInfo)
				{
					Info = InInfo;
					Record(TEXT("reserve"), bSuccess);
				});
			Provider->OnProviderAllocationComplete.BindLambda([this, Record](ERH_AllocationStatus Status, const FRH_GameHostAllocationInfo& InInfo)
				{
					Info = InInfo;
					Record(TEXT("allocate"), Status == ERH_AllocationStatus::Success);
				});
			Provider->OnProviderSoftStopRequested.BindLambda([Record]() { Record(TEXT("softstop"), true); });
			Provider->OnProviderHardStopRequested.BindLambda([Record]() { Record(TEXT("hardstop"), true); });
			Provider->OnProviderStats.BindLambda([this](FRH_GameHostProviderStats& Stats)
				{
					++StatsRequests;
					Stats.Map = TEXT("TestMap");
					Stats.GameMode = TEXT("TestMode");
					Stats.PlayerCount = StatsRequests;
				});
		}

		/** Tick until a callback has been recorded, or for five seconds */
		bool WaitFor(const TCHAR* Call)
		{
			const double Deadline = FPlatformTime::Seconds() + 5.0;
			while (Provider.IsValid() && !Calls.Contains(Call) && FPlatformTime::Seconds() < Deadline)
			{
				Provider->Tick(0.01f);
				FPlatformProcess::Sleep(0.005f);
			}
			return Calls.Contains(Call);
		}

		void TickTimes(int32 Count)
		{
			for (int32 i = 0; i < Count && Provider.IsValid(); ++i)
			{
				Provider->Tick(0.01f);
				FPlatformProcess::Sleep(0.005f);
			}
		}

		FString AllCalls() const { return FString::Join(Calls, TEXT(" ")); }
	};

	const TCHAR* AllocationArguments = TEXT("-gha2.local.allocation.allocation_id=alloc-1 -gha2.local.allocation.session_id=session-1 -gha2.local.allocation.public_host=10.1.2.3 -gha2.local.allocation.public_port=7001 ");
}

using namespace RHGameHostProviderGHA2Tests;

constexpr auto RHGHA2TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ServerContext | EAutomationTestFlags::EngineFilter;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRH_GHA2AllocatedAfterRegisterTest, "RHAutomation.GameHostProvider.GHA2.AllocatedAfterRegister", RHGHA2TestFlags)
bool FRH_GHA2AllocatedAfterRegisterTest::RunTest(const FString& Parameters)
{
	if (!IsEnabled(*this))
	{
		return true;
	}

	FHarness Harness(FString(AllocationArguments) + TEXT("-gha2.local.auto_allocate=true"));
	if (!TestTrue(TEXT("Created"), Harness.Provider.IsValid()))
	{
		return false;
	}

	Harness.Provider->BeginConnecting();
	TestTrue(TEXT("Connected"), Harness.WaitFor(TEXT("connect:1")));
	TestEqual(TEXT("Stats are not collected without a registration"), Harness.StatsRequests, 0);

	Harness.Provider->BeginRegister();
	TestTrue(TEXT("Allocated"), Harness.WaitFor(TEXT("allocate:1")));
	TestTrue(TEXT("Registered"), Harness.WaitFor(TEXT("register:1")));
	TestTrue(TEXT("Stats are collected"), Harness.StatsRequests > 0);
	TestTrue(TEXT("The info can be used"), Harness.Info.IsValidForAllocation());
	TestEqual(TEXT("Allocation id"), Harness.Info.AllocationId.Get(FString()), FString(TEXT("alloc-1")));
	TestEqual(TEXT("Session id"), Harness.Info.SessionId.Get(FString()), FString(TEXT("session-1")));
	TestEqual(TEXT("Host"), Harness.Info.PublicHost.Get(FString()), FString(TEXT("10.1.2.3")));
	TestEqual(TEXT("Port"), Harness.Info.PublicPort.Get(FString()), FString(TEXT("7001")));

	Harness.TickTimes(20);
	TestEqual(TEXT("Nothing is repeated"), Harness.Calls.Num(), 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRH_GHA2PreallocatedTest, "RHAutomation.GameHostProvider.GHA2.Preallocated", RHGHA2TestFlags)
bool FRH_GHA2PreallocatedTest::RunTest(const FString& Parameters)
{
	if (!IsEnabled(*this))
	{
		return true;
	}

	// the allocation arrives before connecting completes, and has no address of its own
	FHarness Harness(TEXT("-gha2.local.preallocated=true -gha2.local.allocation.allocation_id=pre-1 -gha2.public.host=10.9.8.7 -gha2.public.port=7002"));
	if (!TestTrue(TEXT("Created"), Harness.Provider.IsValid()))
	{
		return false;
	}

	// register from the callback, as the bootstrapper does
	Harness.Provider->OnProviderConnectComplete.BindLambda([&Harness](bool bSuccess)
		{
			Harness.Calls.Add(TEXT("connect:1"));
			Harness.Provider->BeginRegister();
		});
	Harness.Provider->BeginConnecting();
	TestTrue(TEXT("Allocated"), Harness.WaitFor(TEXT("allocate:1")));
	Harness.TickTimes(20);

	TestEqual(TEXT("Each callback once, in the order the bootstrapper needs"), Harness.AllCalls(), FString(TEXT("connect:1 register:1 allocate:1")));
	TestEqual(TEXT("Allocation id"), Harness.Info.AllocationId.Get(FString()), FString(TEXT("pre-1")));
	TestEqual(TEXT("Host from the provider"), Harness.Info.PublicHost.Get(FString()), FString(TEXT("10.9.8.7")));
	TestEqual(TEXT("Port from the provider"), Harness.Info.PublicPort.Get(FString()), FString(TEXT("7002")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRH_GHA2ReservedTest, "RHAutomation.GameHostProvider.GHA2.Reserved", RHGHA2TestFlags)
bool FRH_GHA2ReservedTest::RunTest(const FString& Parameters)
{
	if (!IsEnabled(*this))
	{
		return true;
	}

	FHarness Harness(TEXT("-gha2.public.host=10.9.8.7 -gha2.public.port=7002"));
	if (!TestTrue(TEXT("Created"), Harness.Provider.IsValid()))
	{
		return false;
	}

	Harness.Provider->BeginConnecting();
	TestTrue(TEXT("Connected"), Harness.WaitFor(TEXT("connect:1")));
	Harness.Provider->BeginReservation();
	TestTrue(TEXT("Reserved"), Harness.WaitFor(TEXT("reserve:1")));
	TestTrue(TEXT("The info can be used"), Harness.Info.IsValidForReservation());
	TestEqual(TEXT("Host"), Harness.Info.PublicHost.Get(FString()), FString(TEXT("10.9.8.7")));

	Harness.Provider->BeginSelfAllocate();
	TestTrue(TEXT("Self allocated"), Harness.WaitFor(TEXT("selfallocate:1")));
	Harness.TickTimes(20);
	TestEqual(TEXT("No allocation is reported"), Harness.AllCalls(), FString(TEXT("connect:1 reserve:1 selfallocate:1")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRH_GHA2StopTest, "RHAutomation.GameHostProvider.GHA2.Stop", RHGHA2TestFlags)
bool FRH_GHA2StopTest::RunTest(const FString& Parameters)
{
	if (!IsEnabled(*this))
	{
		return true;
	}

	{
		FHarness Harness(TEXT(""));
		if (!TestTrue(TEXT("Created"), Harness.Provider.IsValid()))
		{
			return false;
		}
		Harness.Provider->BeginConnecting();
		TestTrue(TEXT("Connected"), Harness.WaitFor(TEXT("connect:1")));
		Harness.Provider->NotifySoftStopRequested();
		TestTrue(TEXT("Soft stop"), Harness.WaitFor(TEXT("softstop:1")));
		Harness.TickTimes(20);
		TestEqual(TEXT("Once"), Harness.AllCalls(), FString(TEXT("connect:1 softstop:1")));
	}

	// a callback may destroy the provider
	{
		FHarness Harness(FString(AllocationArguments) + TEXT("-gha2.local.preallocated=true"));
		if (!TestTrue(TEXT("Created"), Harness.Provider.IsValid()))
		{
			return false;
		}
		Harness.Provider->OnProviderConnectComplete.BindLambda([&Harness](bool bSuccess) { Harness.Provider->BeginRegister(); });
		Harness.Provider->OnProviderRegisterComplete.BindLambda([&Harness](bool bSuccess) { Harness.Provider.Reset(); });
		Harness.Provider->BeginConnecting();
		Harness.WaitFor(TEXT("allocate:1"));
		TestFalse(TEXT("Destroyed by its callback"), Harness.Provider.IsValid());
		TestEqual(TEXT("Nothing is called after that"), Harness.Calls.Num(), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRH_GHA2ConfigTest, "RHAutomation.GameHostProvider.GHA2.Config", RHGHA2TestFlags)
bool FRH_GHA2ConfigTest::RunTest(const FString& Parameters)
{
	if (!IsEnabled(*this))
	{
		return true;
	}

	// the SDK's own arguments are accepted, with and without a configured value for the same setting
	TestTrue(TEXT("SDK values"), FHarness(TEXT("-rallyhereurl=https://example.invalid -rhuseragent=Test/1.0")).Provider.IsValid());
	TestTrue(TEXT("Configured value"), FHarness(TEXT("-rallyhereurl=https://example.invalid -gha2.rallyhere.url=https://other.invalid")).Provider.IsValid());

	// an unknown setting is an error
	AddExpectedError(TEXT("no.such.key"), EAutomationExpectedErrorFlags::Contains, 0);
	AddExpectedError(TEXT("Could not create the game host adapter"), EAutomationExpectedErrorFlags::Contains, 1);
	TestFalse(TEXT("Unknown setting"), FHarness(TEXT("-gha2.no.such.key=1")).Provider.IsValid());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && defined(WITH_RALLYHERE_GAME_HOST_ADAPTER)
