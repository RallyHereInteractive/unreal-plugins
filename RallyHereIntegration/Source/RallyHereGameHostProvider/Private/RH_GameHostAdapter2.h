// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"

#ifdef WITH_RALLYHERE_GAME_HOST_ADAPTER

// the library is loaded at run time, so its functions must not be declared as imports
#define GHA2_API
THIRD_PARTY_INCLUDES_START
#include "game-host-adapter-v2/gha2.h"
THIRD_PARTY_INCLUDES_END

/** Every version 2 function that the SDK calls */
#define FOREACH_RHGHA2_IMPORT_FUNC(op) \
	op(gha2_abi_version) \
	op(gha2_version_string) \
	op(gha2_status_text) \
	op(gha2_config_create) \
	op(gha2_config_destroy) \
	op(gha2_config_set_default) \
	op(gha2_config_load_env) \
	op(gha2_config_load_args) \
	op(gha2_adapter_create) \
	op(gha2_adapter_destroy) \
	op(gha2_tick) \
	op(gha2_connect) \
	op(gha2_provider_name) \
	op(gha2_registration_add) \
	op(gha2_ready) \
	op(gha2_reserve) \
	op(gha2_allocation_accept) \
	op(gha2_self_allocate) \
	op(gha2_request_soft_stop) \
	op(gha2_poll_event) \
	op(gha2_map_set) \
	op(gha2_public_endpoint) \
	op(gha2_stats_set) \
	op(gha2_load_begin) \
	op(gha2_load_end)

/** The functions of a loaded version 2 library */
struct FRH_GameHostAdapter2Api
{
#define RHGHA2_DECLARE_FUNC(funcname) decltype(&::funcname) funcname = nullptr;
	FOREACH_RHGHA2_IMPORT_FUNC(RHGHA2_DECLARE_FUNC)
#undef RHGHA2_DECLARE_FUNC

	/** @brief The library's functions, or null if it cannot be used. The first call loads the library, which is never unloaded */
	static const FRH_GameHostAdapter2Api* Get();

private:
	bool Load();
};

#endif // WITH_RALLYHERE_GAME_HOST_ADAPTER
