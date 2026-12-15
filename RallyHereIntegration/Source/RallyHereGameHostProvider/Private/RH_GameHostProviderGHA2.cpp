// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_GameHostProviderGHA2.h"

#ifdef WITH_RALLYHERE_GAME_HOST_ADAPTER

#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "RH_GameHostAdapter2.h"
#include "UObject/UObjectGlobals.h"

namespace RHGameHostProviderGHA2
{
	/** How long a reservation waits for the hosting system to report the public address */
	constexpr double ReservationAddressTimeoutSeconds = 60.0;

	/** The library's functions. Only used by providers, which are only valid when it is loaded */
	const FRH_GameHostAdapter2Api& Api()
	{
		const FRH_GameHostAdapter2Api* Loaded = FRH_GameHostAdapter2Api::Get();
		check(Loaded != nullptr);
		return *Loaded;
	}

	FString ToString(const gha2_str& Str)
	{
		if (Str.ptr == nullptr || Str.len == 0)
		{
			return FString();
		}
		const FUTF8ToTCHAR Converted(Str.ptr, static_cast<int32>(Str.len));
		return FString(Converted.Length(), Converted.Get());
	}

	FString StatusText(gha2_status Status)
	{
		return FString(UTF8_TO_TCHAR(Api().gha2_status_text(Status)));
	}

	/** A string in the library's form, which keeps the converted text alive */
	struct FUtf8Arg
	{
		explicit FUtf8Arg(const FString& In) : Converted(*In) {}
		gha2_str Get() const { return gha2_str{ reinterpret_cast<const char*>(Converted.Get()), static_cast<size_t>(Converted.Length()) }; }

	private:
		FTCHARToUTF8 Converted;
	};

	void OnLog(void*, gha2_log_level Level, gha2_str Target, gha2_str Message)
	{
		const FString TargetText = ToString(Target);
		const FString MessageText = ToString(Message);
		switch (Level)
		{
		case GHA2_LOG_ERROR:
			UE_LOG(LogRHGameHostProvider, Error, TEXT("[GameHostAdapter2] %s: %s"), *TargetText, *MessageText);
			break;
		case GHA2_LOG_WARN:
			UE_LOG(LogRHGameHostProvider, Warning, TEXT("[GameHostAdapter2] %s: %s"), *TargetText, *MessageText);
			break;
		case GHA2_LOG_INFO:
			UE_LOG(LogRHGameHostProvider, Log, TEXT("[GameHostAdapter2] %s: %s"), *TargetText, *MessageText);
			break;
		case GHA2_LOG_DEBUG:
			UE_LOG(LogRHGameHostProvider, Verbose, TEXT("[GameHostAdapter2] %s: %s"), *TargetText, *MessageText);
			break;
		default:
			UE_LOG(LogRHGameHostProvider, VeryVerbose, TEXT("[GameHostAdapter2] %s: %s"), *TargetText, *MessageText);
			break;
		}
	}

	/** Fill in the library's config. The SDK's own values are defaults, so whatever a person configures wins */
	bool FillConfig(gha2_config* Config, const FString& Commandline)
	{
		auto Check = [](const TCHAR* What, gha2_status Status)
		{
			if (Status != GHA2_OK)
			{
				UE_LOG(LogRHGameHostProvider, Error, TEXT("[GameHostAdapter2] Invalid configuration from %s: %s"), What, *StatusText(Status));
			}
			return Status == GHA2_OK;
		};
		auto SetDefault = [&Check, Config](const TCHAR* Key, const FString& Value)
		{
			const FUtf8Arg KeyArg{ FString(Key) };
			const FUtf8Arg ValueArg(Value);
			return Check(Key, Api().gha2_config_set_default(Config, KeyArg.Get(), ValueArg.Get()));
		};

		bool bOk = true;
		FString Value;
		if (FParse::Value(*Commandline, TEXT("rallyhereurl="), Value) && !Value.IsEmpty())
		{
			bOk &= SetDefault(TEXT("rallyhere.url"), Value);
		}
		if (FParse::Value(*Commandline, TEXT("rhuseragent="), Value) && !Value.IsEmpty())
		{
			bOk &= SetDefault(TEXT("user_agent"), Value);
		}
		if (UE_LOG_ACTIVE(LogRHGameHostProvider, VeryVerbose))
		{
			bOk &= SetDefault(TEXT("log.level"), TEXT("trace"));
		}
		else if (UE_LOG_ACTIVE(LogRHGameHostProvider, Verbose))
		{
			bOk &= SetDefault(TEXT("log.level"), TEXT("debug"));
		}

		const FUtf8Arg CommandlineArg(Commandline);
		bOk &= Check(TEXT("the environment"), Api().gha2_config_load_env(Config));
		bOk &= Check(TEXT("the command line"), Api().gha2_config_load_args(Config, CommandlineArg.Get()));
		return bOk;
	}
}

