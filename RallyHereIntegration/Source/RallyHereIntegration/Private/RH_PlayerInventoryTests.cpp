// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "CoreMinimal.h"
#include "RH_PlayerInventory.h"

#include <type_traits>
#include <utility>

#if WITH_DEV_AUTOMATION_TESTS

// The filters (tags to count, level item ids) are a separate overload. These checks keep both overloads callable the way
// existing code calls them.
namespace RHPlayerInventoryTests
{
	// C++17 on purpose: projects on older build settings compile the SDK without C++20
	template<typename VoidType, typename... ArgTypes>
	struct TGetInventoryCallable : std::false_type {};

	template<typename... ArgTypes>
	struct TGetInventoryCallable<std::void_t<decltype(std::declval<URH_PlayerInventory&>().GetInventory(std::declval<ArgTypes>()...))>, ArgTypes...> : std::true_type {};

	template<typename... ArgTypes>
	constexpr bool bGetInventoryCallable = TGetInventoryCallable<void, ArgTypes...>::value;

	using FIds = TArray<int32>;
	using FTags = TArray<FString>;
	using FBlock = FRH_OnInventoryUpdateDelegateBlock;

	// without filters
	static_assert(bGetInventoryCallable<>);
	static_assert(bGetInventoryCallable<FTimespan>);
	static_assert(bGetInventoryCallable<FTimespan, bool>);
	static_assert(bGetInventoryCallable<FTimespan, bool, FIds>);
	static_assert(bGetInventoryCallable<FTimespan, bool, FIds, FBlock>);
	static_assert(bGetInventoryCallable<FTimespan, bool, FIds, FBlock::FDelegate>);
	static_assert(bGetInventoryCallable<FTimespan, bool, FIds, FRH_OnInventoryUpdateDynamicDelegate>);

	// with filters
	static_assert(bGetInventoryCallable<FTimespan, bool, FIds, FTags, FIds>);
	static_assert(bGetInventoryCallable<FTimespan, bool, FIds, FTags, FIds, FBlock>);
	static_assert(bGetInventoryCallable<FTimespan, bool, FIds, FTags, FIds, FBlock::FDelegate>);

#if RH_ALLOW_LEGACY_DELEGATE_BLOCKS
	// the old native delegate type
	static_assert(bGetInventoryCallable<FTimespan, bool, FIds, FRH_OnInventoryUpdateDelegate>);
	static_assert(bGetInventoryCallable<FTimespan, bool, FIds, FTags, FIds, FRH_OnInventoryUpdateDelegate>);
#endif

	// empty braces for the filters, as existing callers write them
	inline void CheckBraces(URH_PlayerInventory& Inventory, const FBlock& Delegate)
	{
		Inventory.GetInventory(FTimespan{}, true, { 1 }, Delegate);
		Inventory.GetInventory(FTimespan{}, true, { 1 }, {}, {}, Delegate);
		Inventory.GetInventory(FTimespan{}, true, {}, {}, {}, Delegate);
	}

	// the check itself can fail
	static_assert(!bGetInventoryCallable<FTimespan, bool, FTags>);
}

#endif // WITH_DEV_AUTOMATION_TESTS
