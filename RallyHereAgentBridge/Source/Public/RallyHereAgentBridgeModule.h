// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleInterface.h"

class FRH_AgentBridgeServer;

/**
 * Module for the Rally Here agent bridge.
 *
 * The bridge is inert unless -rh.agentbridge or -rh.agentbridge=<port> is on the command line. When enabled it
 * serves JSON over HTTP on the loopback interface only. See the README.md of the plugin for the endpoint list.
 *
 * This is a DeveloperTool module, so it is not built for Shipping or Test targets. Nothing in a runtime module
 * may depend on it. If a target forces developer tools into a Shipping build the module still never starts
 * the server there.
 */
class FRallyHereAgentBridgeModule : public IModuleInterface
{
public:
	/** Port used when -rh.agentbridge is given without a value. */
	static const uint32 DefaultPort = 28080;

	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

private:
	void StartServer();

	TSharedPtr<FRH_AgentBridgeServer> Server;
	FDelegateHandle PostEngineInitHandle;
	uint32 Port = 0;
};