using namespace RHGameHostProviderGHA2;

struct FRH_GameHostProviderGHA2::FEvent
{
	uint32 Kind = 0;
	uint64_t Op = 0;
	uint64_t Registration = 0;
	gha2_status Status = GHA2_OK;
	int32 HttpStatus = 0;
	FString Message;
	TMap<FString, FString> Values;

	explicit FEvent(const gha2_event& In)
		: Kind(In.kind)
		, Op(In.op)
		, Registration(In.registration)
		, Status(In.status)
		, HttpStatus(In.http_status)
		, Message(ToString(In.message))
	{
		for (size_t i = 0; i < In.values_len; ++i)
		{
			Values.Add(ToString(In.values[i].key), ToString(In.values[i].value));
		}
	}

	TOptional<FString> Find(const ANSICHAR* Key) const
	{
		const FString* Value = Values.Find(FString(ANSI_TO_TCHAR(Key)));
		return Value != nullptr && !Value->IsEmpty() ? TOptional<FString>(*Value) : TOptional<FString>();
	}

	FString Describe() const
	{
		FString Text = StatusText(Status);
		if (HttpStatus != 0)
		{
			Text += FString::Printf(TEXT(" (HTTP %d)"), HttpStatus);
		}
		if (!Message.IsEmpty())
		{
			Text += TEXT(": ") + Message;
		}
		return Text;
	}
};

bool FRH_GameHostProviderGHA2::IsAvailable()
{
	return FRH_GameHostAdapter2Api::Get() != nullptr;
}

FRH_GameHostProviderGHA2::FRH_GameHostProviderGHA2(const FString& Commandline)
	: IRH_GameHostProviderInterface(Commandline)
{
	if (!IsAvailable())
	{
		return;
	}

	gha2_config* Config = nullptr;
	if (Api().gha2_config_create(&Config) == GHA2_OK && FillConfig(Config, Commandline))
	{
		gha2_adapter_options Options{};
		Options.struct_size = sizeof(Options);
		Options.log = &OnLog;

		const gha2_status Status = Api().gha2_adapter_create(Config, &Options, &Adapter);
		if (Status != GHA2_OK)
		{
			Adapter = nullptr;
			UE_LOG(LogRHGameHostProvider, Error, TEXT("[%s] Could not create the game host adapter: %s"), ANSI_TO_TCHAR(__FUNCTION__), *StatusText(Status));
		}
	}
	Api().gha2_config_destroy(Config);

	if (Adapter != nullptr)
	{
		UE_LOG(LogRHGameHostProvider, Log, TEXT("[%s] Using EXPERIMENTAL game host adapter version 2 with hosting system %s"), ANSI_TO_TCHAR(__FUNCTION__), UTF8_TO_TCHAR(Api().gha2_provider_name(Adapter)));

		PreLoadMapHandle = FCoreUObjectDelegates::PreLoadMap.AddRaw(this, &FRH_GameHostProviderGHA2::OnPreLoadMap);
		PostLoadMapHandle = FCoreUObjectDelegates::PostLoadMapWithWorld.AddRaw(this, &FRH_GameHostProviderGHA2::OnPostLoadMap);
	}
}

FRH_GameHostProviderGHA2::~FRH_GameHostProviderGHA2()
{
	FCoreUObjectDelegates::PreLoadMap.Remove(PreLoadMapHandle);
	FCoreUObjectDelegates::PostLoadMapWithWorld.Remove(PostLoadMapHandle);

	if (Adapter != nullptr)
	{
		Api().gha2_adapter_destroy(Adapter);
		Adapter = nullptr;
	}
}

TStatId FRH_GameHostProviderGHA2::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(FRH_GameHostProviderGHA2, STATGROUP_TaskGraphTasks);
}

