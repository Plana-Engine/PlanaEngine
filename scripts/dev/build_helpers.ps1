<#
.SYNOPSIS
    Build helpers shared by the Windows scripts (dot-source: . "$PSScriptRoot\build_helpers.ps1").
#>

function Enter-VsDevShellIfNeeded {
    if ((Get-Command cl.exe -ErrorAction SilentlyContinue) -and (Get-Command cmake.exe -ErrorAction SilentlyContinue)) {
        return
    }
    $VsWhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $VsWhere)) {
        throw "vswhere.exe not found and cl.exe/cmake.exe are not in PATH."
    }
    $VsPath = & $VsWhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $VsPath) {
        throw "Visual Studio with C++ x64 tools not found."
    }
    & (Join-Path $VsPath "Common7\Tools\Launch-VsDevShell.ps1") -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
}

# Whether $BuildDirectory must be configured before a build. Ninja runs CMake again by itself when a CMake file changed, but
# it knows neither the preset nor the cache entries a script passes ("NAME=VALUE", as in -DNAME=VALUE).
function Test-ConfigureNeeded {
    param(
        [Parameter(Mandatory = $true)][string]$BuildDirectory,
        [Parameter(Mandatory = $true)][string]$PresetsFile,
        [string[]]$CacheEntries = @()
    )
    $BuildFile = Join-Path $BuildDirectory "build.ninja"
    $Cache = Join-Path $BuildDirectory "CMakeCache.txt"
    if (-not (Test-Path -LiteralPath $BuildFile) -or -not (Test-Path -LiteralPath $Cache)) { return $true }
    if ((Get-Item -LiteralPath $BuildFile).LastWriteTime -lt (Get-Item -LiteralPath $PresetsFile).LastWriteTime) { return $true }
    foreach ($Entry in $CacheEntries) {
        $Name, $Value = $Entry.Split("=", 2)
        $Pattern = "^{0}:[A-Z]+={1}$" -f [regex]::Escape($Name), [regex]::Escape($Value)
        if (-not (Select-String -LiteralPath $Cache -Pattern $Pattern -Quiet)) { return $true }
    }
    return $false
}

# For Start-Process -ArgumentList, which joins the arguments with spaces and quotes none of them.
function ConvertTo-QuotedArguments {
    param([Parameter(Mandatory = $true)][string[]]$Arguments)
    return @($Arguments | ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } })
}

# Builds $Targets in $BuildDirectory, appending the output to $LogPath, and returns the build's exit code.
# The log is UTF-8 (Tee-Object would write UTF-16 on Windows PowerShell 5.1); the Editor AI chat shows its tail to the AI.
function Invoke-LoggedBuild {
    param(
        [Parameter(Mandatory = $true)][string]$BuildDirectory,
        [string[]]$Targets = @(),
        [Parameter(Mandatory = $true)][string]$LogPath
    )
    $BuildArguments = @("--build", $BuildDirectory)
    if ($Targets.Count -gt 0) {
        $BuildArguments += "--target"
        $BuildArguments += $Targets
    }
    Write-Host "Rebuilding: cmake $($BuildArguments -join ' ')"
    # cl writes its messages in the code page of the console; this makes PowerShell read them in the same one.
    try { [Console]::OutputEncoding = [Text.Encoding]::Default } catch { Write-Host "Console encoding kept: $_" }
    & cmake @BuildArguments 2>&1 | ForEach-Object {
        $Line = "$_"
        Add-Content -LiteralPath $LogPath -Value $Line -Encoding UTF8
        Write-Host $Line
    }
    if ($null -eq $LASTEXITCODE) { return 1 }
    return $LASTEXITCODE
}

# Removes the CMake cache of $BuildDirectory when the C++ compiler it names no longer exists, so the next configure finds the
# installed one; returns that compiler path, or $null when nothing was removed. A Visual Studio update replaces the
# toolset folder (VC\Tools\MSVC\<version>), and CMake never looks for the compiler again once it is cached.
function Remove-StaleCompilerCache {
    param([Parameter(Mandatory = $true)][string]$BuildDirectory)
    $Cache = Join-Path $BuildDirectory "CMakeCache.txt"
    if (-not (Test-Path -LiteralPath $Cache)) { return $null }
    $Entry = Select-String -LiteralPath $Cache -Pattern '^CMAKE_CXX_COMPILER:[A-Z]+=(.+)$' | Select-Object -First 1
    if ($null -eq $Entry) { return $null }
    $Compiler = $Entry.Matches[0].Groups[1].Value
    if (-not [IO.Path]::IsPathRooted($Compiler) -or (Test-Path -LiteralPath $Compiler)) { return $null }
    Remove-Item -LiteralPath $Cache -Force
    $CMakeFiles = Join-Path $BuildDirectory "CMakeFiles"
    if (Test-Path -LiteralPath $CMakeFiles) { Remove-Item -LiteralPath $CMakeFiles -Recurse -Force }
    return $Compiler
}

$EngineSourceFolders = @("engine", "tools", "games", "cmake")

