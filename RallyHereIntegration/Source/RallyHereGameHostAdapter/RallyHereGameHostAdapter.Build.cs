// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0
using System;
using System.IO;
using UnrealBuildTool;

public class RallyHereGameHostAdapter : ModuleRules
{
    public RallyHereGameHostAdapter(ReadOnlyTargetRules Target) : base(Target)
    {
		Type = ModuleType.External;
		
		if (Target.Type == TargetType.Server || Target.Type == TargetType.Editor)
		{
			string LibSubdirectory = Path.Combine(ModuleDirectory, "lib");

			if (Target.Platform == UnrealTargetPlatform.Linux)
			{
				RuntimeDependencies.Add("$(TargetOutputDir)/libgame-host-adapter.so",
					Path.Combine(LibSubdirectory, "Linux", "libgame-host-adapter.so"));
			}
			else if (Target.Platform == UnrealTargetPlatform.Win64)
			{
				// For editor targets the output folder is the engine's Binaries/Win64, which every project built against a
				// source engine shares. Copy the DLLs next to the plugin module instead; RH_GameHostAdapter.cpp
				// loads the adapter from that folder.
				string OutputDir = Target.Type == TargetType.Editor ? "$(PluginDir)/Binaries/Win64" : "$(TargetOutputDir)";
				RuntimeDependencies.Add(OutputDir + "/game-host-adapter.dll",
					Path.Combine(LibSubdirectory, "Win64", "game-host-adapter.dll"));
				RuntimeDependencies.Add(OutputDir + "/boost_filesystem-vc143-mt-x64-1_88.dll",
					Path.Combine(LibSubdirectory, "Win64", "boost_filesystem-vc143-mt-x64-1_88.dll"));
				RuntimeDependencies.Add(OutputDir + "/boost_json-vc143-mt-x64-1_88.dll",
					Path.Combine(LibSubdirectory, "Win64", "boost_json-vc143-mt-x64-1_88.dll"));
				RuntimeDependencies.Add(OutputDir + "/boost_url-vc143-mt-x64-1_88.dll",
					Path.Combine(LibSubdirectory, "Win64", "boost_url-vc143-mt-x64-1_88.dll"));
				RuntimeDependencies.Add(OutputDir + "/libcrypto-3-x64.dll",
					Path.Combine(LibSubdirectory, "Win64", "libcrypto-3-x64.dll"));
				RuntimeDependencies.Add(OutputDir + "/libssl-3-x64.dll",
					Path.Combine(LibSubdirectory, "Win64", "libssl-3-x64.dll"));
				RuntimeDependencies.Add(OutputDir + "/zlib1.dll",
					Path.Combine(LibSubdirectory, "Win64", "zlib1.dll"));
				RuntimeDependencies.Add(OutputDir + "/fmt.dll",
					Path.Combine(LibSubdirectory, "Win64", "fmt.dll"));
				RuntimeDependencies.Add(OutputDir + "/civetweb.dll",
					Path.Combine(LibSubdirectory, "Win64", "civetweb.dll"));
				RuntimeDependencies.Add(OutputDir + "/civetweb-cpp.dll",
					Path.Combine(LibSubdirectory, "Win64", "civetweb-cpp.dll"));
			}
			
			PublicIncludePaths.Add(Path.Combine(ModuleDirectory, "include"));
		}
    }
}
