// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Tests/AutomationCommon.h"
#include "Common/RH_Future.h"
#include "RH_PlayerInventory.h"
#include "RH_MatchmakingBrowser.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace RHFutureTests
{
	using FCountResult = RH::TBlockResult<FRH_GetInventoryCountBlock>;

	/** Makes a future whose block is kept in Stash, to be fired (or dropped) by the test */
	TFuture<FCountResult> StashedCall(TOptional<FRH_GetInventoryCountBlock>& Stash)
	{
		return RH::Call<FRH_GetInventoryCountBlock>([&Stash](const FRH_GetInventoryCountBlock& Block) { Stash = Block; });
	}

	FRH_ErrorInfo MakeError(int32 ResponseCode)
	{
		FRH_ErrorInfo ErrorInfo;
		ErrorInfo.ResponseCode = ResponseCode;
		return ErrorInfo;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRH_FutureTest, "RHAutomation.Futures.Basic", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ServerContext | EAutomationTestFlags::EngineFilter)

bool FRH_FutureTest::RunTest(const FString& Parameters)
{
	using namespace RHFutureTests;

	// a block fired inline completes the future with success, payload and error info
	{
		TFuture<FCountResult> Future = RH::Call<FRH_GetInventoryCountBlock>([](const FRH_GetInventoryCountBlock& Block)
			{
				Block.ExecuteIfBound(true, 7, MakeError(200));
			});
		TestTrue(TEXT("Inline call is ready"), Future.IsReady());
		const FCountResult Result = Future.Consume();
		TestTrue(TEXT("Inline call delivered"), Result.bDelivered);
		TestTrue(TEXT("Inline call succeeded"), Result.bSuccess);
		TestEqual(TEXT("Inline call payload"), Result.Get<0>(), 7);
		TestEqual(TEXT("Inline call error info"), Result.GetErrorInfo().ResponseCode, 200);
	}

	// a block fired twice keeps the first result
	{
		TOptional<FRH_GetInventoryCountBlock> Stash;
		TFuture<FCountResult> Future = StashedCall(Stash);
		Stash->ExecuteIfBound(false, 1, MakeError(500));
		Stash->ExecuteIfBound(true, 2, MakeError(200));
		const FCountResult Result = Future.Consume();
		TestFalse(TEXT("First fire wins"), Result.bSuccess);
		TestEqual(TEXT("First fire payload"), Result.Get<0>(), 1);
	}

	// UObject pointer payloads are held weakly
	{
		URH_MatchmakingTemplateGroupInfo* Group = NewObject<URH_MatchmakingTemplateGroupInfo>();
		TFuture<RH::TBlockResult<FRH_OnGetMatchmakingTemplateGroupCompleteDelegateBlock>> Future =
			RH::Call<FRH_OnGetMatchmakingTemplateGroupCompleteDelegateBlock>([Group](const FRH_OnGetMatchmakingTemplateGroupCompleteDelegateBlock& Block)
			{
				Block.ExecuteIfBound(true, Group, FRH_ErrorInfo());
			});
		const auto Result = Future.Consume();
		const TWeakObjectPtr<const URH_MatchmakingTemplateGroupInfo>& Held = Result.Get<0>();
		TestTrue(TEXT("Weak payload points at the object"), Held.Get() == Group);
	}

	// WhenAll keeps input order whatever order the blocks fire in
	{
		TOptional<FRH_GetInventoryCountBlock> Stashes[3];
		TArray<TFuture<FCountResult>> Futures;
		for (TOptional<FRH_GetInventoryCountBlock>& Stash : Stashes)
		{
			Futures.Add(StashedCall(Stash));
		}
		TFuture<TArray<FCountResult>> All = RH::WhenAll(MoveTemp(Futures));
		Stashes[2]->ExecuteIfBound(true, 30, FRH_ErrorInfo());
		Stashes[0]->ExecuteIfBound(true, 10, FRH_ErrorInfo());
		TestFalse(TEXT("WhenAll waits for every future"), All.IsReady());
		Stashes[1]->ExecuteIfBound(false, 20, MakeError(404));
		TestTrue(TEXT("WhenAll completes after the last"), All.IsReady());
		const TArray<FCountResult> Results = All.Consume();
		TestEqual(TEXT("WhenAll result count"), Results.Num(), 3);
		TestEqual(TEXT("WhenAll order 0"), Results[0].Get<0>(), 10);
		TestEqual(TEXT("WhenAll order 1"), Results[1].Get<0>(), 20);
		TestEqual(TEXT("WhenAll order 2"), Results[2].Get<0>(), 30);
		TestFalse(TEXT("AllSucceeded sees the failure"), RH::AllSucceeded(Results));
	}

	// WhenAll of nothing completes at once
	{
		TFuture<TArray<FCountResult>> All = RH::WhenAll(TArray<TFuture<FCountResult>>());
		TestTrue(TEXT("Empty WhenAll is ready"), All.IsReady());
	}

	// WhenAny reports the first to complete
	{
		TOptional<FRH_GetInventoryCountBlock> Stashes[2];
		TArray<TFuture<FCountResult>> Futures;
		Futures.Add(StashedCall(Stashes[0]));
		Futures.Add(StashedCall(Stashes[1]));
		TFuture<TPair<int32, FCountResult>> Any = RH::WhenAny(MoveTemp(Futures));
		Stashes[1]->ExecuteIfBound(true, 5, FRH_ErrorInfo());
		Stashes[0]->ExecuteIfBound(true, 6, FRH_ErrorInfo());
		const TPair<int32, FCountResult> First = Any.Consume();
		TestEqual(TEXT("WhenAny index"), First.Key, 1);
		TestEqual(TEXT("WhenAny payload"), First.Value.Get<0>(), 5);
	}

	// Then runs with a live owner, skips with none, and flattens a returned future
	{
		UObject* Owner = NewObject<URH_MatchmakingTemplateGroupInfo>();
		TOptional<FRH_GetInventoryCountBlock> First;
		TOptional<FRH_GetInventoryCountBlock> Second;
		TFuture<FCountResult> Chained = RH::Then(StashedCall(First), Owner, [&Second](FCountResult Result)
			{
				return StashedCall(Second);
			});
		TestFalse(TEXT("Then waits for the first call"), Chained.IsReady());
		First->ExecuteIfBound(true, 1, FRH_ErrorInfo());
		TestTrue(TEXT("Then started the second call"), Second.IsSet());
		TestFalse(TEXT("Then waits for the inner future"), Chained.IsReady());
		Second->ExecuteIfBound(true, 2, FRH_ErrorInfo());
		TestEqual(TEXT("Then flattens to the inner result"), Chained.Consume().Get<0>(), 2);

		bool bRan = false;
		TFuture<int32> Skipped = RH::Then(RH::Call<FRH_GetInventoryCountBlock>([](const FRH_GetInventoryCountBlock& Block)
			{
				Block.ExecuteIfBound(true, 3, FRH_ErrorInfo());
			}), nullptr, [&bRan](FCountResult Result)
			{
				bRan = true;
				return Result.Get<0>();
			});
		TestFalse(TEXT("Then skips without an owner"), bRan);
		TestTrue(TEXT("Skipped Then still completes"), Skipped.IsReady());
		TestEqual(TEXT("Skipped Then gives a default value"), Skipped.Consume(), 0);
	}

	// Then supports void steps: a void continuation, one returning TFuture<void>, and TFuture<void> as the input
	{
		UObject* Owner = NewObject<URH_MatchmakingTemplateGroupInfo>();
		TOptional<FRH_GetInventoryCountBlock> First;
		TOptional<FRH_GetInventoryCountBlock> Second;
		int32 Step = 0;

		TFuture<void> VoidStep = RH::Then(StashedCall(First), Owner, [&Step](FCountResult Result) { Step = Result.Get<0>(); });
		TFuture<void> InnerVoidStep = RH::Then(MoveTemp(VoidStep), Owner, [&Second, Owner]()
			{
				return RH::Then(StashedCall(Second), Owner, [](FCountResult Result) {});
			});
		TFuture<int32> Last = RH::Then(MoveTemp(InnerVoidStep), Owner, [&Step]() { return Step + 1; });

		TestFalse(TEXT("Void chain waits for the first call"), Last.IsReady());
		First->ExecuteIfBound(true, 4, FRH_ErrorInfo());
		TestEqual(TEXT("Void continuation ran"), Step, 4);
		TestTrue(TEXT("Void input started the second call"), Second.IsSet());
		TestFalse(TEXT("Void chain waits for the inner TFuture<void>"), Last.IsReady());
		if (Second.IsSet())
		{
			Second->ExecuteIfBound(true, 0, FRH_ErrorInfo());
		}
		TestTrue(TEXT("Void chain completes"), Last.IsReady());
		if (Last.IsReady())
		{
			TestEqual(TEXT("Void chain result"), Last.Consume(), 5);
		}

		bool bRan = false;
		TPromise<void> Done;
		TFuture<void> Skipped = RH::Then(Done.GetFuture(), nullptr, [&bRan]() { bRan = true; });
		Done.SetValue();
		TestFalse(TEXT("Void Then skips without an owner"), bRan);
		TestTrue(TEXT("Skipped void Then still completes"), Skipped.IsReady());
	}

	// a dropped block completes as undelivered on a later tick, and Timeout gives up on a block that never fires
	{
		struct FLatentState
		{
			TOptional<FRH_GetInventoryCountBlock> NeverFired;
			TFuture<FCountResult> Dropped;
			TFuture<FCountResult> TimedOut;
			double Deadline = 0.0;
		};
		TSharedRef<FLatentState> State = MakeShared<FLatentState>();
		State->Dropped = RH::Call<FRH_GetInventoryCountBlock>([](const FRH_GetInventoryCountBlock& Block) {});
		TestFalse(TEXT("Dropped block is not completed inside the call"), State->Dropped.IsReady());
		State->TimedOut = RH::Timeout(StashedCall(State->NeverFired), 0.1f);
		State->Deadline = FPlatformTime::Seconds() + 10.0;

		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]()
			{
				const bool bDone = State->Dropped.IsReady() && State->TimedOut.IsReady();
				if (!bDone && FPlatformTime::Seconds() < State->Deadline)
				{
					return false;
				}
				TestTrue(TEXT("Dropped block completes"), State->Dropped.IsReady());
				TestTrue(TEXT("Timeout completes"), State->TimedOut.IsReady());
				if (bDone)
				{
					const FCountResult Dropped = State->Dropped.Consume();
					TestFalse(TEXT("Dropped block is undelivered"), Dropped.bDelivered);
					TestFalse(TEXT("Dropped block is a failure"), Dropped.bSuccess);
					TestFalse(TEXT("Timed out result is undelivered"), State->TimedOut.Consume().bDelivered);
				}
				State->NeverFired.Reset();
				return true;
			}));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
