// Copyright 2022 Convai Inc. All Rights Reserved.

using UnrealBuildTool;
using System;
using System.IO;
using System.Collections.Generic;
using System.Reflection;
using EpicGames.Core;

// using Tools.DotNETCommon;



public class Convai : ModuleRules
{
    // Not static: UE 5.8 UBT can construct several targets' rules at once in one process, and
    // they all share this class's statics (e.g. BuildCookRun's Win64 editor + Android targets).
    private ConvaiPlatform _convaiPlatformInstance;
    
    // Make these class-level fields so they're accessible throughout the class
    private const bool BEnableConvaiHttp = false;

    private string ModulePath
	{
		get { return ModuleDirectory; }
	}

	private string ThirdPartyPath
	{
		get { return Path.GetFullPath(Path.Combine(ModulePath, "../ThirdParty/")); }
	}

    private string ConvaiWebRtcPath
    {
        get { return Path.GetFullPath(Path.Combine(ThirdPartyPath, "ConvaiWebRTC/")); }
    }

    private string BinariesPath
    {
        get { return Path.GetFullPath(Path.Combine(ModulePath, "../../Binaries/")); }
    }
    
    private static ConvaiPlatform GetConvaiPlatformInstance(ReadOnlyTargetRules target)
    {
        var convaiPlatformType = System.Type.GetType("ConvaiPlatform_" + target.Platform.ToString());
        if (convaiPlatformType == null)
        {
            throw new BuildException("Convai does not support platform " + target.Platform.ToString());
        }

        var platformInstance = Activator.CreateInstance(convaiPlatformType) as ConvaiPlatform;
        return platformInstance ?? throw new BuildException("Convai could not instantiate platform " + target.Platform.ToString());
    }

