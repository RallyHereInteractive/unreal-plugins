// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "RH_GameHostProviderInterface.h"
#include "Tickable.h"

#ifdef WITH_RALLYHERE_GAME_HOST_ADAPTER

struct gha2_adapter;

/** @ingroup GameHostProviderInterface
 *  @{
 */

/**
 * Implementation of IRH_GameHostProviderInterface for version 2 of the GameHostAdapter library.
 *
 * EXPERIMENTAL, and only used when the server is started with -rh.ghaversion=2. FRH_GameHostProviderGHA (version 1) is the default.
 *
 * The version 2 library does not ship with the plugin: name it with -gamehostadapterlibpath=, or put it beside the server executable.
 * It is configured with -gha2.<key>=<value> arguments, GHA2_<KEY> environment variables or a config file, and ignores version 1's arguments.
 */
class RALLYHEREGAMEHOSTPROVIDER_API FRH_GameHostProviderGHA2 : public IRH_GameHostProviderInterface, public FTickableGameObject
{
public:
	FRH_GameHostProviderGHA2(const FString& Commandline);
	virtual ~FRH_GameHostProviderGHA2();

	FRH_GameHostProviderGHA2(const FRH_GameHostProviderGHA2&) = delete;
	FRH_GameHostProviderGHA2& operator=(const FRH_GameHostProviderGHA2&) = delete;

	/** @brief Whether a usable version 2 library is loaded. The first call attempts to load it, and logs why if it cannot */
	static bool IsAvailable();

	virtual bool IsValid() const override { return Adapter != nullptr; }

	virtual void BeginConnecting() override;
	virtual void BeginRegister() override;
	virtual void BeginReservation() override;
	virtual void BeginSelfAllocate() override;

	virtual void NotifySoftStopRequested() override;

	/** @brief FTickableGameObject interface - Ticks the object */
	virtual void Tick(float DeltaTime) override;
	/** @brief FTickableGameObject interface - Determines whether the object is tickable */
	virtual bool IsTickable() const override { return Adapter != nullptr && !bFailed; }
	/** @brief FTickableGameObject interface - A paused game must still tick, or the hosting system is told that the server hangs */
	virtual bool IsTickableWhenPaused() const override { return true; }
	/** @brief FTickableGameObject interface - Provides a TStatId for tracking execution time of ticking */
	virtual TStatId GetStatId() const override;

protected:
	/** A copy of one library event. The library's own strings only live until the next event is taken */
	struct FEvent;

	/** Which way the server was asked to get its session */
	enum class EMode : uint8
	{
		None,
		Registered,
		Reserved
	};

	void HandleEvent(const FEvent& Event);
	void HandleOpCompleted(const FEvent& Event);
	void HandleAllocated(const FEvent& Event);

	void CompleteAllocation(const FRH_GameHostAllocationInfo& InAllocationInfo);
	/** Complete the reservation once the hosting system has reported the public address, which the session needs */
	void TryCompleteReservation();

	/** Make sure there is a registration, and that it has stats before it is offered to the hosting system */
	bool EnsureRegistration();
	void SendInitialStats();
	/** Collect stats from the game, and send them if they changed */
	void UpdateStats();

	void OnPreLoadMap(const FString& MapName);
	void OnPostLoadMap(UWorld* World);
	void EndLoad();

	/** Fill in the address from the hosting system if the info does not have one */
	void AddPublicEndpoint(FRH_GameHostAllocationInfo& Info) const;

	gha2_adapter* Adapter = nullptr;

	/** The one registration that this process serves, 0 until there is one */
	uint64_t Registration = 0;
	EMode Mode = EMode::None;

	/** Operations in progress, 0 for none */
	uint64_t ConnectOp = 0;
	uint64_t RegisterOp = 0;
	uint64_t ReserveOp = 0;
	uint64_t SelfAllocateOp = 0;

	/** Set when the hosting system allocated the server before BeginRegister was called */
	TOptional<FRH_GameHostAllocationInfo> PendingAllocation;
	/** When to stop waiting for the public address of a reservation, 0 when not waiting */
	double ReservationAddressDeadline = 0.0;
	bool bAllocated = false;
	/** The library failed and a hard stop was requested */
	bool bFailed = false;

	bool bSentInitialStats = false;
	FRH_GameHostProviderStats SentStats;

	/** The map load in progress, 0 for none */
	uint64_t Load = 0;
	FDelegateHandle PreLoadMapHandle;
	FDelegateHandle PostLoadMapHandle;

	/** Expires with this object. Callbacks may destroy the provider, so check it before touching members after one */
	TSharedRef<bool> AliveToken = MakeShared<bool>(true);
};

/** @} */

#endif // WITH_RALLYHERE_GAME_HOST_ADAPTER
