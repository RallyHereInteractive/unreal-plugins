// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0
using System;
using System.IO;
using UnrealBuildTool;

public class RallyHereIntegration : ModuleRules
{
    public RallyHereIntegration(ReadOnlyTargetRules Target) : base(Target)
    {
		bAllowConfidentialPlatformDefines = true;

		PublicDependencyModuleNames.AddRange(
            new string[]
            {
                "Core",
                "CoreUObject",
                "HTTP",
                "Json",
                "Engine",
                "OnlineSubsystem",
                "OnlineSubsystemUtils",
                "RallyHereAPI",
				"RallyHereGameHostProvider",
                "WebAuth",
				"Sockets",
				"Networking",
				"DeveloperSettings",
            }
        );

		PrivateDependencyModuleNames.AddRange(
			new string[] {
				"Hotfix",
				"Projects",
				"Analytics",
				"EngineSettings",
				"CoreOnline",
				"PerfCounters",
				"RenderCore",
				"RHI",
			}
		);

		// Hosts check instance join tokens (Ed25519 signatures) with the engine's OpenSSL
		if (bSupportsJoinTokenCrypto)
		{
			AddEngineThirdPartyPrivateStaticDependencies(Target, "OpenSSL");
			PrivateDefinitions.Add("RH_WITH_JOIN_TOKEN_CRYPTO=1");
		}
		else
		{
			PrivateDefinitions.Add("RH_WITH_JOIN_TOKEN_CRYPTO=0");
		}

		if ((Target.IsInPlatformGroup(UnrealPlatformGroup.Windows)))
		{
			// Uses DXGI to query GPU hardware
			// This is what will allow us to get GPU usage statistics at runtime
			PublicSystemLibraries.Add("DXGI.lib");
		}
    }

	/** Whether the engine's OpenSSL is available on the target platform. Without it, hosts can't accept join tokens */
	protected virtual bool bSupportsJoinTokenCrypto
	{
		get { return true; }
	}
}
