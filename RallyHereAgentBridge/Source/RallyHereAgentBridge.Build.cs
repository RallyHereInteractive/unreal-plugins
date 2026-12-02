// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

using UnrealBuildTool;

// In-process JSON-over-HTTP bridge that lets terminal driven tools (and AI agents) inspect and drive
// the Rally Here SDK inside a running client or server.
//
// The module is declared as a DeveloperTool module in the .uplugin, so it is only part of targets that
// build developer tools (bBuildDeveloperTools): editor targets and non Shipping, non Test game, client
// and server targets.
public class RallyHereAgentBridge : ModuleRules
{
	public RallyHereAgentBridge(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine" });

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"HTTP",
			"HTTPServer",
			"Json",
			"JsonUtilities",
			"Sockets",
			"CoreOnline",
			"OnlineSubsystem",
			"RallyHereAPI",
			"RallyHereIntegration",
		});

		// The automation controller is a developer module. A target that forces bBuildDeveloperTools on in
		// a Shipping configuration still builds this module, keep the automation dependency out of it there.
		if (Target.bBuildDeveloperTools && Target.Configuration != UnrealTargetConfiguration.Shipping)
		{
			PrivateDependencyModuleNames.AddRange(new string[] { "AutomationController", "AutomationTest" });
			PrivateDefinitions.Add("RH_AGENTBRIDGE_WITH_AUTOMATION=1");
		}
		else
		{
			PrivateDefinitions.Add("RH_AGENTBRIDGE_WITH_AUTOMATION=0");
		}
	}
}
