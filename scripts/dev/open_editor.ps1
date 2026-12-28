<#
.SYNOPSIS
    Installs the build tools that are missing, builds what changed, then opens the Editor or brings the one that is open to the front. run_plana.bat starts it.
.EXAMPLE
    run_plana.bat
    run_plana.bat third_person_sample
#>
param(
    # A folder in games/; without it the Editor opens the sandbox scene.
    [string]$Game = ""
)

$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

$RepoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$BuildDir = Join-Path $RepoRoot "target\debug"
$PlanaExe = Join-Path $BuildDir "plana.exe"
$LogDir = Join-Path $RepoRoot "scratch\logs"
$KeptEngineLogs = 20

Add-Type -Namespace Plana -Name Window -MemberDefinition @"
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr window);
[DllImport("user32.dll")] public static extern bool IsIconic(IntPtr window);
[DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr window, int command);
"@

function Show-Window {
    param([IntPtr]$Window)
    $Restore = 9
    if ([Plana.Window]::IsIconic($Window)) { $null = [Plana.Window]::ShowWindow($Window, $Restore) }
    $null = [Plana.Window]::SetForegroundWindow($Window)
}

function Test-InteractiveConsole {
    try {
        return (-not [Console]::IsInputRedirected) -and (-not [Console]::IsOutputRedirected)
    } catch {
        return $false
    }
}

function Find-FreeLoopbackPort {
    param([int]$PreferredPort = 19777)
    $Busy = Get-NetTCPConnection -LocalAddress "127.0.0.1" -LocalPort $PreferredPort -State Listen -ErrorAction SilentlyContinue
    if (-not $Busy) {
        return $PreferredPort
    }
    $Listener = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback, 0)
    $Listener.Start()
    $Assigned = ([System.Net.IPEndPoint]$Listener.LocalEndpoint).Port
    $Listener.Stop()
    return $Assigned
}

function Test-LoopbackPortListening {
    param([int]$Port)
    $Listeners = [System.Net.NetworkInformation.IPGlobalProperties]::GetIPGlobalProperties().GetActiveTcpListeners()
    return [bool]($Listeners | Where-Object { $_.Port -eq $Port })
}

# Asks a window to close and waits while it asks the person about unsaved changes. False when it stays open.
function Close-EngineWindow {
    param([System.Diagnostics.Process]$Proc)
    $CanGiveUp = Test-InteractiveConsole
    $null = $Proc.CloseMainWindow()
    $Told = $false
    while (-not $Proc.WaitForExit(200)) {
        if (-not $Told) {
            $Told = $true
            Write-Host ("[대기] 열려 있는 {0} 창(PID: {1})을 닫는 중입니다. 저장 여부를 물으면 그 창에서 답해 주세요." -f $Proc.ProcessName, $Proc.Id) -ForegroundColor Yellow
            if ($CanGiveUp) { Write-Host "       그 창을 그대로 두려면 여기서 아무 키나 누르세요." -ForegroundColor DarkGray }
        }
        if ($CanGiveUp -and [Console]::KeyAvailable) {
            $null = [Console]::ReadKey($true)
            return $false
        }
    }
    return $true
}

# Windows lets nobody write a program or a library that runs, but lets it be renamed: the open windows keep the renamed file
# and cargo gets a copy that it may replace. The copy has the old time, or cargo would build it anew.
function Unlock-BuiltFiles {
    foreach ($File in @(Get-ChildItem -File -Path "$BuildDir\*", "$BuildDir\deps\*" -Include "*.exe", "*.dll", "*.pdb" -ErrorAction SilentlyContinue)) {
        try {
            [IO.File]::Open($File.FullName, "Open", "ReadWrite", "None").Dispose()
        } catch [System.IO.IOException] {
            $Aside = "{0}.{1}.in_use" -f $File.FullName, [Guid]::NewGuid().ToString("N")
            Move-Item -LiteralPath $File.FullName -Destination $Aside
            Copy-Item -LiteralPath $Aside -Destination $File.FullName
        }
    }
    Get-ChildItem -File -Path "$BuildDir\*", "$BuildDir\deps\*" -Include "*.in_use" -ErrorAction SilentlyContinue |
        Remove-Item -ErrorAction SilentlyContinue
}

# For Start-Process -ArgumentList, which joins the arguments with spaces and quotes none of them.
function ConvertTo-QuotedArguments {
    param([Parameter(Mandatory = $true)][string[]]$Arguments)
    return @($Arguments | ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } })
}

# A prefab or a particle effect opens in a process of its own, of the same program as the Editor it was opened from.
function Test-FileWindowCommandLine {
    param([string]$CommandLine)
    return $CommandLine -match '--scene\s+("[^"]*|\S*)\.(prefab|particle)\.json'
}