void FRH_GameHostProviderGHA2::Tick(float DeltaTime)
{
	if (!IsTickable())
	{
		return;
	}

	// a map load blocks the game thread, so one that is still open when we tick has failed without a notification
	EndLoad();

	UpdateStats();

	const gha2_status Status = Api().gha2_tick(Adapter);
	if (Status != GHA2_OK)
	{
		UE_LOG(LogRHGameHostProvider, Error, TEXT("[%s] Failed tick: %s"), ANSI_TO_TCHAR(__FUNCTION__), *StatusText(Status));
		bFailed = true;
		OnProviderHardStopRequested.ExecuteIfBound();
		return;
	}

	const TWeakPtr<bool> Alive = AliveToken;
	for (;;)
	{
		gha2_event Raw{};
		Raw.struct_size = sizeof(Raw);
		if (Api().gha2_poll_event(Adapter, &Raw) == 0)
		{
			break;
		}

		HandleEvent(FEvent(Raw));
		if (!Alive.IsValid())
		{
			return;
		}
	}

	TryCompleteReservation();
}

void FRH_GameHostProviderGHA2::HandleEvent(const FEvent& Event)
{
	switch (Event.Kind)
	{
	case GHA2_EVENT_OP_COMPLETED:
		HandleOpCompleted(Event);
		break;

	case GHA2_EVENT_ALLOCATED:
		HandleAllocated(Event);
		break;

	case GHA2_EVENT_SOFT_STOP:
		UE_LOG(LogRHGameHostProvider, Log, TEXT("[%s] Soft stop requested"), ANSI_TO_TCHAR(__FUNCTION__));
		OnProviderSoftStopRequested.ExecuteIfBound();
		break;

	case GHA2_EVENT_DEALLOCATED:
		// this process serves one session, so there is nothing left to do without it
		UE_LOG(LogRHGameHostProvider, Warning, TEXT("[%s] The hosting system took the session away, stopping"), ANSI_TO_TCHAR(__FUNCTION__));
		OnProviderSoftStopRequested.ExecuteIfBound();
		break;

	case GHA2_EVENT_PROVIDER_LOST:
		if (bAllocated)
		{
			// the match can go on without the hosting system, and the library keeps trying to reach it
			UE_LOG(LogRHGameHostProvider, Warning, TEXT("[%s] Lost the hosting system while allocated: %s"), ANSI_TO_TCHAR(__FUNCTION__), *Event.Describe());
		}
		else
		{
			UE_LOG(LogRHGameHostProvider, Error, TEXT("[%s] Lost the hosting system before an allocation: %s"), ANSI_TO_TCHAR(__FUNCTION__), *Event.Describe());
			OnProviderAllocationComplete.ExecuteIfBound(ERH_AllocationStatus::Failed, FRH_GameHostAllocationInfo());
		}
		break;

	default:
		// newer libraries may add kinds, which callers are to ignore
		UE_LOG(LogRHGameHostProvider, Verbose, TEXT("[%s] Ignoring event kind %u"), ANSI_TO_TCHAR(__FUNCTION__), Event.Kind);
		break;
	}
}

void FRH_GameHostProviderGHA2::HandleOpCompleted(const FEvent& Event)
{
	const bool bSuccess = Event.Status == GHA2_OK;
	auto TakeOp = [&Event, bSuccess](uint64_t& Op, const TCHAR* Name)
	{
		if (Op == 0 || Op != Event.Op)
		{
			return false;
		}
		Op = 0;
		if (bSuccess)
		{
			UE_LOG(LogRHGameHostProvider, Log, TEXT("[GameHostAdapter2] %s succeeded"), Name);
		}
		else
		{
			UE_LOG(LogRHGameHostProvider, Error, TEXT("[GameHostAdapter2] %s failed: %s"), Name, *Event.Describe());
		}
		return true;
	};

	if (TakeOp(ConnectOp, TEXT("Connect")))
	{
		OnProviderConnectComplete.ExecuteIfBound(bSuccess);
	}
	else if (TakeOp(RegisterOp, TEXT("Register")))
	{
		OnProviderRegisterComplete.ExecuteIfBound(bSuccess);
	}
	else if (TakeOp(ReserveOp, TEXT("Reserve")))
	{
		if (bSuccess)
		{
			// completed at the end of this tick if the address is known, or by a later one
			ReservationAddressDeadline = FPlatformTime::Seconds() + ReservationAddressTimeoutSeconds;
		}
		else
		{
			OnProviderReservationComplete.ExecuteIfBound(false, FRH_GameHostAllocationInfo());
		}
	}
	else if (TakeOp(SelfAllocateOp, TEXT("Self allocate")))
	{
		bAllocated |= bSuccess;
		OnProviderSelfAllocateComplete.ExecuteIfBound(bSuccess);
	}
	else if (!bSuccess)
	{
		// stats and info, which the server can run without
		UE_LOG(LogRHGameHostProvider, Verbose, TEXT("[%s] Operation %llu failed: %s"), ANSI_TO_TCHAR(__FUNCTION__), static_cast<uint64>(Event.Op), *Event.Describe());
	}
}