    private bool ConfigurePlatform(ReadOnlyTargetRules target, UnrealTargetConfiguration configuration)
    {
        // ConvaiWebRTC libraries path
        foreach (var arch in _convaiPlatformInstance.Architectures())
        {
            var useDebugThirdParty = target.Configuration == UnrealTargetConfiguration.Debug||
                                     Target.Configuration == UnrealTargetConfiguration.DebugGame;

            var buildConfig = useDebugThirdParty ? "release" : "release";

            var webRtcPath = Path.Combine(ConvaiWebRtcPath, "lib", buildConfig, _convaiPlatformInstance.LibrariesPath);
            Log.TraceInformation($"[ConvaiWebRTC] Using third-party config folder: {buildConfig}  ->  {webRtcPath}");

            var webRtcArchPath = webRtcPath + arch;

            if (target.Platform == UnrealTargetPlatform.Win64)
            {
                // Check if the directory exists before trying to read files
                if (!Directory.Exists(webRtcArchPath))
                {
                    Log.TraceWarning($"[ConvaiWebRTC] Win64 directory not found: {webRtcArchPath}");
                    continue;
                }

                // Add all .lib files
                var libFiles = Directory.GetFiles(webRtcArchPath, "*.lib");
                PublicAdditionalLibraries.AddRange(libFiles);

                // Add all .dll files as runtime dependencies
                var dllFiles = Directory.GetFiles(webRtcArchPath, "*.dll");
                foreach (var dllFile in dllFiles)
                {
                    var dllName = Path.GetFileName(dllFile);
                    PublicDelayLoadDLLs.Add(dllName);

                    // Copy DLLs to plugin's Binaries folder (for blueprint-only projects).
                    // Editor only: a running Editor holds these exact files open (Convai::StartupModule
                    // loads them from this directory), and Windows locks a loaded DLL, so a Game-target
                    // build re-staging the same path fails with "Access to the path is denied" while the
                    // Editor is open. Packaged builds get the DLLs from the two entries below instead.
                    if (Target.Type == TargetType.Editor)
                    {
                        var pluginBinaryPath = Path.Combine(BinariesPath, "Win64", dllName);
                        RuntimeDependencies.Add(pluginBinaryPath, dllFile, StagedFileType.NonUFS);
                    }

                    // Also copy to target output directory (for packaged builds)
                    RuntimeDependencies.Add("$(TargetOutputDir)/" + dllName, dllFile, StagedFileType.NonUFS);

                    // And to project binaries (for C++ projects)
                    RuntimeDependencies.Add("$(ProjectDir)/Binaries/Win64/" + dllName, dllFile, StagedFileType.NonUFS);
                }

                Log.TraceInformation($"[ConvaiWebRTC] Added {libFiles.Length} .lib files and {dllFiles.Length} .dll files for Win64");
            }
            else if (target.Platform == UnrealTargetPlatform.Mac)
            {
                // Check if the directory exists before trying to read files
                if (!Directory.Exists(webRtcArchPath))
                {
                    Log.TraceWarning($"[ConvaiWebRTC] Mac directory not found: {webRtcArchPath}");
                    continue;
                }

                // Add all .a files (if any static libs are ever shipped)
                var aFiles = Directory.GetFiles(webRtcArchPath, "*.a");
                PublicAdditionalLibraries.AddRange(aFiles);

                // Add all .dylib files
                var dylibFiles = Directory.GetFiles(webRtcArchPath, "*.dylib");
                foreach (var dylibFile in dylibFiles)
                {
                    var dylibName = Path.GetFileName(dylibFile);

                    // On Mac, a delay-loaded dylib must be referenced by FULL PATH: UBT's
                    // MacToolChain emits `-weak_library "<path>"` for each PublicDelayLoadDLLs
                    // entry (and adds the matching -rpath). This weak-links the module against
                    // the dylib, which both resolves the convai::* symbols the module calls
                    // directly (e.g. convai::ConvaiClient) and lets the module still load if a
                    // dylib is momentarily absent (Convai::StartupModule() also loads them via
                    // GetDllHandle). Passing a bare name here (the Windows /DELAYLOAD style)
                    // makes ld fail with "library '<name>.dylib' not found". All three dylibs
                    // are passed so the linker can also resolve libconvai_client's sibling
                    // @rpath/... dependencies (liblivekit_ffi, libconvai_http_helper).
                    PublicDelayLoadDLLs.Add(dylibFile);

                    // Copy dylibs to plugin's Binaries folder (for blueprint-only projects)
                    var pluginBinaryPath = Path.Combine(BinariesPath, "Mac", dylibName);
                    RuntimeDependencies.Add(pluginBinaryPath, dylibFile, StagedFileType.NonUFS);

                    // Also copy to target output directory (for packaged builds)
                    RuntimeDependencies.Add("$(TargetOutputDir)/" + dylibName, dylibFile, StagedFileType.NonUFS);

                    // And to project binaries (for C++ projects)
                    RuntimeDependencies.Add("$(ProjectDir)/Binaries/Mac/" + dylibName, dylibFile, StagedFileType.NonUFS);
                }

                Log.TraceInformation($"[ConvaiWebRTC] Added {aFiles.Length} .a files and {dylibFiles.Length} .dylib files for Mac");
            }
            else if (target.Platform == UnrealTargetPlatform.Linux)
            {
                // Check if the directory exists before trying to read files
                if (!Directory.Exists(webRtcArchPath))
                {
                    Log.TraceWarning($"[ConvaiWebRTC] Linux directory not found: {webRtcArchPath}");
                    continue;
                }

                // Add all .a files (static libraries)
                var aFiles = Directory.GetFiles(webRtcArchPath, "*.a");
                PublicAdditionalLibraries.AddRange(aFiles);

                // Only add base .so files (without version numbers) for linking
                // Versioned .so files (e.g., .so.1, .so.1.0.0) should only be runtime dependencies
                // Using full paths, so no need for PublicLibraryPaths
                var baseSoFiles = Directory.GetFiles(webRtcArchPath, "*.so");
                foreach (var soFile in baseSoFiles)
                {
                    // Add only base .so files for linking (full path)
                    PublicAdditionalLibraries.Add(soFile);
                }

                // Add ALL .so files (including versioned ones) as runtime dependencies only
                var allSoFiles = Directory.GetFiles(webRtcArchPath, "*.so*");
                foreach (var soFile in allSoFiles)
                {
                    var soName = Path.GetFileName(soFile);

                    // Copy .so files to plugin's Binaries folder (for blueprint-only projects)
                    var pluginBinaryPath = Path.Combine(BinariesPath, "Linux", soName);
                    RuntimeDependencies.Add(pluginBinaryPath, soFile, StagedFileType.NonUFS);

                    // Also add as runtime dependencies
                    RuntimeDependencies.Add("$(TargetOutputDir)/" + soName, soFile, StagedFileType.NonUFS);
                    RuntimeDependencies.Add("$(ProjectDir)/Binaries/Linux/" + soName, soFile, StagedFileType.NonUFS);
                }

                Log.TraceInformation($"[ConvaiWebRTC] Added {aFiles.Length} .a files and {allSoFiles.Length} .so files for Linux");
            }
            else if (target.Platform == UnrealTargetPlatform.IOS)
            {
                // Check if the directory exists before trying to read files
                if (!Directory.Exists(webRtcArchPath))
                {
                    Log.TraceWarning($"[ConvaiWebRTC] iOS directory not found: {webRtcArchPath}");
                    continue;
                }

                // Add all .a files for iOS
                string[] aFiles = Directory.GetFiles(webRtcArchPath, "*.a");
                PublicAdditionalLibraries.AddRange(aFiles);

                // Add all .dylib files if they exist
                string[] dylibFiles = Directory.GetFiles(webRtcArchPath, "*.dylib");
                foreach (string dylibFile in dylibFiles)
                {
                    string dylibName = Path.GetFileName(dylibFile);
                    PublicAdditionalLibraries.Add(dylibFile);
                    RuntimeDependencies.Add(dylibFile);
                }

                Log.TraceInformation($"[ConvaiWebRTC] Added {aFiles.Length} .a files and {dylibFiles.Length} .dylib files for iOS");
            }
            else if (target.Platform == UnrealTargetPlatform.Android)
            {
                // Check if the architecture directory exists before trying to read files
                if (!Directory.Exists(webRtcArchPath))
                {
                    Log.TraceWarning($"[ConvaiWebRTC] Android architecture directory not found: {webRtcArchPath}");
                    Log.TraceWarning($"[ConvaiWebRTC] Skipping architecture: {arch}");
                    continue;
                }

                // Add all .a files
                string[] aFiles = Directory.GetFiles(webRtcArchPath, "*.a");
                PublicAdditionalLibraries.AddRange(aFiles);

                // Add all .so files for Android
                string[] soFiles = Directory.GetFiles(webRtcArchPath, "*.so");
                foreach (string soFile in soFiles)
                {
                    string soName = Path.GetFileName(soFile);
                    PublicAdditionalLibraries.Add(soFile);
                    RuntimeDependencies.Add("$(TargetOutputDir)/libs/" + arch + "/" + soName, soFile, StagedFileType.NonUFS);
                }

                Log.TraceInformation($"[ConvaiWebRTC] Added {aFiles.Length} .a files and {soFiles.Length} .so files for Android {arch}");
            }
        }
        
        return false;
    }

