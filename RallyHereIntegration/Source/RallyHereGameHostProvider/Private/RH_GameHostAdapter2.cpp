// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_GameHostAdapter2.h"

#ifdef WITH_RALLYHERE_GAME_HOST_ADAPTER

#include "HAL/PlatformProcess.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "RH_GameHostProviderInterface.h"

const FRH_GameHostAdapter2Api* FRH_GameHostAdapter2Api::Get()
{
	static FRH_GameHostAdapter2Api Api;
	static const bool bLoaded = Api.Load();
	return bLoaded ? &Api : nullptr;
}

bool FRH_GameHostAdapter2Api::Load()
{
	FString LibPath;
	if (!FParse::Value(FCommandLine::Get(), TEXT("gamehostadapterlibpath="), LibPath))
	{
#if PLATFORM_WINDOWS
		const TCHAR* LibName = TEXT("game-host-adapter.dll");
#else
		const TCHAR* LibName = TEXT("libgame-host-adapter.so");
#endif
		LibPath = FPaths::Combine(FPaths::GetPath(FPlatformProcess::ExecutablePath()), LibName);
	}

	void* Handle = FPlatformProcess::GetDllHandle(*LibPath);
	if (Handle == nullptr)
	{
		UE_LOG(LogRHGameHostProvider, Error, TEXT("[%s] Could not load the version 2 game host adapter from %s. Name it with -gamehostadapterlibpath="), ANSI_TO_TCHAR(__FUNCTION__), *LibPath);
		return false;
	}

	// both versions use the same file name, this function is what tells them apart
	*(void**)(&gha2_abi_version) = FPlatformProcess::GetDllExport(Handle, TEXT("gha2_abi_version"));
	if (gha2_abi_version == nullptr)
	{
		UE_LOG(LogRHGameHostProvider, Error, TEXT("[%s] %s is version 1 of the game host adapter, but -rh.ghaversion=2 needs version 2. Name it with -gamehostadapterlibpath="), ANSI_TO_TCHAR(__FUNCTION__), *LibPath);
		return false;
	}

	const uint32 Version = gha2_abi_version();
	const uint32 Major = Version >> 16;
	const uint32 Minor = Version & 0xFFFF;
	if (Major != GHA2_ABI_VERSION_MAJOR || Minor < GHA2_ABI_VERSION_MINOR)
	{
		UE_LOG(LogRHGameHostProvider, Error, TEXT("[%s] %s has interface %u.%u, but this SDK needs %d.%d or a later %d.x"), ANSI_TO_TCHAR(__FUNCTION__), *LibPath, Major, Minor
			, GHA2_ABI_VERSION_MAJOR, GHA2_ABI_VERSION_MINOR, GHA2_ABI_VERSION_MAJOR);
		return false;
	}

	bool bFoundAll = true;
#define RHGHA2_IMPORT_FUNC(funcname) \
	*(void**)(&funcname) = FPlatformProcess::GetDllExport(Handle, TEXT(#funcname)); \
	if (funcname == nullptr) \
	{ \
		UE_LOG(LogRHGameHostProvider, Error, TEXT("[%s] %s does not export %s"), ANSI_TO_TCHAR(__FUNCTION__), *LibPath, TEXT(#funcname)); \
		bFoundAll = false; \
	}
	FOREACH_RHGHA2_IMPORT_FUNC(RHGHA2_IMPORT_FUNC)
#undef RHGHA2_IMPORT_FUNC

	if (bFoundAll)
	{
		UE_LOG(LogRHGameHostProvider, Log, TEXT("[%s] Loaded game host adapter %s, interface %u.%u, from %s"), ANSI_TO_TCHAR(__FUNCTION__), UTF8_TO_TCHAR(gha2_version_string()), Major, Minor, *LibPath);
	}
	return bFoundAll;
}

#endif // WITH_RALLYHERE_GAME_HOST_ADAPTER