void FRH_GameHostProviderGHA2::BeginConnecting()
{
	gha2_status Status = GHA2_OK;
	ConnectOp = Api().gha2_connect(Adapter, &Status);
	if (ConnectOp == 0)
	{
		UE_LOG(LogRHGameHostProvider, Error, TEXT("[%s] Could not connect: %s"), ANSI_TO_TCHAR(__FUNCTION__), *StatusText(Status));
		OnProviderConnectComplete.ExecuteIfBound(false);
	}
}

void FRH_GameHostProviderGHA2::BeginRegister()
{
	Mode = EMode::Registered;

	// the hosting system may have allocated the server before it started. It is then in use already, and must not be offered again
	if (PendingAllocation.IsSet())
	{
		const FRH_GameHostAllocationInfo AllocationInfo = PendingAllocation.GetValue();
		PendingAllocation.Reset();

		SendInitialStats();

		const TWeakPtr<bool> Alive = AliveToken;
		OnProviderRegisterComplete.ExecuteIfBound(true);
		if (Alive.IsValid())
		{
			CompleteAllocation(AllocationInfo);
		}
		return;
	}

	if (EnsureRegistration())
	{
		gha2_status Status = GHA2_OK;
		RegisterOp = Api().gha2_ready(Adapter, Registration, &Status);
		if (RegisterOp != 0)
		{
			return;
		}
		UE_LOG(LogRHGameHostProvider, Error, TEXT("[%s] Could not register: %s"), ANSI_TO_TCHAR(__FUNCTION__), *StatusText(Status));
	}
	OnProviderRegisterComplete.ExecuteIfBound(false);
}

void FRH_GameHostProviderGHA2::HandleAllocated(const FEvent& Event)
{
	FRH_GameHostAllocationInfo AllocationInfo;
	AllocationInfo.AllocationId = Event.Find(GHA2_ALLOC_ALLOCATION_ID);
	AllocationInfo.SessionId = Event.Find(GHA2_ALLOC_SESSION_ID);
	AllocationInfo.PublicHost = Event.Find(GHA2_ALLOC_PUBLIC_HOST);
	AllocationInfo.PublicPort = Event.Find(GHA2_ALLOC_PUBLIC_PORT);
	Registration = Event.Registration;

	switch (Mode)
	{
	case EMode::None:
		UE_LOG(LogRHGameHostProvider, Log, TEXT("[%s] The server was already allocated when it started"), ANSI_TO_TCHAR(__FUNCTION__));
		PendingAllocation = AllocationInfo;
		break;

	case EMode::Registered:
		CompleteAllocation(AllocationInfo);
		break;

	case EMode::Reserved:
		// the server makes its own session, a second one would conflict with it
		UE_LOG(LogRHGameHostProvider, Warning, TEXT("[%s] Ignoring allocation %s, the server is reserved for its own session"), ANSI_TO_TCHAR(__FUNCTION__), *AllocationInfo.AllocationId.Get(TEXT("<UNSET>")));
		break;
	}
}

void FRH_GameHostProviderGHA2::CompleteAllocation(const FRH_GameHostAllocationInfo& InAllocationInfo)
{
	FRH_GameHostAllocationInfo AllocationInfo = InAllocationInfo;
	AddPublicEndpoint(AllocationInfo);
	bAllocated = true;

	const gha2_status Status = Api().gha2_allocation_accept(Adapter, Registration);
	if (Status != GHA2_OK)
	{
		UE_LOG(LogRHGameHostProvider, Warning, TEXT("[%s] Could not accept the allocation: %s"), ANSI_TO_TCHAR(__FUNCTION__), *StatusText(Status));
	}

	OnProviderAllocationComplete.ExecuteIfBound(ERH_AllocationStatus::Success, AllocationInfo);
}

void FRH_GameHostProviderGHA2::BeginReservation()
{
	Mode = EMode::Reserved;

	if (EnsureRegistration())
	{
		// held until the server allocates itself
		gha2_status Status = GHA2_OK;
		ReserveOp = Api().gha2_reserve(Adapter, Registration, 0, &Status);
		if (ReserveOp != 0)
		{
			return;
		}
		UE_LOG(LogRHGameHostProvider, Error, TEXT("[%s] Could not reserve: %s"), ANSI_TO_TCHAR(__FUNCTION__), *StatusText(Status));
	}
	OnProviderReservationComplete.ExecuteIfBound(false, FRH_GameHostAllocationInfo());
}

