// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_AgentBridgeEvents.h"
#include "Misc/ScopeLock.h"

FRH_AgentBridgeEventBuffer::FRH_AgentBridgeEventBuffer(int32 InCapacity)
	: Capacity(FMath::Max(InCapacity, 16))
{
	// LogRallyHere* are the SDK categories, LogRH* covers the session/debug categories and this bridge,
	// LogOnline* is the login OSS and LogAutomation* lets test runs be followed.
	CategoryPrefixes = { TEXT("LogRallyHere"), TEXT("LogRH"), TEXT("LogOnline"), TEXT("LogAutomation") };
	Events.Reserve(Capacity);
}

int64 FRH_AgentBridgeEventBuffer::Push(FRH_AgentBridgeEvent&& Event)
{
	FScopeLock ScopeLock(&Lock);
	Event.Seq = NextSeq++;
	const int64 Seq = Event.Seq;
	if (Events.Num() >= Capacity)
	{
		Events.PopFront();
	}
	Events.Add(MoveTemp(Event));
	return Seq;
}

int64 FRH_AgentBridgeEventBuffer::AddEvent(const FString& Name, const FString& Message, const TSharedPtr<FJsonObject>& Data)
{
	FRH_AgentBridgeEvent Event;
	Event.Time = FDateTime::UtcNow();
	Event.bIsEvent = true;
	Event.Category = Name;
	Event.Verbosity = ELogVerbosity::Display;
	Event.Message = Message;
	Event.Data = Data;
	return Push(MoveTemp(Event));
}

int64 FRH_AgentBridgeEventBuffer::GetLatestSeq() const
{
	FScopeLock ScopeLock(&Lock);
	return NextSeq - 1;
}

bool FRH_AgentBridgeEventBuffer::ShouldCapture(const FName& Category) const
{
	TCHAR CategoryString[NAME_SIZE];
	Category.GetPlainNameString(CategoryString);
	for (const FString& Prefix : CategoryPrefixes)
	{
		if (FCString::Strnicmp(CategoryString, *Prefix, Prefix.Len()) == 0)
		{
			return true;
		}
	}
	return false;
}

void FRH_AgentBridgeEventBuffer::Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category)
{
	if (!ShouldCapture(Category))
	{
		return;
	}

	FRH_AgentBridgeEvent Event;
	Event.Time = FDateTime::UtcNow();
	Event.Category = Category.ToString();
	Event.Verbosity = (ELogVerbosity::Type)(Verbosity & ELogVerbosity::VerbosityMask);
	Event.Message = V;
	Push(MoveTemp(Event));
}

int64 FRH_AgentBridgeEventBuffer::Query(const FRH_AgentBridgeEventQuery& InQuery, TArray<TSharedPtr<FJsonValue>>& OutEntries, int64& OutOldestSeq, bool& bOutTruncated) const
{
	FScopeLock ScopeLock(&Lock);

	OutOldestSeq = Events.Num() > 0 ? Events[0].Seq : 0;
	bOutTruncated = false;
	int64 LastSeq = FMath::Max<int64>(InQuery.Since, 0);

	for (int32 Index = 0; Index < Events.Num(); ++Index)
	{
		const FRH_AgentBridgeEvent& Event = Events[Index];
		if (Event.Seq <= InQuery.Since)
		{
			continue;
		}

		const bool bTypeMatches = InQuery.TypeFilter == 0 || (InQuery.TypeFilter == 2) == Event.bIsEvent;
		const bool bVerbosityMatches = Event.bIsEvent || Event.Verbosity <= InQuery.MaxVerbosity;
		const bool bCategoryMatches = InQuery.Category.IsEmpty() || Event.Category.Contains(InQuery.Category, ESearchCase::IgnoreCase);
		const bool bContainsMatches = InQuery.Contains.IsEmpty() || Event.Message.Contains(InQuery.Contains, ESearchCase::IgnoreCase);

		if (bTypeMatches && bVerbosityMatches && bCategoryMatches && bContainsMatches)
		{
			if (OutEntries.Num() >= InQuery.Limit)
			{
				// Stop before this entry so the caller can continue from LastSeq.
				bOutTruncated = true;
				return LastSeq;
			}

			TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
			Json->SetNumberField(TEXT("seq"), (double)Event.Seq);
			Json->SetStringField(TEXT("time"), Event.Time.ToIso8601());
			Json->SetStringField(TEXT("type"), Event.bIsEvent ? TEXT("event") : TEXT("log"));
			Json->SetStringField(Event.bIsEvent ? TEXT("name") : TEXT("category"), Event.Category);
			if (!Event.bIsEvent)
			{
				Json->SetStringField(TEXT("verbosity"), VerbosityToString(Event.Verbosity));
			}
			Json->SetStringField(TEXT("message"), Event.Message);
			if (Event.Data.IsValid())
			{
				Json->SetObjectField(TEXT("data"), Event.Data);
			}
			OutEntries.Add(MakeShared<FJsonValueObject>(Json));
		}

		LastSeq = Event.Seq;
	}

	return LastSeq;
}

const TCHAR* FRH_AgentBridgeEventBuffer::VerbosityToString(ELogVerbosity::Type Verbosity)
{
	switch (Verbosity & ELogVerbosity::VerbosityMask)
	{
	case ELogVerbosity::Fatal: return TEXT("Fatal");
	case ELogVerbosity::Error: return TEXT("Error");
	case ELogVerbosity::Warning: return TEXT("Warning");
	case ELogVerbosity::Display: return TEXT("Display");
	case ELogVerbosity::Log: return TEXT("Log");
	case ELogVerbosity::Verbose: return TEXT("Verbose");
	case ELogVerbosity::VeryVerbose: return TEXT("VeryVerbose");
	default: return TEXT("Log");
	}
}

ELogVerbosity::Type FRH_AgentBridgeEventBuffer::VerbosityFromString(const FString& Name, ELogVerbosity::Type Default)
{
	static const ELogVerbosity::Type All[] = { ELogVerbosity::Fatal, ELogVerbosity::Error, ELogVerbosity::Warning, ELogVerbosity::Display,
		ELogVerbosity::Log, ELogVerbosity::Verbose, ELogVerbosity::VeryVerbose };
	for (ELogVerbosity::Type Verbosity : All)
	{
		if (Name.Equals(VerbosityToString(Verbosity), ESearchCase::IgnoreCase))
		{
			return Verbosity;
		}
	}
	return Default;
}