    public Convai(ReadOnlyTargetRules Target) : base(Target)
    {
        // Common Settings
        DefaultBuildSettings = BuildSettingsVersion.Latest;
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PrecompileForTargets = PrecompileTargetsType.Any;
        _convaiPlatformInstance = GetConvaiPlatformInstance(Target);
        
        PublicDefinitions.AddRange(new string[] { "USE_CONVAI_HTTP=0" + (BEnableConvaiHttp ? "1" : "0")});

        // Every file under Source/Convai/Private/Tests is wrapped in #if WITH_TESTS, which UBT
        // defines as 1 unless the configuration is Test or Shipping, and which is one of the few
        // names UHT's preprocessor understands -- so the UCLASSes in there are scoped rather than
        // dropped from generated code. See FINDINGS F16. The public release script strips the
        // folder as well.

        PrivateIncludePaths.Add("Convai/Private");

        if (Target.Platform == UnrealTargetPlatform.Mac || Target.Platform == UnrealTargetPlatform.IOS)
        {
            // Include .mm file only for Mac
            PrivateIncludePaths.Add("Convai/Private/Mac");
        }

        if (BEnableConvaiHttp)
        {
            PublicDependencyModuleNames.AddRange(new string[] { "CONVAIHTTP", "HTTP" });
        }
        else
        {
            PublicDependencyModuleNames.AddRange(new string[] { "HTTP" });
        }

        // Add ConvaiWebRTC include path
        PrivateIncludePaths.AddRange(new string[] { Path.Combine(ConvaiWebRtcPath, "include") });

        PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "InputCore", "Json", "JsonUtilities", "AudioMixer", "AudioCaptureCore", "AudioCapture", "Voice", "SignalProcessing", "libOpus", "OpenSSL", "zlib", "SSL", "NavigationSystem", "GameplayTasks", "AIModule", "UMG", "Slate", "SlateCore", "DeveloperSettings" });
        // AudioExtensions: UConvaiStreamingVoiceWave derives from USoundWave, whose vtable
        // includes IAudioProxyDataFactory::CreateNewProxyData.
        PrivateDependencyModuleNames.AddRange(new string[] {"Projects", "AudioExtensions"});
        
        PublicDefinitions.AddRange(new string[] { "ConvaiDebugMode=0" });

        if (Target.Platform == UnrealTargetPlatform.Android)
        {
            PublicDependencyModuleNames.AddRange(new string[] { "ApplicationCore", "AndroidPermission" });
            string BuildPath = Utils.MakePathRelativeTo(ModuleDirectory, Target.RelativeEnginePath);
            AdditionalPropertiesForReceipt.Add("AndroidPlugin", Path.Combine(BuildPath, "Convai_AndroidAPL.xml"));
        }
        
        // ThirdParty Libraries
        AddEngineThirdPartyPrivateStaticDependencies(Target, "libOpus");
        AddEngineThirdPartyPrivateStaticDependencies(Target, "OpenSSL");
        AddEngineThirdPartyPrivateStaticDependencies(Target, "zlib");

        ConfigurePlatform(Target, Target.Configuration);

        ConvaiShippedBinaries.Use(this, Target);
    }
}