void FRH_GameHostProviderGHA2::TryCompleteReservation()
{
	if (ReservationAddressDeadline == 0.0)
	{
		return;
	}

	FRH_GameHostAllocationInfo ReservationInfo;
	AddPublicEndpoint(ReservationInfo);

	const bool bHasAddress = ReservationInfo.PublicHost.IsSet();
	if (!bHasAddress && FPlatformTime::Seconds() < ReservationAddressDeadline)
	{
		return;
	}

	ReservationAddressDeadline = 0.0;
	if (!bHasAddress)
	{
		UE_LOG(LogRHGameHostProvider, Error, TEXT("[%s] The hosting system did not report a public address within %.0f seconds. Set -gha2.public.host= and -gha2.public.port= if it has none"), ANSI_TO_TCHAR(__FUNCTION__), ReservationAddressTimeoutSeconds);
	}
	OnProviderReservationComplete.ExecuteIfBound(bHasAddress, ReservationInfo);
}

void FRH_GameHostProviderGHA2::BeginSelfAllocate()
{
	gha2_status Status = GHA2_OK;
	SelfAllocateOp = Api().gha2_self_allocate(Adapter, Registration, &Status);
	if (SelfAllocateOp == 0)
	{
		UE_LOG(LogRHGameHostProvider, Error, TEXT("[%s] Could not self allocate: %s"), ANSI_TO_TCHAR(__FUNCTION__), *StatusText(Status));
		OnProviderSelfAllocateComplete.ExecuteIfBound(false);
	}
}

void FRH_GameHostProviderGHA2::NotifySoftStopRequested()
{
	// comes back as a soft stop event in the next tick
	if (Adapter != nullptr)
	{
		Api().gha2_request_soft_stop(Adapter);
	}
}

void FRH_GameHostProviderGHA2::AddPublicEndpoint(FRH_GameHostAllocationInfo& Info) const
{
	if (Info.PublicHost.IsSet())
	{
		return;
	}

	gha2_endpoint Endpoint{};
	Endpoint.struct_size = sizeof(Endpoint);
	if (Api().gha2_public_endpoint(Adapter, &Endpoint) == GHA2_OK && Endpoint.host.len > 0)
	{
		Info.PublicHost = ToString(Endpoint.host);
		if (!Info.PublicPort.IsSet() && Endpoint.port != 0)
		{
			Info.PublicPort = FString::FromInt(Endpoint.port);
		}
	}
}

bool FRH_GameHostProviderGHA2::EnsureRegistration()
{
	if (Registration == 0)
	{
		const gha2_status Status = Api().gha2_registration_add(Adapter, &Registration);
		if (Status != GHA2_OK)
		{
			Registration = 0;
			UE_LOG(LogRHGameHostProvider, Error, TEXT("[%s] Could not add a registration: %s"), ANSI_TO_TCHAR(__FUNCTION__), *StatusText(Status));
			return false;
		}
	}

	SendInitialStats();
	UpdateStats();
	return true;
}

void FRH_GameHostProviderGHA2::SendInitialStats()
{
	if (bSentInitialStats)
	{
		return;
	}
	bSentInitialStats = true;

	const FUtf8Arg Name(FApp::GetInstanceId().ToString());
	const FUtf8Arg Folder(FPaths::LaunchDir());
	const FUtf8Arg Game{ FString(FApp::GetProjectName()) };

	gha2_stats Stats{};
	Stats.struct_size = sizeof(Stats);
	Stats.name = Name.Get();
	Stats.folder = Folder.Get();
	Stats.game = Game.Get();
	Stats.visibility = 0;
	Stats.server_type = IsRunningDedicatedServer() ? 'd' : 'l';
	Stats.environment = PLATFORM_WINDOWS ? 'w' : 'l';
	Stats.provided = GHA2_STATS_NAME | GHA2_STATS_FOLDER | GHA2_STATS_GAME | GHA2_STATS_VISIBILITY | GHA2_STATS_SERVER_TYPE | GHA2_STATS_ENVIRONMENT;

	gha2_status Status = GHA2_OK;
	if (Api().gha2_stats_set(Adapter, Registration, &Stats, &Status) == 0)
	{
		UE_LOG(LogRHGameHostProvider, Warning, TEXT("[%s] Could not set stats: %s"), ANSI_TO_TCHAR(__FUNCTION__), *StatusText(Status));
	}
}