# The Editors that show a scene of this game, or of no game, whoever started them.
function Get-SceneEditors {
    return @(Get-Process -Name "plana" -ErrorAction SilentlyContinue | Where-Object {
        $_.Path -like "$PlanaExe*" -and $_.MainWindowHandle -ne [IntPtr]::Zero
    } | Where-Object {
        $CommandLine = (Get-CimInstance Win32_Process -Filter "ProcessId = $($_.Id)" -ErrorAction SilentlyContinue).CommandLine
        $Shown = if ($CommandLine -match '--game[\s=]+"?([^"\s]+)') { $Matches[1] } else { "" }
        $Shown -eq $Game -and -not (Test-FileWindowCommandLine $CommandLine)
    })
}

# Whether a window runs code from before the last build.
function Test-WindowOutdated {
    param([System.Diagnostics.Process]$Proc)
    $Files = @($PlanaExe, (Join-Path $BuildDir "plana_dylib.dll")) + @(if ($Game) { Join-Path $BuildDir "$Game.dll" })
    return [bool](Get-Item -LiteralPath $Files | Where-Object { $_.LastWriteTime -gt $Proc.StartTime })
}

# A failed build leaves the programs of the last one, which the person may open instead when no window shows them yet.
function Confirm-PreviousBuild {
    if (-not (Test-Path $PlanaExe) -or -not (Test-InteractiveConsole) -or @(Get-SceneEditors).Count -gt 0) { return $false }
    Write-Host "지난번에 빌드한 실행 파일로 열까요? 바뀐 코드는 들어 있지 않습니다. [Y: 열기 / 다른 키: 그만두기]" -ForegroundColor Yellow
    return [Console]::ReadKey($true).Key -eq [ConsoleKey]::Y
}

# Terminals keep the search path they started with, and the installer of nasm adds nothing to it.
function Update-SearchPath {
    $Machine, $User = "Machine", "User" | ForEach-Object { [Environment]::GetEnvironmentVariable("Path", $_) }
    $env:Path = (@($env:Path, $Machine, $User) -join ";").TrimEnd(";")
    if (Get-Command nasm -ErrorAction SilentlyContinue) { return }
    $Nasm = "$env:ProgramFiles\NASM", "$env:LOCALAPPDATA\bin\NASM" | Where-Object { Test-Path "$_\nasm.exe" } | Select-Object -First 1
    if ($Nasm) {
        [Environment]::SetEnvironmentVariable("Path", (@($User, $Nasm) | Where-Object { $_ }) -join ";", "User")
        $env:Path += ";$Nasm"
    }
}

function Test-CppTools {
    $VsWhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    return (Test-Path $VsWhere) -and
        [bool](& $VsWhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath)
}

function Install-MissingTools {
    $Tools = @(
        @{ Id = "Rustlang.Rustup"; Test = { Get-Command cargo -ErrorAction SilentlyContinue } }
        @{ Id = "Kitware.CMake"; Test = { Get-Command cmake -ErrorAction SilentlyContinue } }
        @{ Id = "NASM.NASM"; Test = { Get-Command nasm -ErrorAction SilentlyContinue } }
        @{
            Id = "Microsoft.VisualStudio.2022.BuildTools"
            Test = { Test-CppTools }
            Override = "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
        }
    )
    Update-SearchPath
    foreach ($Tool in $Tools) {
        if (& $Tool.Test) { continue }
        Write-Host "[준비] 빌드에 필요한 $($Tool.Id) 패키지를 설치합니다..." -ForegroundColor Yellow
        $Options = @("--exact", "--source", "winget", "--accept-source-agreements", "--accept-package-agreements")
        if ($Tool.Override) { $Options += "--override", $Tool.Override }
        & winget install --id $Tool.Id @Options | Out-Host
        Update-SearchPath
        if (-not (& $Tool.Test)) { throw "$($Tool.Id) 패키지를 설치하지 못했습니다. 직접 설치한 뒤 다시 실행해 주세요." }
    }

    # The version that CI tests with.
    $Pinned = Get-Content -Raw (Join-Path $RepoRoot "scripts\ci\install_slang.sh")
    $Version = [regex]::Match($Pinned, 'VERSION=(\S+)').Groups[1].Value
    $Sha256 = [regex]::Match($Pinned, 'windows-x86_64\.zip"\s+sha256=(\w+)').Groups[1].Value
    $Slang = Join-Path $env:LOCALAPPDATA "PlanaEngine\slang-$Version"
    if (-not (Test-Path "$Slang\bin\slangc.exe")) {
        Write-Host "[준비] 셰이더 컴파일러 Slang ${Version}을(를) 받습니다..." -ForegroundColor Yellow
        $Zip = "$Slang.zip"
        $Unpacked = "$Slang.unpacked"
        if (Test-Path $Unpacked) { Remove-Item -Recurse -Force $Unpacked }
        New-Item -ItemType Directory -Force -Path $Unpacked | Out-Null
        & curl.exe -fL --retry 5 -o $Zip "https://github.com/shader-slang/slang/releases/download/v$Version/slang-$Version-windows-x86_64.zip"
        if ($LASTEXITCODE -ne 0) { throw "Slang을 받지 못했습니다." }
        if ((Get-FileHash -Algorithm SHA256 $Zip).Hash -ne $Sha256) { throw "받은 Slang 파일이 올바르지 않습니다." }
        & "$env:SystemRoot\System32\tar.exe" -xf $Zip -C $Unpacked
        if ($LASTEXITCODE -ne 0) { throw "Slang의 압축을 풀지 못했습니다." }
        Remove-Item $Zip
        Move-Item $Unpacked $Slang
    }
    if ($env:PLANA_SLANG_DIR -ne $Slang) {
        $env:PLANA_SLANG_DIR = $Slang
        [Environment]::SetEnvironmentVariable("PLANA_SLANG_DIR", $Slang, "User")
    }
}

