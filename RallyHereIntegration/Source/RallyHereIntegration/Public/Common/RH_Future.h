// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"
#include "Containers/Ticker.h"
#include "UObject/Object.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Common/RH_AsyncWeb.h"

#include <atomic>
#include <type_traits>

/**
 * @file
 * TFuture adapters for Rally Here completion blocks.
 *
 * Any block whose native delegate has the conforming shape (bool bSuccess, Payload..., const FRH_ErrorInfo&) can be
 * turned into a TFuture<RH::TResult<Payload..., const FRH_ErrorInfo&>> with RH::Call, and futures can be combined with
 * RH::WhenAll, RH::WhenAny, RH::Timeout and RH::Then. This is optional: every SDK call still takes its block as before.
 *
 *     TArray<TFuture<RH::TBlockResult<FRH_OnGetMatchmakingTemplateGroupCompleteDelegateBlock>>> Lookups;
 *     for (const FGuid& GroupId : GroupIds)
 *     {
 *         Lookups.Add(RH::Call<FRH_OnGetMatchmakingTemplateGroupCompleteDelegateBlock>([&](auto&& Block)
 *         {
 *             Cache->SearchMatchmakingTemplateGroup(GroupId, Block);
 *         }));
 *     }
 *     RH::Then(RH::WhenAll(MoveTemp(Lookups)), this, [this](auto Results) { ... });
 *
 * RH::CallAPI does the same for a call of the generated RallyHereAPI module, by its Traits_ type. RallyHereDeveloperAPI is
 * not supported: its calls take the API object by reference and need the caller to keep it alive.
 *
 * Rules:
 * - A future made by RH::Call completes when the block fires, or when the block is dropped without firing (for example
 *   when a subsystem is not initialized and drops the request). A dropped result has bDelivered = false and
 *   bSuccess = false; it is completed on the next core ticker tick after the last copy of the block is destroyed, never
 *   from inside the SDK's cleanup. A block that is kept and never fired does not complete its future: use RH::Timeout.
 * - RH::CallAPI follows the same rules; a call that is dropped or cannot be started gives a null response.
 * - Continuations run inline on the thread that completes the future. Rally Here completes blocks on the game thread,
 *   and the ticker used here is the core ticker (game thread), so in practice continuations run on the game thread.
 * - UObject pointer payloads are held as TWeakObjectPtr in the result: the result can outlive the object. Pointers
 *   inside containers (for example TArray<URH_PlayerOrderEntry*>) are stored as they are.
 * - The engine's TFuture::Then does not bind to an owner; use RH::Then with an owner so a continuation does not run on
 *   a destroyed object.
 */

namespace RH
{
	namespace FutureDetail
	{
		/** How a delegate argument is stored in a result: decayed, with UObject pointers held weakly */
		template<typename ArgType, typename Enable = void>
		struct TStorage
		{
			using Type = std::decay_t<ArgType>;
			template<typename ValueType> static Type From(ValueType&& Value) { return Type(Forward<ValueType>(Value)); }
		};

		template<typename ArgType>
		struct TStorage<ArgType, std::enable_if_t<std::is_pointer_v<std::decay_t<ArgType>>
			&& std::is_base_of_v<UObject, std::remove_cv_t<std::remove_pointer_t<std::decay_t<ArgType>>>>>>
		{
			using Type = TWeakObjectPtr<std::remove_pointer_t<std::decay_t<ArgType>>>;
			template<typename ValueType> static Type From(ValueType Value) { return Type(Value); }
		};

		/**
		 * Owns a promise and completes it exactly once. If nothing completed it, the destructor completes it with a
		 * default-constructed value, so a TPromise is never destroyed incomplete (which would hit a check).
		 */
		template<typename ResultType>
		struct TPromiseGuard
		{
			TPromise<ResultType> Promise;
			std::atomic<bool> bSet { false };