void FRH_GameHostProviderGHA2::UpdateStats()
{
	// stats belong to a registration
	if (Registration == 0)
	{
		return;
	}

	// Healthy is not passed on: the library reports health itself, for as long as it is ticked
	FRH_GameHostProviderStats Current;
	OnProviderStats.ExecuteIfBound(Current);

	const bool bStatsChanged = Current.Map != SentStats.Map
		|| Current.SessionCompatibilityVersion != SentStats.SessionCompatibilityVersion
		|| Current.PlayerCount != SentStats.PlayerCount
		|| Current.MaxPlayerCount != SentStats.MaxPlayerCount
		|| Current.BotCount != SentStats.BotCount
		|| Current.Private != SentStats.Private
		|| Current.AntiCheatEnabled != SentStats.AntiCheatEnabled;
	const bool bGameModeChanged = Current.GameMode.IsSet() && Current.GameMode != SentStats.GameMode;
	SentStats = Current;

	if (bStatsChanged)
	{
		const FUtf8Arg Map(Current.Map.Get(FString()));
		const FUtf8Arg Version(Current.SessionCompatibilityVersion.Get(FString()));

		gha2_stats Stats{};
		Stats.struct_size = sizeof(Stats);
		if (Current.Map.IsSet())
		{
			Stats.map = Map.Get();
			Stats.provided |= GHA2_STATS_MAP;
		}
		if (Current.SessionCompatibilityVersion.IsSet())
		{
			Stats.version = Version.Get();
			Stats.provided |= GHA2_STATS_VERSION;
		}
		if (Current.PlayerCount.IsSet())
		{
			Stats.players = Current.PlayerCount.GetValue();
			Stats.provided |= GHA2_STATS_PLAYERS;
		}
		if (Current.MaxPlayerCount.IsSet())
		{
			Stats.max_players = Current.MaxPlayerCount.GetValue();
			Stats.provided |= GHA2_STATS_MAX_PLAYERS;
		}
		if (Current.BotCount.IsSet())
		{
			Stats.bots = Current.BotCount.GetValue();
			Stats.provided |= GHA2_STATS_BOTS;
		}
		if (Current.Private.IsSet())
		{
			Stats.visibility = Current.Private.GetValue() ? 1 : 0;
			Stats.provided |= GHA2_STATS_VISIBILITY;
		}
		if (Current.AntiCheatEnabled.IsSet())
		{
			Stats.anticheat = Current.AntiCheatEnabled.GetValue() ? 1 : 0;
			Stats.provided |= GHA2_STATS_ANTICHEAT;
		}

		gha2_status Status = GHA2_OK;
		if (Api().gha2_stats_set(Adapter, Registration, &Stats, &Status) == 0)
		{
			UE_LOG(LogRHGameHostProvider, Warning, TEXT("[%s] Could not set stats: %s"), ANSI_TO_TCHAR(__FUNCTION__), *StatusText(Status));
		}
	}

	if (bGameModeChanged)
	{
		const FUtf8Arg Key{ FString(TEXT("game_mode")) };
		const FUtf8Arg Value(Current.GameMode.GetValue());
		const gha2_kv Entry{ Key.Get(), Value.Get() };

		gha2_status Status = GHA2_OK;
		if (Api().gha2_map_set(Adapter, GHA2_MAP_ADDITIONAL_INFO, &Entry, 1, &Status) == 0)
		{
			UE_LOG(LogRHGameHostProvider, Verbose, TEXT("[%s] Could not set additional info: %s"), ANSI_TO_TCHAR(__FUNCTION__), *StatusText(Status));
		}
	}
}

void FRH_GameHostProviderGHA2::OnPreLoadMap(const FString& MapName)
{
	// nothing ticks during a map load, which must not look like a hang. Fails if the config turned this off
	if (Load == 0 && Api().gha2_load_begin(Adapter, 0, &Load) != GHA2_OK)
	{
		Load = 0;
	}
}

void FRH_GameHostProviderGHA2::OnPostLoadMap(UWorld* World)
{
	EndLoad();
}

void FRH_GameHostProviderGHA2::EndLoad()
{
	if (Load != 0)
	{
		Api().gha2_load_end(Adapter, Load);
		Load = 0;
	}
}

#endif // WITH_RALLYHERE_GAME_HOST_ADAPTER
