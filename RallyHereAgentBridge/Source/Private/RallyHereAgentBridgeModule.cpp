// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RallyHereAgentBridgeModule.h"
#include "RH_AgentBridgeServer.h"
#include "RH_AgentBridgeLog.h"
#include "Engine/Engine.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Parse.h"
#include "Modules/ModuleManager.h"

DEFINE_LOG_CATEGORY(LogRallyHereAgentBridge);

IMPLEMENT_MODULE(FRallyHereAgentBridgeModule, RallyHereAgentBridge);

void FRallyHereAgentBridgeModule::StartupModule()
{
#if UE_BUILD_SHIPPING
	return;
#else
	const TCHAR* CommandLine = FCommandLine::Get();

	uint32 ParsedPort = 0;
	if (FParse::Value(CommandLine, TEXT("rh.agentbridge="), ParsedPort) && ParsedPort > 0)
	{
		Port = ParsedPort;
	}
	else if (FParse::Param(CommandLine, TEXT("rh.agentbridge")))
	{
		Port = DefaultPort;
	}

	if (Port == 0 || IsRunningCommandlet())
	{
		return;
	}

	if (GEngine != nullptr)
	{
		StartServer();
	}
	else
	{
		// The module loads before the engine exists, the server needs GEngine for everything it does.
		PostEngineInitHandle = FCoreDelegates::OnPostEngineInit.AddRaw(this, &FRallyHereAgentBridgeModule::StartServer);
	}
#endif
}

void FRallyHereAgentBridgeModule::ShutdownModule()
{
	if (PostEngineInitHandle.IsValid())
	{
		FCoreDelegates::OnPostEngineInit.Remove(PostEngineInitHandle);
		PostEngineInitHandle.Reset();
	}

	if (Server.IsValid())
	{
		Server->Stop();
		Server.Reset();
	}
}

void FRallyHereAgentBridgeModule::StartServer()
{
	if (Server.IsValid())
	{
		return;
	}

	Server = MakeShared<FRH_AgentBridgeServer>();
	if (!Server->Start(Port))
	{
		UE_LOG(LogRallyHereAgentBridge, Error, TEXT("Agent bridge failed to start on port %u"), Port);
		Server.Reset();
	}
}