# cargo finds out what changed and builds only that.
function Invoke-Build {
    Write-Host "[빌드] 바뀐 코드를 빌드합니다..." -ForegroundColor Yellow
    Unlock-BuiltFiles
    Push-Location $RepoRoot
    try { & cargo build | Out-Host } finally { Pop-Location }
    if ($LASTEXITCODE -eq 0) { return $true }
    Write-Host "[오류] 빌드에 실패했습니다. 열려 있던 창은 그대로 있습니다." -ForegroundColor Red
    return Confirm-PreviousBuild
}

# Two of these scripts must not build into one folder or open one scene twice. Windows frees it when this one ends.
function Wait-ForOtherRun {
    $Script:RunLock = New-Object System.Threading.Mutex($false, ("PlanaEditor_" + ($RepoRoot -replace '[\\/:]', '_').ToLowerInvariant()))
    try {
        if ($Script:RunLock.WaitOne(0)) { return }
        Write-Host "다른 창에서 빌드하거나 에디터를 여는 중입니다. 끝나기를 기다립니다..." -ForegroundColor Yellow
        $null = $Script:RunLock.WaitOne()
    } catch [System.Threading.AbandonedMutexException] {
        # The other one was closed halfway; the lock is this one's now.
    }
}

# Every run keeps its own log, so the run that went wrong can still be read after the next start.
function New-EngineLog {
    New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
    Get-ChildItem -File -Path $LogDir -Filter "engine_*.log" -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending | Select-Object -Skip (($KeptEngineLogs - 1) * 2) |
        Remove-Item -ErrorAction SilentlyContinue
    return Join-Path $LogDir ("engine_{0}_{1}" -f (Get-Date -Format "yyyyMMdd_HHmmss"), $PID)
}

# Waits until the Editor answers; returns whether it opened.
function Start-Editor {
    $Port = Find-FreeLoopbackPort
    $Log = New-EngineLog
    $Shown = if ($Game) { @("--game", $Game) } else { @("--scene", "engine://scenes/default_sandbox.scene.json") }
    # A hidden console of its own: the window outlives this script and the console it runs in.
    $Proc = Start-Process -FilePath $PlanaExe `
        -ArgumentList (ConvertTo-QuotedArguments (@("--editor", "--maximized", "--agent-port", "$Port") + $Shown)) `
        -WorkingDirectory $RepoRoot `
        -RedirectStandardOutput "$Log.log" `
        -RedirectStandardError "${Log}_err.log" `
        -WindowStyle Hidden -PassThru
    # Without this, Windows PowerShell 5.1 leaves ExitCode empty after the process ends.
    $null = $Proc.Handle

    Write-Host "`n씬을 여는 중입니다..." -ForegroundColor Cyan
    $Deadline = (Get-Date).AddSeconds(60)
    while (-not $Proc.HasExited -and (Get-Date) -lt $Deadline -and -not (Test-LoopbackPortListening -Port $Port)) {
        Start-Sleep -Milliseconds 100
    }
    if (-not $Proc.HasExited -or $Proc.ExitCode -eq 0) { return $true }
    Write-Host "`n[오류] 씬을 열지 못했습니다. 로그:" -ForegroundColor Red
    Get-Content -Encoding UTF8 -Path "$Log.log", "${Log}_err.log" -Tail 15 -ErrorAction SilentlyContinue | Out-Host
    return $false
}

Wait-ForOtherRun
try {
    Install-MissingTools
} catch {
    Write-Host "[오류] $_" -ForegroundColor Red
    exit 1
}
if (-not (Invoke-Build)) { exit 1 }
$Open = @(Get-SceneEditors)
$Outdated = @($Open | Where-Object { Test-WindowOutdated -Proc $_ })
$Current = @($Open | Where-Object { $Outdated.Id -notcontains $_.Id })
if ($Current.Count -gt 0) {
    Show-Window -Window $Current[0].MainWindowHandle
    Write-Host "에디터가 이미 열려 있어 그 창을 앞으로 가져왔습니다." -ForegroundColor Green
    exit 0
}
# The new window takes the place of those that run the code from before the build.
foreach ($Proc in $Outdated) {
    if (-not (Close-EngineWindow -Proc $Proc)) {
        Write-Host "열려 있던 창을 그대로 두고, 새 창은 열지 않았습니다." -ForegroundColor Yellow
        exit 1
    }
}
exit $(if (Start-Editor) { 0 } else { 1 })