// BuildPlugin packages (the compiled release zips) are the only descriptors marked "Installed".
// They ship each module's Development editor DLL, import library and UHT headers, but no editor
// object files, so without bUsePrecompiled a C++ project recompiles every module. Source trees
// never carry "Installed" and keep compiling. Delete "Installed" from ConvAI.uplugin to build a
// compiled package from source.
internal static class ConvaiShippedBinaries
{
    // Call last in the module constructor: AddEngineThirdParty*Dependencies read bUsePrecompiled.
    public static void Use(ModuleRules Module, ReadOnlyTargetRules Target)
    {
        // Game targets keep compiling from source, which sidesteps the per-version .precompiled
        // layout and UE 5.8's MSVC-version check on shipped objects.
        if (Target.Platform != UnrealTargetPlatform.Win64 || Target.Type != TargetType.Editor ||
            Target.Configuration != UnrealTargetConfiguration.Development ||
            Target.ProjectFile == null || !Module.IsPlugin)
        {
            return;
        }

        // Plugins added through AdditionalPluginDirectories build into the project folder, where
        // nothing ships. Engine-level installs already default to precompiled, so never assign false.
        DirectoryReference PluginDir = new DirectoryReference(Module.PluginDirectory);
        FileReference Descriptor = FileReference.Combine(PluginDir, "ConvAI.uplugin");
        if (!PluginDir.IsUnderDirectory(DirectoryReference.Combine(Target.ProjectFile.Directory, "Plugins")) ||
            !FileReference.Exists(Descriptor) || !PluginDescriptor.FromFile(Descriptor).bInstalled)
        {
            return;
        }

        // Same check the editor runs before loading these DLLs (a promoted engine's BuildId is its
        // EffectiveCompatibleChangelist). It has to happen here: a build that skips the modules
        // restamps the manifest with the engine's BuildId.
        FileReference Manifest = FileReference.Combine(PluginDir, "Binaries", "Win64", "UnrealEditor.modules");
        if (!Target.Version.IsPromotedBuild || !JsonObject.TryRead(Manifest, out var ManifestJson) ||
            !ManifestJson.TryGetStringField("BuildId", out var ShippedBuildId) ||
            ShippedBuildId != Target.Version.EffectiveCompatibleChangelist.ToString())
        {
            return;
        }

        // A local build writes the same DLL and lib next to object files; once one has run, keep
        // compiling so later source edits still build. UHT never regenerates a precompiled module's
        // headers, so they must have shipped.
        FileReference Dll = FileReference.Combine(PluginDir, "Binaries", "Win64", "UnrealEditor-" + Module.Name + ".dll");
        FileReference Lib = FileReference.Combine(PluginDir, "Intermediate", "Build", "Win64", "x64", "UnrealEditor", "Development", Module.Name, "UnrealEditor-" + Module.Name + ".lib");
        DirectoryReference Headers = DirectoryReference.Combine(PluginDir, "Intermediate", "Build", "Win64", "UnrealEditor", "Inc", "Convai");
        if (!FileReference.Exists(Dll) || !FileReference.Exists(Lib) || !DirectoryReference.Exists(Headers) ||
            Directory.GetFiles(Lib.Directory.FullName, "*.obj").Length > 0)
        {
            return;
        }

        // UBT caches this decision in its makefile. Tracking the files re-runs it once a Clean
        // or a manual delete removes them, so the module falls back to a source build.
        Module.ExternalDependencies.Add(Dll.FullName);
        Module.ExternalDependencies.Add(Lib.FullName);
        Module.bUsePrecompiled = true;
        if (Module.Name == "Convai")
        {
            Log.TraceInformation("Convai: using the compiled package's editor binaries. Delete \"Installed\" from ConvAI.uplugin to build the plugin from source.");
        }
    }
}