			template<typename... ArgTypes>
			bool Set(ArgTypes&&... Args)
			{
				if (bSet.exchange(true))
				{
					return false;
				}
				Promise.EmplaceValue(Forward<ArgTypes>(Args)...);
				return true;
			}

			~TPromiseGuard()
			{
				Set();
			}
		};

		template<typename T> struct TIsFuture : std::false_type { using ValueType = T; };
		template<typename T> struct TIsFuture<TFuture<T>> : std::true_type { using ValueType = T; };

		/** What a continuation returns for a future of ValueType; a TFuture<void> continuation takes no argument */
		template<typename FuncType, typename ValueType> struct TContinuationReturn { using Type = std::invoke_result_t<FuncType, ValueType>; };
		template<typename FuncType> struct TContinuationReturn<FuncType, void> { using Type = std::invoke_result_t<FuncType>; };

		/** Runs Func on the core ticker's next tick (game thread); runs it inline if the ticker is gone. */
		template<typename FuncType>
		void RunOnNextTick(FuncType&& Func)
		{
			struct FRunOnce
			{
				TFunction<void()> Func;
				~FRunOnce() { if (Func) { Func(); } }
			};
			TSharedRef<FRunOnce> Runner = MakeShared<FRunOnce>();
			Runner->Func = Forward<FuncType>(Func);
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Runner](float)
			{
				TFunction<void()> Local = MoveTemp(Runner->Func);
				Runner->Func = nullptr;
				Local();
				return false;
			}));
		}

		/**
		 * Held by the delegate given to a call. The delegate completes the guard; if the last copy of the delegate goes
		 * away without firing, the guard is completed with a default-constructed result on the next tick.
		 */
		template<typename ResultType>
		struct TCallState
		{
			TSharedRef<TPromiseGuard<ResultType>> Guard = MakeShared<TPromiseGuard<ResultType>>();

			~TCallState()
			{
				if (!Guard->bSet)
				{
					RunOnNextTick([Guard = Guard]() { Guard->Set(); });
				}
			}
		};
	}

	/**
	 * The outcome of a completion block: whether it succeeded, its payload and its error info.
	 * ArgTypes are the delegate's parameters after the leading bool; the last one is const FRH_ErrorInfo&.
	 * A default-constructed result is a failure that was never delivered.
	 */
	template<typename... ArgTypes>
	struct TResult
	{
		static_assert(sizeof...(ArgTypes) >= 1, "A conforming block ends with const FRH_ErrorInfo&");

		using FValues = TTuple<typename FutureDetail::TStorage<ArgTypes>::Type...>;
		static constexpr int32 NumPayload = sizeof...(ArgTypes) - 1;

		/** The bool the block reported (false if it was never delivered) */
		bool bSuccess = false;
		/** True if the SDK fired the block; false if it was dropped, timed out, or its owner went away */
		bool bDelivered = false;
		/** The payload, followed by the error info */
		FValues Values;

		/** Payload value I (0-based, not counting the leading bool) */
		template<int32 Index>
		const auto& Get() const
		{
			static_assert(Index >= 0 && Index < NumPayload, "Payload index out of range");
			return Values.template Get<Index>();
		}

		const FRH_ErrorInfo& GetErrorInfo() const
		{
			return Values.template Get<NumPayload>();
		}

		explicit operator bool() const { return bSuccess; }
	};

	namespace FutureDetail
	{
		template<typename DelegateType> struct TBlockSignature;

		template<typename... ArgTypes, typename PolicyType>
		struct TBlockSignature<TDelegate<void(bool, ArgTypes...), PolicyType>>
		{
			using FResult = TResult<ArgTypes...>;
			using FLast = typename TTupleElement<sizeof...(ArgTypes) - 1, TTuple<ArgTypes...>>::Type;
			static_assert(std::is_same_v<std::decay_t<FLast>, FRH_ErrorInfo>,
				"RH::Call needs a conforming block (bool bSuccess, Payload..., const FRH_ErrorInfo&); for FRH_GenericSuccessBlock use FRH_GenericSuccessWithErrorBlock");

			using FCallState = TCallState<FResult>;

			template<typename NativeDelegateType>
			static NativeDelegateType Bind(const TSharedRef<FCallState>& State)
			{
				return NativeDelegateType::CreateLambda([State](bool bSuccess, ArgTypes... Args)
				{
					FResult Result;
					Result.bSuccess = bSuccess;
					Result.bDelivered = true;
					Result.Values = typename FResult::FValues(TStorage<ArgTypes>::From(Forward<ArgTypes>(Args))...);
					State->Guard->Set(MoveTemp(Result));
				});
			}
		};
	}

	/** The result type RH::Call produces for a block type */
	template<typename BlockType>
	using TBlockResult = typename FutureDetail::TBlockSignature<typename BlockType::FDelegate>::FResult;

	/**
	 * Makes a block, hands it to Invoke (which passes it to an SDK call), and returns a future of the block's result.
	 * The future completes when the block fires or is dropped, but not while it is kept unfired; see the file comment.
	 */
	template<typename BlockType, typename InvokeType>
	TFuture<TBlockResult<BlockType>> Call(InvokeType&& Invoke)
	{
		using FSignature = FutureDetail::TBlockSignature<typename BlockType::FDelegate>;
		TSharedRef<typename FSignature::FCallState> State = MakeShared<typename FSignature::FCallState>();
		TFuture<TBlockResult<BlockType>> Future = State->Guard->Promise.GetFuture();
		Invoke(BlockType(FSignature::template Bind<typename BlockType::FDelegate>(State)));
		return Future;
	}

	/** The result type of RH::CallAPI: the response, or null if the call was dropped or could not be started */
	template<typename TraitsType>
	using TAPIResponse = TSharedPtr<const typename TraitsType::Response>;

	/**
	 * Makes a call of the generated RallyHereAPI module and returns a future of its response. TraitsType is the Traits_
	 * type of the call, for example RallyHereAPI::Traits_BeginNewSession. Check that the response is valid, then
	 * IsSuccessful(). Without a Priority the default of TraitsType::DoCall is used.
	 * The response is a full copy owned by the result, parsed content included: for a very large response (such as a
	 * catalog) prefer the delegate of TraitsType::DoCall.
	 */
	template<typename TraitsType>
	TFuture<TAPIResponse<TraitsType>> CallAPI(const TSharedRef<typename TraitsType::API>& API, const typename TraitsType::Request& Request, TOptional<int32> Priority = TOptional<int32>())
	{
		using FResponse = typename TraitsType::Response;
		using FCallState = FutureDetail::TCallState<TAPIResponse<TraitsType>>;
		TSharedRef<FCallState> State = MakeShared<FCallState>();
		TFuture<TAPIResponse<TraitsType>> Future = State->Guard->Promise.GetFuture();
		typename TraitsType::Delegate Delegate = TraitsType::Delegate::CreateLambda([State](const FResponse& Response)
		{
			// responses can have deprecated members (ALLOW_LEGACY_RESPONSE_CONTENT), which the copy touches
			PRAGMA_DISABLE_DEPRECATION_WARNINGS
			State->Guard->Set(TAPIResponse<TraitsType>(MakeShared<FResponse>(Response)));
			PRAGMA_ENABLE_DEPRECATION_WARNINGS
		});
		if (Priority.IsSet())
		{
			TraitsType::DoCall(API, Request, MoveTemp(Delegate), Priority.GetValue());
		}
		else
		{
			TraitsType::DoCall(API, Request, MoveTemp(Delegate));
		}
		return Future;
	}

	/** True if every result reports success */
	template<typename ResultType>
	bool AllSucceeded(const TArray<ResultType>& Results)
	{
		for (const ResultType& Result : Results)
		{
			if (!Result.bSuccess)
			{
				return false;
			}
		}
		return true;
	}

	/** True if every API response was delivered and is successful */
	template<typename ResponseType>
	bool AllSucceeded(const TArray<TSharedPtr<const ResponseType>>& Responses)
	{
		for (const TSharedPtr<const ResponseType>& Response : Responses)
		{
			if (!Response.IsValid() || !Response->IsSuccessful())
			{
				return false;
			}
		}
		return true;
	}

	/** Completes when every future has completed, with their results in input order. An empty input completes at once. */
	template<typename ResultType>
	TFuture<TArray<ResultType>> WhenAll(TArray<TFuture<ResultType>>&& Futures)
	{
		struct FState
		{
			FutureDetail::TPromiseGuard<TArray<ResultType>> Guard;
			TArray<ResultType> Results;
			std::atomic<int32> Remaining { 0 };
		};

		TSharedRef<FState> State = MakeShared<FState>();
		TFuture<TArray<ResultType>> Future = State->Guard.Promise.GetFuture();
		State->Results.SetNum(Futures.Num());
		State->Remaining = Futures.Num();
		if (Futures.Num() == 0)
		{
			State->Guard.Set();
			return Future;
		}

		for (int32 Index = 0; Index < Futures.Num(); ++Index)
		{
			Futures[Index].Then([State, Index](TFuture<ResultType> Completed)
			{
				State->Results[Index] = Completed.Consume();
				if (--State->Remaining == 0)
				{
					State->Guard.Set(MoveTemp(State->Results));
				}
			});
		}
		return Future;
	}

	/** Completes when every future without a value has completed. An empty input completes at once. */
	inline TFuture<void> WhenAll(TArray<TFuture<void>>&& Futures)
	{
		struct FState
		{
			FutureDetail::TPromiseGuard<void> Guard;
			std::atomic<int32> Remaining { 0 };
		};

		TSharedRef<FState> State = MakeShared<FState>();
		TFuture<void> Future = State->Guard.Promise.GetFuture();
		State->Remaining = Futures.Num();
		if (Futures.Num() == 0)
		{
			State->Guard.Set();
			return Future;
		}

		for (TFuture<void>& Input : Futures)
		{
			Input.Then([State](auto Completed)
			{
				if (--State->Remaining == 0)
				{
					State->Guard.Set();
				}
			});
		}
		return Future;
	}

	/** Completes with the index and result of the first future to complete. An empty input completes at once with INDEX_NONE. */
	template<typename ResultType>
	TFuture<TPair<int32, ResultType>> WhenAny(TArray<TFuture<ResultType>>&& Futures)
	{
		using FFirst = TPair<int32, ResultType>;
		TSharedRef<FutureDetail::TPromiseGuard<FFirst>> Guard = MakeShared<FutureDetail::TPromiseGuard<FFirst>>();
		TFuture<FFirst> Future = Guard->Promise.GetFuture();
		if (Futures.Num() == 0)
		{
			Guard->Set(INDEX_NONE, ResultType());
			return Future;
		}

		for (int32 Index = 0; Index < Futures.Num(); ++Index)
		{
			Futures[Index].Then([Guard, Index](TFuture<ResultType> Completed)
			{
				if (!Guard->bSet)
				{
					Guard->Set(Index, Completed.Consume());
				}
			});
		}
		return Future;
	}

	/** Completes with the index of the first future without a value to complete. An empty input completes at once with INDEX_NONE. */
	inline TFuture<int32> WhenAny(TArray<TFuture<void>>&& Futures)
	{
		TSharedRef<FutureDetail::TPromiseGuard<int32>> Guard = MakeShared<FutureDetail::TPromiseGuard<int32>>();
		TFuture<int32> Future = Guard->Promise.GetFuture();
		if (Futures.Num() == 0)
		{
			Guard->Set(INDEX_NONE);
			return Future;
		}

		for (int32 Index = 0; Index < Futures.Num(); ++Index)
		{
			Futures[Index].Then([Guard, Index](auto Completed)
			{
				Guard->Set(Index);
			});
		}
		return Future;
	}

	/**
	 * Completes with the future's result, or with a default-constructed result (for TResult: undelivered failure) if
	 * it has not completed within Seconds of core ticker time. The original request is not cancelled.
	 */
	template<typename ResultType>
	TFuture<ResultType> Timeout(TFuture<ResultType>&& Future, float Seconds)
	{
		TSharedRef<FutureDetail::TPromiseGuard<ResultType>> Guard = MakeShared<FutureDetail::TPromiseGuard<ResultType>>();
		TFuture<ResultType> Result = Guard->Promise.GetFuture();
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Guard](float)
		{
			Guard->Set();
			return false;
		}), Seconds);
		Future.Then([Guard](TFuture<ResultType> Completed)
		{
			if (!Guard->bSet)
			{
				Guard->Set(Completed.Consume());
			}
		});
		return Result;
	}

	/**
	 * For a future without a value: completes with true when it completes, or with false if it has not completed within
	 * Seconds of core ticker time.
	 */
	inline TFuture<bool> Timeout(TFuture<void>&& Future, float Seconds)
	{
		TSharedRef<FutureDetail::TPromiseGuard<bool>> Guard = MakeShared<FutureDetail::TPromiseGuard<bool>>();
		TFuture<bool> Result = Guard->Promise.GetFuture();
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Guard](float)
		{
			Guard->Set(false);
			return false;
		}), Seconds);
		Future.Then([Guard](auto Completed)
		{
			Guard->Set(true);
		});
		return Result;
	}

	/**
	 * Runs Func(Value), or Func() for a TFuture<void>, when Future completes, but only while Owner is alive.
	 * - Func returning void gives TFuture<void>.
	 * - Func returning TFuture<U> gives TFuture<U> (flattened: completes when the inner future does).
	 * - Func returning U gives TFuture<U>.
	 * If Owner is gone when Future completes, Func does not run and the returned future completes with a
	 * default-constructed value.
	 */
	template<typename ValueType, typename FuncType>
	auto Then(TFuture<ValueType>&& Future, const UObject* Owner, FuncType&& Func)
	{
		using FReturn = typename FutureDetail::TContinuationReturn<std::decay_t<FuncType>&, ValueType>::Type;
		using FIsFuture = FutureDetail::TIsFuture<FReturn>;
		using FOut = typename FIsFuture::ValueType;

		TSharedRef<FutureDetail::TPromiseGuard<FOut>> Guard = MakeShared<FutureDetail::TPromiseGuard<FOut>>();
		TFuture<FOut> Result = Guard->Promise.GetFuture();
		// The engine implements TFuture<void> as a future of int32 and passes that to continuations, hence auto.
		Future.Then([Guard, WeakOwner = TWeakObjectPtr<const UObject>(Owner), Func = Forward<FuncType>(Func)](auto Completed) mutable
		{
			if (!WeakOwner.IsValid())
			{
				Guard->Set();
				return;
			}

			auto RunFunc = [&Func, &Completed]() -> FReturn
			{
				if constexpr (std::is_void_v<ValueType>)
				{
					Completed.Consume();
					return Func();
				}
				else
				{
					return Func(Completed.Consume());
				}
			};

			if constexpr (FIsFuture::value)
			{
				TFuture<FOut> Inner = RunFunc();
				if (!Inner.IsValid())
				{
					Guard->Set();
					return;
				}
				Inner.Then([Guard](auto InnerCompleted)
				{
					if constexpr (std::is_void_v<FOut>)
					{
						InnerCompleted.Consume();
						Guard->Set();
					}
					else
					{
						Guard->Set(InnerCompleted.Consume());
					}
				});
			}
			else if constexpr (std::is_void_v<FOut>)
			{
				RunFunc();
				Guard->Set();
			}
			else
			{
				Guard->Set(RunFunc());
			}
		});
		return Result;
	}
}
