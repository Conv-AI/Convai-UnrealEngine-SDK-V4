# Runner-side Unreal build helpers: the per-engine MSVC pin, and a generated
# C++ host project that packages the released plugin as a Win64 game.
Set-StrictMode -Version Latest

function Resolve-ConvaiEngineRoot([string]$Version, [string[]]$Roots = @('E:/Software','C:/Software','C:','C:/Program Files/Epic Games')) {
    if ($Version -notmatch '^5[.][0-9]+$') { throw 'Invalid engine version.' }
    foreach ($root in $Roots) {
        $path = "$root/UE_$Version"
        if (!(Test-Path -LiteralPath "$path/Engine/Build/BatchFiles/RunUAT.bat" -PathType Leaf)) { continue }
        $build = Get-Content -LiteralPath "$path/Engine/Build/Build.version" -Raw -ErrorAction Stop | ConvertFrom-Json
        if ("$($build.MajorVersion).$($build.MinorVersion)" -ne $Version) { throw "Incorrect engine version at $path." }
        if (!(Test-Path -LiteralPath "$path/Engine/Binaries/Win64/UnrealEditor-Cmd.exe" -PathType Leaf)) { throw "Missing editor at $path." }
        return $path
    }
    throw "Install UE $Version on the runner under $($Roots -join ' or ')."
}

function Set-ConvaiMsvcPin([string]$Engine, [string]$ConfigPath) {
    # BuildPlugin ignores -CompilerVersion. Older engines need specific installed families.
    # UE 5.9 uses UBT's preferred installed compiler so a preceding 5.3-5.8 pin cannot leak in.
    $useEngineDefault = [Version]$Engine -ge [Version]'5.9'
    $doc = [Xml.XmlDocument]::new()
    $doc.PreserveWhitespace = $true
    if (Test-Path -LiteralPath $ConfigPath) {
        $doc.Load($ConfigPath)
    } elseif ($useEngineDefault) {
        return
    } else {
        New-Item -ItemType Directory -Force -Path (Split-Path $ConfigPath -Parent) | Out-Null
        $doc.LoadXml('<Configuration xmlns="https://www.unrealengine.com/BuildConfiguration"/>')
    }

    $root = $doc.DocumentElement
    $ns = [Xml.XmlNamespaceManager]::new($doc.NameTable)
    $ns.AddNamespace('ubt', $root.NamespaceURI)
    $windows = $root.SelectSingleNode('ubt:WindowsPlatform', $ns)
    if ($useEngineDefault) {
        foreach ($node in @($root.SelectNodes('ubt:WindowsPlatform/ubt:CompilerVersion | ubt:WindowsPlatform/ubt:ToolchainVersion', $ns))) {
            [void]$node.ParentNode.RemoveChild($node)
        }
    } else {
        $msvcVersion = if ($Engine -eq '5.8') { '14.44.35207' } else { '14.38.33130' }
        if (!$windows) { $windows = $root.AppendChild($doc.CreateElement('WindowsPlatform', $root.NamespaceURI)) }
        foreach ($name in @('CompilerVersion', 'ToolchainVersion')) {
            $node = $windows.SelectSingleNode("ubt:$name", $ns)
            if (!$node) { $node = $windows.AppendChild($doc.CreateElement($name, $root.NamespaceURI)) }
            $node.InnerText = $msvcVersion
        }
    }
    $doc.Save($ConfigPath)
}

function New-ConvaiPackagingSmokeProject([string]$Root, [string]$Engine, [string]$Plugin) {
    if (-not (Test-Path -LiteralPath (Join-Path $Plugin 'ConvAI.uplugin') -PathType Leaf)) { throw "Packaged plugin not found for UE ${Engine}: $Plugin" }
    # Each release attempt has its own output root, so an existing project is never ours to reuse.
    if (Test-Path -LiteralPath $Root) { throw "The packaging smoke project already exists: $Root" }
    $Root = [IO.Path]::GetFullPath($Root)
    $name = 'PackagingSmoke'
    $files = [ordered]@{}
    $files["$name.uproject"] = [ordered]@{
        FileVersion = 3; EngineAssociation = $Engine; Category = ''; Description = 'CI packaging smoke test'
        Modules = @([ordered]@{ Name = $name; Type = 'Runtime'; LoadingPhase = 'Default' })
        Plugins = @([ordered]@{ Name = 'ConvAI'; Enabled = $true })
    } | ConvertTo-Json -Depth 5
    foreach ($kind in @('Game', 'Editor')) {
        $target = if ($kind -eq 'Game') { $name } else { "${name}Editor" }
        $files["Source/${target}.Target.cs"] = @"
using UnrealBuildTool;

public class ${target}Target : TargetRules
{
	public ${target}Target(TargetInfo Target) : base(Target)
	{
		Type = TargetType.$kind;
		DefaultBuildSettings = BuildSettingsVersion.Latest;
		IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
		ExtraModuleNames.Add("$name");
	}
}
"@
    }
    $files["Source/$name/$name.Build.cs"] = @"
using UnrealBuildTool;

public class $name : ModuleRules
{
	public $name(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine" });
	}
}
"@
    $files["Source/$name/$name.cpp"] = "#include `"Modules/ModuleManager.h`"`n`nIMPLEMENT_PRIMARY_GAME_MODULE(FDefaultGameModuleImpl, $name, `"$name`");`n"
    # The plugin's Blueprint components load its classes in the cooker, without the MetaHuman content.
    $files['Config/DefaultGame.ini'] = "[/Script/UnrealEd.ProjectPackagingSettings]`n+DirectoriesToAlwaysCook=(Path=`"/ConvAI/ConvaiConveniencePack`")`n"
    foreach ($relative in $files.Keys) {
        $path = Join-Path $Root $relative
        [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path)) | Out-Null
        [IO.File]::WriteAllText($path, $files[$relative], [Text.UTF8Encoding]::new($false))
    }
    New-Item -ItemType Directory -Force -Path (Join-Path $Root 'Plugins') | Out-Null
    Copy-Item -LiteralPath $Plugin -Destination (Join-Path $Root 'Plugins/Convai') -Recurse -Force
    return (Join-Path $Root "$name.uproject")
}