public abstract class ConvaiPlatform
{
    public virtual string ConfigurationDir(UnrealTargetConfiguration Configuration)
    {
        if (Configuration == UnrealTargetConfiguration.Debug || Configuration == UnrealTargetConfiguration.DebugGame)
        {
            return "Debug/";
        }
        else
        {
            return "Release/";
        }
    }
    public abstract string LibrariesPath { get; }
    public abstract List<string> Architectures();
    public abstract string LibraryPrefixName { get; }
    public abstract string LibraryPostfixName { get; }
}

public class ConvaiPlatform_Win64 : ConvaiPlatform
{
    public override string LibrariesPath { get { return "win64/"; } }
    public override List<string> Architectures() { return new List<string> { "" }; }
    public override string LibraryPrefixName { get { return ""; } }
    public override string LibraryPostfixName { get { return ".lib"; } }
}

public class ConvaiPlatform_Android : ConvaiPlatform
{
    public override string LibrariesPath { get { return "android/"; } }
    public override List<string> Architectures() { return new List<string> { "armeabi-v7a/", "arm64-v8a/", "x86_64/" }; }
    public override string LibraryPrefixName { get { return "lib"; } }
    public override string LibraryPostfixName { get { return ".a"; } }
}

public class ConvaiPlatform_Mac : ConvaiPlatform
{
   // Prebuilt macOS dylibs ship under lib/release/macos/<arch>/. Only arm64 is
   // provided today; add "x86_64/" here (and the matching binaries) to support
   // Intel / universal Mac builds.
   public override string LibrariesPath { get { return "macos/"; } }
   public override List<string> Architectures() { return new List<string> { "arm64/" }; }
   public override string LibraryPrefixName { get { return "lib"; } }
   public override string LibraryPostfixName { get { return ".dylib"; } }
}


public class ConvaiPlatform_Linux : ConvaiPlatform
{
   public override string LibrariesPath { get { return "linux/"; } }
   public override List<string> Architectures() { return new List<string> { "" }; }
   public override string LibraryPrefixName { get { return "lib"; } }
   public override string LibraryPostfixName { get { return ".a"; } }
}

//public class ConvaiPlatform_PS5 : ConvaiPlatform
//{
//    public override string LibrariesPath { get { return "ps5/"; } }
//    public override List<string> Architectures() { return new List<string> { "" }; }
//    public override string LibraryPrefixName { get { return "lib"; } }
//    public override string LibraryPostfixName { get { return ".a"; } }
//}

//public class ConvaiPlatform_IOS : ConvaiPlatform
//{
//    public override string ConfigurationDir(UnrealTargetConfiguration Configuration)
//    {
//        return "";
//    }
//    public override string LibrariesPath { get { return "ios/"; } }
//    public override List<string> Architectures() { return new List<string> { "" }; }
//    public override string LibraryPrefixName { get { return "lib"; } }
//    public override string LibraryPostfixName { get { return ".a"; } }
//}
