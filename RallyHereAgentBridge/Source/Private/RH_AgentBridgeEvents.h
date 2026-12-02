// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "Containers/RingBuffer.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/OutputDevice.h"

/** One entry of the bridge event buffer, either a captured log line or a notable event raised by the bridge. */
struct FRH_AgentBridgeEvent
{
	int64 Seq = 0;
	FDateTime Time;
	/** True for bridge raised events (login complete, session updated), false for captured log lines. */
	bool bIsEvent = false;
	/** Log category, or the event name for bridge raised events. */
	FString Category;
	ELogVerbosity::Type Verbosity = ELogVerbosity::Log;
	FString Message;
	/** Optional structured payload, only set for bridge raised events. */
	TSharedPtr<FJsonObject> Data;
};

/** Filter for FRH_AgentBridgeEventBuffer::Query. */
struct FRH_AgentBridgeEventQuery
{
	/** Only entries with a sequence number greater than this are returned. */
	int64 Since = 0;
	int32 Limit = 200;
	/** Case insensitive substring match against the category / event name, empty matches everything. */
	FString Category;
	/** Case insensitive substring match against the message, empty matches everything. */
	FString Contains;
	/** Least important verbosity to return. */
	ELogVerbosity::Type MaxVerbosity = ELogVerbosity::All;
	/** 0 = both, 1 = logs only, 2 = events only. */
	int32 TypeFilter = 0;
};

/**
 * Thread safe ring buffer of recent Rally Here log lines and notable events, so that tools can poll
 * GET /events?since=N instead of tailing a log file.
 */
class FRH_AgentBridgeEventBuffer : public FOutputDevice
{
public:
	explicit FRH_AgentBridgeEventBuffer(int32 InCapacity);

	/** Adds a bridge raised event. Game thread only (the payload is not thread safe). */
	int64 AddEvent(const FString& Name, const FString& Message, const TSharedPtr<FJsonObject>& Data = nullptr);

	/** Sequence number of the newest entry, 0 if nothing was recorded yet. */
	int64 GetLatestSeq() const;

	/**
	 * Collects matching entries, oldest first. Game thread only.
	 * @return the sequence number to pass as "since" on the next call.
	 */
	int64 Query(const FRH_AgentBridgeEventQuery& InQuery, TArray<TSharedPtr<FJsonValue>>& OutEntries, int64& OutOldestSeq, bool& bOutTruncated) const;

	/** True if a log line of this category is recorded. */
	bool ShouldCapture(const FName& Category) const;

	// FOutputDevice
	virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override;
	virtual bool CanBeUsedOnAnyThread() const override { return true; }
	virtual bool CanBeUsedOnMultipleThreads() const override { return true; }

	static const TCHAR* VerbosityToString(ELogVerbosity::Type Verbosity);
	static ELogVerbosity::Type VerbosityFromString(const FString& Name, ELogVerbosity::Type Default);

private:
	int64 Push(FRH_AgentBridgeEvent&& Event);

	mutable FCriticalSection Lock;
	TRingBuffer<FRH_AgentBridgeEvent> Events;
	int32 Capacity;
	int64 NextSeq = 1;
	/** Log category prefixes that are recorded. */
	TArray<FString> CategoryPrefixes;
};