function Assert-ConvaiStagedNativeLibraries([string]$UProject) {
    $root = Split-Path $UProject -Parent
    $name = [IO.Path]::GetFileNameWithoutExtension($UProject)
    $game = Join-Path $root "Saved/StagedBuilds/Windows/$name"
    # A packaged game loads convai_client.dll by name from beside its executable (Convai.cpp).
    # The Scene Auto Tagger adapter loads the plugin's Source/ThirdParty core, the only copy
    # staged with its HTTP helper (SceneAutoTaggerNativeCoreAdapter.cpp, ConvaiSceneAutoTaggerCore.Build.cs).
    $layout = [ordered]@{
        'Source/ThirdParty/ConvaiWebRTC/lib/release/win64' = 'Binaries/Win64'
        'Source/ThirdParty/ConvaiSceneAutoTaggerCore/Win64/bin' = 'Plugins/Convai/Source/ThirdParty/ConvaiSceneAutoTaggerCore/Win64/bin'
    }
    $staged = 0
    $missing = @()
    foreach ($source in $layout.Keys) {
        $libraries = @(Get-ChildItem -LiteralPath (Join-Path $root "Plugins/Convai/$source") -Filter '*.dll' -File -ErrorAction SilentlyContinue)
        if (-not $libraries.Count) { throw "The packaged plugin ships no native libraries in $source." }
        foreach ($library in $libraries) {
            $relative = "$($layout[$source])/$($library.Name)"
            if (Test-Path -LiteralPath (Join-Path $game $relative) -PathType Leaf) { $staged++ } else { $missing += $relative }
        }
    }
    if ($missing.Count) { throw "The packaged $name game is missing native libraries where the runtime loads them: $($missing -join ', ')" }
    Write-Host "Packaged $name stages all $staged native libraries where the runtime loads them."
}

function Assert-ConvaiReceiptShipsPluginFiles([string]$UProject, [string]$PackagedPlugin) {
    # UBT never writes runtime dependencies into an installed engine, so an engine-installed
    # plugin packages only if every plugin file a game stages is already in the package.
    # The host project's own plugin copy hides this: UBT fills it in during the build.
    $root = Split-Path $UProject -Parent
    $prefix = '$(ProjectDir)/Plugins/Convai/'
    $receipts = @(Get-ChildItem -LiteralPath (Join-Path $root 'Binaries/Win64') -Filter '*.target' -File -ErrorAction SilentlyContinue |
        ForEach-Object { Get-Content -LiteralPath $_.FullName -Raw | ConvertFrom-Json } | Where-Object { $_.TargetType -eq 'Game' })
    if (-not $receipts.Count) { throw "No game receipt found under $root/Binaries/Win64." }
    $missing = @(foreach ($receipt in $receipts) {
        foreach ($dependency in @($receipt.RuntimeDependencies)) {
            if (-not $dependency.Path.StartsWith($prefix, [StringComparison]::Ordinal)) { continue }
            $relative = $dependency.Path.Substring($prefix.Length)
            if (-not (Test-Path -LiteralPath (Join-Path $PackagedPlugin $relative) -PathType Leaf)) { $relative }
        }
    })
    if ($missing.Count) { throw "Games stage plugin files the package does not ship, so packaging fails with the plugin installed in the engine: $(($missing | Sort-Object -Unique) -join ', ')" }
    Write-Host "Every plugin file the game receipts stage ships in the package."
}

# BuildPlugin does not forward -WaitMutex to UBT. Exit 10 can also mean a
# missing SDK, so retry only a confirmed lock conflict in this invocation.
function Invoke-ConvaiUatBuild {
    param(
        [Parameter(Mandatory)][string]$UatPath,
        [Parameter(Mandatory)][string[]]$UatArguments,
        [ValidateRange(1,8)][int]$MaxAttempts = 5,
        [ValidateRange(0,600)][int]$WaitSeconds = 90
    )
    $PSNativeCommandUseErrorActionPreference = $false
    for ($attempt = 1; $attempt -le $MaxAttempts; ++$attempt) {
        $conflict = $false
        & $UatPath @UatArguments 2>&1 | ForEach-Object {
            if ("$_" -match '^\s*Result:\s*Failed\s*\(ConflictingInstance\)\s*$') {
                $conflict = $true
            }
            Write-Host "$_"
        }
        $code = $LASTEXITCODE
        if ($code -eq 0) { return }
        if ($code -ne 10 -or -not $conflict -or $attempt -eq $MaxAttempts) {
            throw "$($UatArguments[0]) failed on attempt $attempt (exit $code)."
        }
        Write-Warning "UnrealBuildTool is busy. Waiting $WaitSeconds seconds before retrying $($UatArguments[0]) ($attempt/$MaxAttempts)."
        Start-Sleep -Seconds $WaitSeconds
    }
}