# Newest file the executables are built from (C++/Slang sources, CMake files, vcpkg manifest, game
# descriptors), or $null. A `git pull` stamps every changed file with the pull time, so an executable whose build
# started before this lacks the pulled changes; running it anyway runs old code against new content.
function Get-NewestSourceFile {
    param([Parameter(Mandatory = $true)][string]$RepoRoot, [string[]]$SourceFolders = $EngineSourceFolders)
    $Extensions = @(".cpp", ".h", ".hpp", ".inl", ".slang", ".cmake", ".txt", ".json")
    $Files = @(Get-ChildItem -File -Path $RepoRoot -Filter "*.json" |
        Where-Object { $_.Name -in @("CMakePresets.json", "vcpkg.json") })
    $Files += @(Get-ChildItem -File -Path $RepoRoot -Filter "CMakeLists.txt")
    foreach ($Dir in $SourceFolders) {
        $Path = Join-Path $RepoRoot $Dir
        if (-not (Test-Path $Path)) { continue }
        $Files += @(Get-ChildItem -File -Recurse -Path $Path |
            Where-Object {
                $Extensions -contains $_.Extension -and
                ($_.Extension -ne ".json" -or $_.Name -eq "plana_project.json") -and
                ($_.Extension -ne ".txt" -or $_.Name -eq "CMakeLists.txt") -and
                $_.FullName -notmatch '\\games\\[^\\]+\\content\\'
            })
    }
    return $Files | Sort-Object LastWriteTime -Descending | Select-Object -First 1
}

# When the last build that finished $Exe started, in seconds since 1970 (cmake/BuildRecord.cmake); 0 when none says so.
function Get-BuildStartSec {
    param([Parameter(Mandatory = $true)][string]$Exe)
    $Record = "$Exe.built"
    if (-not (Test-Path -LiteralPath $Record)) { return 0.0 }
    return [double](Get-Content -LiteralPath $Record -TotalCount 1)
}

function Test-ExeStale {
    param(
        [Parameter(Mandatory = $true)][string]$Exe,
        [Parameter(Mandatory = $true)][string]$RepoRoot,
        [string[]]$SourceFolders = $EngineSourceFolders
    )
    if (-not (Test-Path $Exe)) { return $true }
    $Newest = Get-NewestSourceFile -RepoRoot $RepoRoot -SourceFolders $SourceFolders
    if ($null -eq $Newest) { return $false }
    $NewestSec = ([DateTimeOffset]$Newest.LastWriteTimeUtc).ToUnixTimeMilliseconds() / 1000.0
    return (Get-BuildStartSec -Exe $Exe) -lt $NewestSec
}

# Windows lets a running executable be renamed but not written, so a copy takes its name and the build can replace that.
# The next call removes the renamed ones that no longer run. The Editor's own rebuild does the same (AiChatRestart.cpp).
function Set-RunningExecutablesAside {
    param([Parameter(Mandatory = $true)][string]$BinDirectory)
    if (-not (Test-Path -LiteralPath $BinDirectory)) { return }
    Get-ChildItem -LiteralPath $BinDirectory -File -Filter "plana*.running_*" | Remove-Item -Force -ErrorAction SilentlyContinue
    foreach ($Exe in (Get-ChildItem -LiteralPath $BinDirectory -File -Filter "plana*.exe")) {
        try {
            [IO.File]::Open($Exe.FullName, "Open", "ReadWrite", "None").Close()
        } catch {
            $Aside = "{0}.running_{1}" -f $Exe.FullName, [Guid]::NewGuid().ToString("N")
            Move-Item -LiteralPath $Exe.FullName -Destination $Aside
            Copy-Item -LiteralPath $Aside -Destination $Exe.FullName
        }
    }
}

# A prefab or a particle effect opens in a process of its own, of the same executable as the Editor it was opened from.
function Test-FileWindowCommandLine {
    param([string]$CommandLine)
    return $CommandLine -match '--scene\s+("[^"]*|\S*)\.(prefab|particle)\.json'
}

# WSL distros of the Linux-only CI checks (scripts/check/wsl_checks.sh), by step, each on its CI job's Ubuntu release:
# made by scripts/check/setup_wsl_checks.ps1, used by scripts/check/pre_pr_check.ps1.
$PlanaWslDistros = [ordered]@{
    coverage = @{ Name = "plana-linux"; Release = "Ubuntu-26.04" }    # Linux build jobs: ubuntu-latest
    mutation = @{ Name = "plana-mutation"; Release = "Ubuntu-24.04" } # Mutation job: ubuntu-24.04
}

# "C:\a\b" -> "/mnt/c/a/b", the path WSL sees a Windows file at.
function ConvertTo-WslPath {
    param([Parameter(Mandatory = $true)][string]$Path)
    $Full = [IO.Path]::GetFullPath($Path) -replace '\\', '/'
    return "/mnt/" + $Full.Substring(0, 1).ToLowerInvariant() + $Full.Substring(2)
}

function Test-WslDistro {
    param([Parameter(Mandatory = $true)][string]$Name)
    $null = wsl.exe -d $Name -u root -- true
    return $LASTEXITCODE -eq 0
}
