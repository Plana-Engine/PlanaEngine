<#
.SYNOPSIS
    Single-window non-blocking interactive developer launcher for PlanaEngine (Windows).
    Supports Up/Down arrow keys + Enter, mouse, and instant number keys (Esc quits).
#>
param(
    [string]$Action = "",
    [switch]$NonInteractive
)

$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
try { $Host.UI.RawUI.WindowTitle = "PlanaEngine Launcher" } catch {}

$RepoRoot = Split-Path -Parent $PSScriptRoot
$BuildScript = Join-Path $PSScriptRoot "build.ps1"
$ContentDir = Join-Path $RepoRoot "content"
$LogDir = Join-Path $RepoRoot "scratch\logs"
$EngineOutLog = Join-Path $LogDir "engine_live.log"
$EngineErrLog = Join-Path $LogDir "engine_live_err.log"
# Written by smoke_scenes.ps1 after each build: one error line per local scene that does not load.
$FailedScenesLog = Join-Path $LogDir "local_scenes_failed.txt"

if (-not ("PlanaConsoleTui" -as [type])) {
    Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;

public static class PlanaConsoleTui {
    private const int STD_INPUT_HANDLE = -10;
    private const uint ENABLE_MOUSE_INPUT = 0x0010;
    private const uint ENABLE_WINDOW_INPUT = 0x0008;
    private const uint ENABLE_EXTENDED_FLAGS = 0x0080;
    private const uint ENABLE_QUICK_EDIT_MODE = 0x0040;
    private const uint ENABLE_PROCESSED_INPUT = 0x0001;

    private const ushort KEY_EVENT = 0x0001;
    private const ushort MOUSE_EVENT = 0x0002;

    private const uint FROM_LEFT_1ST_BUTTON_PRESSED = 0x0001;
    private const uint MOUSE_MOVED = 0x0001;
    private const uint DOUBLE_CLICK = 0x0002;
    private const uint MOUSE_WHEELED = 0x0004;

    [StructLayout(LayoutKind.Sequential)]
    public struct COORD {
        public short X;
        public short Y;
    }

    [StructLayout(LayoutKind.Explicit, CharSet = CharSet.Unicode)]
    public struct KEY_EVENT_RECORD {
        [FieldOffset(0), MarshalAs(UnmanagedType.Bool)] public bool bKeyDown;
        [FieldOffset(4)] public ushort wRepeatCount;
        [FieldOffset(6)] public ushort wVirtualKeyCode;
        [FieldOffset(8)] public ushort wVirtualScanCode;
        [FieldOffset(10)] public char UnicodeChar;
        [FieldOffset(12)] public uint dwControlKeyState;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct MOUSE_EVENT_RECORD {
        public COORD dwMousePosition;
        public uint dwButtonState;
        public uint dwControlKeyState;
        public uint dwEventFlags;
    }

    [StructLayout(LayoutKind.Explicit)]
    public struct INPUT_RECORD {
        [FieldOffset(0)] public ushort EventType;
        [FieldOffset(4)] public KEY_EVENT_RECORD KeyEvent;
        [FieldOffset(4)] public MOUSE_EVENT_RECORD MouseEvent;
    }

    public struct TuiEvent {
        public int Kind; // 0=IdleTick, 1=Key, 2=MouseMove, 3=MouseClick, 4=MouseWheel
        public ushort VirtualKey;
        public char KeyChar;
        public int MouseX;
        public int MouseY;
        public int WheelDelta;
    }

    private const uint WAIT_TIMEOUT = 0x00000102;

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr GetStdHandle(int nStdHandle);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern uint WaitForSingleObject(IntPtr hHandle, uint dwMilliseconds);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool GetConsoleMode(IntPtr hConsoleHandle, out uint lpMode);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool SetConsoleMode(IntPtr hConsoleHandle, uint dwMode);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool FlushConsoleInputBuffer(IntPtr hConsoleInput);

    [DllImport("kernel32.dll", EntryPoint = "ReadConsoleInputW", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool ReadConsoleInput(IntPtr hConsoleInput, out INPUT_RECORD lpBuffer, uint nLength, out uint lpNumberOfEventsRead);

    [DllImport("user32.dll")]
    public static extern IntPtr GetForegroundWindow();

    [DllImport("user32.dll")]
    public static extern bool SetForegroundWindow(IntPtr hWnd);

    private static bool LeftButtonDown = false;

    public static uint EnterMouseMenuMode() {
        IntPtr hIn = GetStdHandle(STD_INPUT_HANDLE);
        uint origMode = 0;
        GetConsoleMode(hIn, out origMode);
        uint tuiMode = (origMode & ~ENABLE_QUICK_EDIT_MODE) | ENABLE_EXTENDED_FLAGS | ENABLE_MOUSE_INPUT | ENABLE_WINDOW_INPUT | ENABLE_PROCESSED_INPUT;
        SetConsoleMode(hIn, tuiMode);
        FlushConsoleInputBuffer(hIn);
        LeftButtonDown = false;
        return origMode;
    }

    public static void RestoreConsoleMode(uint origMode) {
        if (origMode != 0) {
            IntPtr hIn = GetStdHandle(STD_INPUT_HANDLE);
            SetConsoleMode(hIn, origMode);
        }
    }

    public static TuiEvent ReadNextEvent() {
        IntPtr hIn = GetStdHandle(STD_INPUT_HANDLE);
        while (true) {
            uint waitRes = WaitForSingleObject(hIn, 250);
            if (waitRes == WAIT_TIMEOUT) {
                TuiEvent idle = new TuiEvent();
                idle.Kind = 0;
                return idle;
            }
            INPUT_RECORD rec;
            uint read = 0;
            if (!ReadConsoleInput(hIn, out rec, 1, out read) || read == 0) {
                continue;
            }
            if (rec.EventType == KEY_EVENT && rec.KeyEvent.bKeyDown) {
                TuiEvent ev = new TuiEvent();
                ev.Kind = 1;
                ev.VirtualKey = rec.KeyEvent.wVirtualKeyCode;
                ev.KeyChar = rec.KeyEvent.UnicodeChar;
                return ev;
            }
            if (rec.EventType == MOUSE_EVENT) {
                MOUSE_EVENT_RECORD m = rec.MouseEvent;
                if ((m.dwEventFlags & MOUSE_WHEELED) != 0) {
                    short delta = (short)((m.dwButtonState >> 16) & 0xFFFF);
                    if (delta != 0) {
                        TuiEvent ev = new TuiEvent();
                        ev.Kind = 4;
                        ev.WheelDelta = delta > 0 ? 1 : -1;
                        return ev;
                    }
                } else if ((m.dwEventFlags & MOUSE_MOVED) != 0) {
                    TuiEvent ev = new TuiEvent();
                    ev.Kind = 2;
                    ev.MouseX = m.dwMousePosition.X;
                    ev.MouseY = m.dwMousePosition.Y;
                    return ev;
                } else if (m.dwEventFlags == 0 || (m.dwEventFlags & DOUBLE_CLICK) != 0) {
                    bool isLeftDown = (m.dwButtonState & FROM_LEFT_1ST_BUTTON_PRESSED) != 0;
                    if (isLeftDown && !LeftButtonDown) {
                        LeftButtonDown = true;
                        TuiEvent ev = new TuiEvent();
                        ev.Kind = 3;
                        ev.MouseX = m.dwMousePosition.X;
                        ev.MouseY = m.dwMousePosition.Y;
                        return ev;
                    }
                    if (!isLeftDown) {
                        LeftButtonDown = false;
                    }
                }
            }
        }
    }
}
"@
}

$Script:EngineProcess = $null
$Script:EnginePort = 0
$Script:EngineSceneLabel = ""
$Script:EngineSceneRaw = ""
# Why the last engine window closed with an error; shown in the menu header until the next scene opens.
$Script:EngineFailure = ""
$Script:LastSpawnedEntity = ""
# Last scene opened via "씬 열기" (and its game project, $null = plana.exe); "빠른 빌드 후 재실행" reopens it.
$Script:LastSceneArg = ""
$Script:LastSceneProject = $null

function Get-PlanaExe {
    param([string]$Preset = "windows-debug")
    return Join-Path $RepoRoot "build\$Preset\bin\plana.exe"
}

# Content-layer game projects: each games/*/ directory with a plana_project.json
# descriptor (single source of truth, see cmake/PlanaGameProject.cmake). Scanning the source
# descriptors keeps the menu correct before the first build; executables are built on demand.
function Get-GameProjects {
    $Projects = @()
    foreach ($Root in @("games")) {
        $RootDir = Join-Path $RepoRoot $Root
        if (-not (Test-Path $RootDir)) { continue }
        foreach ($Dir in (Get-ChildItem -Directory -Path $RootDir | Sort-Object Name)) {
            $Descriptor = Join-Path $Dir.FullName "plana_project.json"
            if (-not (Test-Path $Descriptor)) { continue }
            try {
                $Json = Get-Content -Raw -Encoding UTF8 -Path $Descriptor | ConvertFrom-Json
            } catch {
                Write-Host ("[경고] 프로젝트 설명 파일을 읽지 못했습니다: {0}" -f $Descriptor) -ForegroundColor Yellow
                continue
            }
            $Projects += [pscustomobject]@{
                Name         = [string]$Json.name
                DisplayName  = [string]$Json.display_name
                Description  = [string]$Json.description
                Executable   = [string]$Json.executable
                GameModule   = [string]$Json.game_module
                DefaultScene = [string]$Json.default_scene
                # The project's own content root (game:// inside its executable).
                ContentDir   = (Join-Path $Dir.FullName "content")
            }
        }
    }
    # No unary comma: callers also pipe this, and a wrapped array would reach them as one item.
    return $Projects
}

function Get-ProjectExe {
    param($Project, [string]$Preset = "windows-debug")
    return Join-Path $RepoRoot ("build\{0}\bin\{1}.exe" -f $Preset, $Project.Executable)
}

function Find-ProjectByGameModule {
    param([string]$GameModule)
    if ([string]::IsNullOrWhiteSpace($GameModule)) { return $null }
    foreach ($Project in (Get-GameProjects)) {
        if ($Project.GameModule -eq $GameModule) { return $Project }
    }
    return $null
}

# Reads the optional `required_game_module` header of a .scene.json (empty = engine-only scene).
function Get-SceneRequiredGameModule {
    param([string]$ScenePath)
    try {
        $Json = Get-Content -Raw -Encoding UTF8 -Path $ScenePath | ConvertFrom-Json
        if ($null -ne $Json.required_game_module) { return [string]$Json.required_game_module }
    } catch {}
    return ""
}

function Get-TestsExe {
    param([string]$Preset = "windows-debug")
    return Join-Path $RepoRoot "build\$Preset\bin\plana_tests.exe"
}

# DevTools scene handoff: an engine that reopened itself in another game executable exits after starting
# its successor (a child process that inherits the redirected log). Adopt that child so the menu, log
# viewer and shutdown keep tracking the running engine.
function Find-HandoffSuccessor {
    param([int]$ParentPid)
    try {
        $Children = @(Get-CimInstance Win32_Process -Filter "ParentProcessId = $ParentPid" -ErrorAction Stop |
            Where-Object { $_.Name -like "plana*.exe" })
    } catch {
        return $null
    }
    foreach ($Child in $Children) {
        $Proc = Get-Process -Id $Child.ProcessId -ErrorAction SilentlyContinue
        if ($null -ne $Proc -and -not $Proc.HasExited) {
            $SceneLabel = [System.IO.Path]::GetFileNameWithoutExtension($Child.Name)
            if ($Child.CommandLine -match '--scene\s+"?([^"\s]+)') {
                $SceneLabel = "{0} / {1}" -f $SceneLabel, [System.IO.Path]::GetFileName($Matches[1])
            }
            return @{ Process = $Proc; Label = $SceneLabel }
        }
    }
    return $null
}

function Get-EngineFailureText {
    param($ExitCode)
    $Reason = Get-Content -Encoding UTF8 -Path $EngineErrLog -ErrorAction SilentlyContinue |
        Where-Object { $_ -match '\[(ERROR|FATAL)\]' } | Select-Object -First 1
    if ($Reason) { return $Reason }
    return "종료 코드 $ExitCode. 로그: scratch\logs"
}

function Test-EngineAlive {
    if ($null -ne $Script:EngineProcess) {
        if (-not $Script:EngineProcess.HasExited) {
            return $true
        }
        $Successor = Find-HandoffSuccessor -ParentPid $Script:EngineProcess.Id
        if ($null -ne $Successor) {
            $Script:EngineProcess = $Successor.Process
            $Script:EngineSceneLabel = $Successor.Label
            return $true
        }
        # An adopted successor has no exit code to read ($null), so only the launcher's own engine reports one.
        $ExitCode = $Script:EngineProcess.ExitCode
        if ($null -ne $ExitCode -and $ExitCode -ne 0) {
            $Script:EngineFailure = Get-EngineFailureText -ExitCode $ExitCode
        }
        $Script:EngineProcess = $null
        $Script:EnginePort = 0
        $Script:EngineSceneLabel = ""
        $Script:EngineSceneRaw = ""
    }
    return $false
}

# The engine's stdout/stderr go to these files for AI agents and scripts to read; the launcher shows no log window.
function Initialize-LogSessionFiles {
    New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
    try {
        [System.IO.File]::WriteAllText($EngineOutLog, "", (New-Object System.Text.UTF8Encoding($false)))
        [System.IO.File]::WriteAllText($EngineErrLog, "", (New-Object System.Text.UTF8Encoding($false)))
    } catch {}
}

function Test-ItemEnabled {
    param($Item)
    if ($null -eq $Item) {
        return $false
    }
    if ($Item.ContainsKey("Enabled") -and (-not [bool]$Item.Enabled)) {
        return $false
    }
    return $true
}

function Find-NextEnabledIndex {
    param(
        [array]$Items,
        [int]$StartIdx,
        [int]$Delta
    )
    if ($Items.Count -eq 0) {
        return 0
    }
    $Idx = $StartIdx
    for ($step = 0; $step -lt $Items.Count; $step++) {
        $Idx = ($Idx + $Delta + $Items.Count) % $Items.Count
        if (Test-ItemEnabled $Items[$Idx]) {
            return $Idx
        }
    }
    return $StartIdx
}

function Get-ItemsSignature {
    param([array]$Items)
    $AliveFlag = if (Test-EngineAlive) { "1" } else { "0" }
    Receive-BuildCleanupWarning
    $Parts = @("$AliveFlag`:$($Script:EnginePort)`:$($Script:EngineSceneRaw)`:$($Script:LastSpawnedEntity)`:$($Script:BuildCleanupWarning)`:$($Script:EngineFailure)")
    foreach ($Item in $Items) {
        $En = if (Test-ItemEnabled $Item) { "1" } else { "0" }
        $Parts += "$($Item.Id)=$En"
    }
    return ($Parts -join "|")
}

function Test-InteractiveConsole {
    try {
        return (-not [Console]::IsInputRedirected) -and (-not [Console]::IsOutputRedirected)
    } catch {
        return $false
    }
}

function Wait-ForContinue {
    # -Action runs (AI agents, shortcuts) have no menu to return to.
    if (-not [string]::IsNullOrWhiteSpace($Action)) { return }
    if (Test-InteractiveConsole) {
        Write-Host "`n메뉴로 돌아가려면 아무 키(Enter/Esc/Space)나 누르세요..." -ForegroundColor DarkGray
        $null = [Console]::ReadKey($true)
    } else {
        $null = Read-Host "`n메뉴로 돌아가려면 Enter를 누르세요"
    }
}

# Console display width of one character: Hangul / CJK / full-width forms take 2 columns.
function Get-CharColumns {
    param([char]$Ch)
    $Code = [int]$Ch
    if (($Code -ge 0x1100 -and $Code -le 0x11FF) -or
        ($Code -ge 0x2E80 -and $Code -le 0x9FFF) -or
        ($Code -ge 0xAC00 -and $Code -le 0xD7AF) -or
        ($Code -ge 0xF900 -and $Code -le 0xFAFF) -or
        ($Code -ge 0xFF01 -and $Code -le 0xFF60)) { return 2 }
    return 1
}

function Get-DisplayColumns {
    param([string]$Text)
    $Cols = 0
    foreach ($Ch in $Text.ToCharArray()) { $Cols += Get-CharColumns $Ch }
    return $Cols
}

function Format-FixedColumn {
    param(
        [string]$Text,
        [int]$TargetColumns = 76
    )
    $Cols = 0
    $Builder = New-Object System.Text.StringBuilder
    foreach ($Ch in $Text.ToCharArray()) {
        $Width = Get-CharColumns $Ch
        if (($Cols + $Width) -gt $TargetColumns) {
            break
        }
        $null = $Builder.Append($Ch)
        $Cols += $Width
    }
    if ($Cols -lt $TargetColumns) {
        $null = $Builder.Append(" " * ($TargetColumns - $Cols))
    }
    return $Builder.ToString()
}

# Word-wraps $Prefix + $Text into exactly $LineCount rows of $TargetColumns display columns (Hangul = 2).
# Continuation rows start with $Indent. A fixed row count keeps in-place redraws from leaving stale rows;
# overflow past the last row is cut.
function Split-FixedColumns {
    param(
        [string]$Text,
        [string]$Prefix = "",
        [string]$Indent = "",
        [int]$TargetColumns = 76,
        [int]$LineCount = 2
    )
    $Lines = @()
    $Current = $Prefix
    $RowHasWord = $false
    foreach ($Word in ($Text -split ' ')) {
        if ($Word.Length -eq 0) { continue }
        $Candidate = if ($RowHasWord) { $Current + " " + $Word } else { $Current + $Word }
        if ($RowHasWord -and (Get-DisplayColumns $Candidate) -gt $TargetColumns) {
            $Lines += $Current
            $Current = $Indent + $Word
        } else {
            $Current = $Candidate
        }
        $RowHasWord = $true
    }
    $Lines += $Current
    while ($Lines.Count -lt $LineCount) { $Lines += "" }
    return @($Lines[0..($LineCount - 1)] | ForEach-Object { Format-FixedColumn -Text $_ -TargetColumns $TargetColumns })
}

function Select-InteractiveMenu {
    param(
        [scriptblock]$RenderHeader,
        [array]$Items = @(),
        [scriptblock]$GetItems = $null,
        [scriptblock]$RenderFooter = $null,
        [int]$DefaultIndex = 0,
        [bool]$AllowEscCancel = $false
    )

    if ($null -ne $GetItems) {
        $Items = @(& $GetItems)
    }

    if (-not (Test-InteractiveConsole)) {
        & $RenderHeader
        for ($i = 0; $i -lt $Items.Count; $i++) {
            $Item = $Items[$i]
            $IsEn = Test-ItemEnabled $Item
            $LineColor = if ($IsEn) { "White" } else { "DarkGray" }
            Write-Host ("   [{0}] {1}" -f $Item.Key, $Item.Label) -ForegroundColor $LineColor
        }
        $Raw = Read-Host "`n번호 또는 단축키 입력"
        if ([string]::IsNullOrWhiteSpace($Raw)) {
            if (Test-ItemEnabled $Items[$DefaultIndex]) {
                return $Items[$DefaultIndex].Id
            }
            return ""
        }
        $Norm = $Raw.Trim().ToUpperInvariant()
        foreach ($Item in $Items) {
            if (($Item.Key.ToUpperInvariant() -eq $Norm -or $Item.Id.ToUpperInvariant() -eq $Norm) -and (Test-ItemEnabled $Item)) {
                return $Item.Id
            }
        }
        return ""
    }

    $Selected = [Math]::Max(0, [Math]::Min($DefaultIndex, $Items.Count - 1))
    if (-not (Test-ItemEnabled $Items[$Selected])) {
        $Selected = Find-NextEnabledIndex -Items $Items -StartIdx ($Items.Count - 1) -Delta 1
    }
    $LastSignature = Get-ItemsSignature -Items $Items
    Clear-Host

    $PrevCursorVisible = $true
    $OrigConsoleMode = [uint32]0
    try {
        $PrevCursorVisible = [Console]::CursorVisible
        [Console]::CursorVisible = $false
        $OrigConsoleMode = [PlanaConsoleTui]::EnterMouseMenuMode()
    } catch {}

    $NeedRedraw = $true
    $MenuStartRow = 6
    $BarCols = 76

    try {
        while ($true) {
            if ($NeedRedraw) {
                try { [Console]::SetCursorPosition(0, 0) } catch { Clear-Host }
                try { $BarCols = [Math]::Min(78, [Math]::Max(64, [Console]::WindowWidth - 4)) } catch {}

                & $RenderHeader
                try { $MenuStartRow = [Console]::CursorTop } catch { $MenuStartRow = 6 }

                for ($i = 0; $i -lt $Items.Count; $i++) {
                    $Item = $Items[$i]
                    $IsEn = Test-ItemEnabled $Item
                    $LineText = "[{0}] {1}" -f $Item.Key, $Item.Label
                    if ($i -eq $Selected) {
                        if ($IsEn) {
                            $Full = Format-FixedColumn -Text (" > " + $LineText) -TargetColumns $BarCols
                            Write-Host $Full -ForegroundColor Black -BackgroundColor Cyan
                        } else {
                            $Full = Format-FixedColumn -Text (" - " + $LineText) -TargetColumns $BarCols
                            Write-Host $Full -ForegroundColor Gray -BackgroundColor DarkGray
                        }
                    } else {
                        $Full = Format-FixedColumn -Text ("   " + $LineText) -TargetColumns $BarCols
                        $Color = if (-not $IsEn) {
                            "DarkGray"
                        } elseif ($Item.Color) {
                            $Item.Color
                        } else {
                            "White"
                        }
                        Write-Host $Full -ForegroundColor $Color
                    }
                }

                Write-Host ("-" * $BarCols) -ForegroundColor DarkCyan
                $ActiveItem = $Items[$Selected]
                $ActiveEnabled = Test-ItemEnabled $ActiveItem
                $ActiveDesc = if ($ActiveItem.Desc) { $ActiveItem.Desc } else { "" }
                $DescColor = if ($ActiveEnabled) { "Yellow" } else { "DarkGray" }
                foreach ($DescLine in (Split-FixedColumns -Text $ActiveDesc -Prefix "  설명 : " -Indent "         " -TargetColumns $BarCols -LineCount 2)) {
                    Write-Host $DescLine -ForegroundColor $DescColor
                }
                if ($null -ne $RenderFooter) {
                    & $RenderFooter $BarCols
                }
                $NeedRedraw = $false
            }

            $Ev = [PlanaConsoleTui]::ReadNextEvent()
            switch ($Ev.Kind) {
                0 {
                    # Idle tick (250ms): refresh dynamic enabled/disabled state if engine window opened/closed
                    if ($null -ne $GetItems) {
                        $UpdatedItems = @(& $GetItems)
                        $NewSig = Get-ItemsSignature -Items $UpdatedItems
                        if ($NewSig -ne $LastSignature) {
                            $Items = $UpdatedItems
                            $LastSignature = $NewSig
                            if (-not (Test-ItemEnabled $Items[$Selected])) {
                                $Selected = Find-NextEnabledIndex -Items $Items -StartIdx ($Items.Count - 1) -Delta 1
                            }
                            $NeedRedraw = $true
                        }
                    }
                }
                1 {
                    # Keyboard VirtualKey codes: 38=Up, 40=Down, 36=Home, 35=End, 13=Enter, 32=Space, 27=Esc
                    switch ($Ev.VirtualKey) {
                        38 {
                            $Selected = Find-NextEnabledIndex -Items $Items -StartIdx $Selected -Delta -1
                            $NeedRedraw = $true
                        }
                        40 {
                            $Selected = Find-NextEnabledIndex -Items $Items -StartIdx $Selected -Delta 1
                            $NeedRedraw = $true
                        }
                        36 {
                            $FirstEn = Find-NextEnabledIndex -Items $Items -StartIdx ($Items.Count - 1) -Delta 1
                            if ($Selected -ne $FirstEn) { $Selected = $FirstEn; $NeedRedraw = $true }
                        }
                        35 {
                            $LastEn = Find-NextEnabledIndex -Items $Items -StartIdx 0 -Delta -1
                            if ($Selected -ne $LastEn) { $Selected = $LastEn; $NeedRedraw = $true }
                        }
                        13 {
                            if (Test-ItemEnabled $Items[$Selected]) {
                                Write-Host ""
                                return $Items[$Selected].Id
                            }
                        }
                        32 {
                            if (Test-ItemEnabled $Items[$Selected]) {
                                Write-Host ""
                                return $Items[$Selected].Id
                            }
                        }
                        27 {
                            if ($AllowEscCancel) {
                                return "__CANCEL__"
                            }
                        }
                        default {
                            $Pressed = [string]$Ev.KeyChar
                            if (-not [string]::IsNullOrWhiteSpace($Pressed)) {
                                $Upper = $Pressed.ToUpperInvariant()
                                for ($k = 0; $k -lt $Items.Count; $k++) {
                                    if ($Items[$k].Key.ToUpperInvariant() -eq $Upper) {
                                        $Selected = $k
                                        if (Test-ItemEnabled $Items[$k]) {
                                            Write-Host ""
                                            return $Items[$k].Id
                                        }
                                        $NeedRedraw = $true
                                        break
                                    }
                                }
                            }
                        }
                    }
                }
                2 {
                    # Mouse hover over menu row
                    $RowIdx = $Ev.MouseY - $MenuStartRow
                    if ($RowIdx -ge 0 -and $RowIdx -lt $Items.Count -and $Ev.MouseX -ge 0 -and $Ev.MouseX -lt $BarCols) {
                        if ($Selected -ne $RowIdx) {
                            $Selected = $RowIdx
                            $NeedRedraw = $true
                        }
                    }
                }
                3 {
                    # Mouse left-click on menu row
                    $RowIdx = $Ev.MouseY - $MenuStartRow
                    if ($RowIdx -ge 0 -and $RowIdx -lt $Items.Count -and $Ev.MouseX -ge 0 -and $Ev.MouseX -lt $BarCols) {
                        $Selected = $RowIdx
                        if (Test-ItemEnabled $Items[$RowIdx]) {
                            Write-Host ""
                            return $Items[$RowIdx].Id
                        }
                        $NeedRedraw = $true
                    }
                }
                4 {
                    # Mouse scroll wheel
                    if ($Ev.WheelDelta -gt 0) {
                        $Selected = Find-NextEnabledIndex -Items $Items -StartIdx $Selected -Delta -1
                    } else {
                        $Selected = Find-NextEnabledIndex -Items $Items -StartIdx $Selected -Delta 1
                    }
                    $NeedRedraw = $true
                }
            }
        }
    } finally {
        try { [PlanaConsoleTui]::RestoreConsoleMode($OrigConsoleMode) } catch {}
        try { [Console]::CursorVisible = $PrevCursorVisible } catch {}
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

function Stop-RunningEngine {
    if (-not (Test-EngineAlive)) {
        return
    }

    $Exe = Get-PlanaExe -Preset "windows-debug"
    if ($Script:EnginePort -gt 0 -and (Test-Path $Exe)) {
        $ShutdownScript = Join-Path $LogDir "launcher_shutdown.jsonl"
        [System.IO.File]::WriteAllText($ShutdownScript, '{"jsonrpc":"2.0","id":1,"method":"engine.quit","params":{}}' + "`n", (New-Object System.Text.UTF8Encoding($false)))
        & $Exe --connect-port $Script:EnginePort --script $ShutdownScript >$null 2>&1
    }

    if (-not $Script:EngineProcess.WaitForExit(2500)) {
        Stop-Process -Id $Script:EngineProcess.Id -Force -ErrorAction SilentlyContinue
        $null = $Script:EngineProcess.WaitForExit(1000)
    }

    Write-Host ("[종료] 실행 중이던 엔진 창(PID: {0})을 정리했습니다." -f $Script:EngineProcess.Id) -ForegroundColor DarkYellow
    $Script:EngineProcess = $null
    $Script:EnginePort = 0
    $Script:EngineSceneLabel = ""
    $Script:EngineSceneRaw = ""
}

# Newest write time of any file the executables are built from (C++/Slang sources, CMake files,
# vcpkg manifest, game descriptors). A `git pull` stamps every changed file with the pull time,
# so an executable older than this was built before the pulled changes and must be rebuilt;
# launching it anyway runs old code against new content (e.g. scene paths it cannot resolve).
$Script:SourceExtensions = @(".cpp", ".h", ".hpp", ".inl", ".slang", ".cmake", ".txt", ".json")
function Get-NewestSourceTime {
    $Newest = [datetime]::MinValue
    $Files = @(Get-ChildItem -File -Path $RepoRoot -Filter "*.json" |
        Where-Object { $_.Name -in @("CMakePresets.json", "vcpkg.json") })
    $Files += @(Get-ChildItem -File -Path $RepoRoot -Filter "CMakeLists.txt")
    foreach ($Dir in @("engine", "tools", "games", "cmake")) {
        $Path = Join-Path $RepoRoot $Dir
        if (-not (Test-Path $Path)) { continue }
        $Files += @(Get-ChildItem -File -Recurse -Path $Path |
            Where-Object {
                $Script:SourceExtensions -contains $_.Extension -and
                ($_.Extension -ne ".json" -or $_.Name -eq "plana_project.json") -and
                ($_.Extension -ne ".txt" -or $_.Name -eq "CMakeLists.txt") -and
                # Game content (scenes, tuning) is data, read at run time; never a reason to rebuild.
                $_.FullName -notmatch '\\games\\[^\\]+\\content\\'
            })
    }
    foreach ($File in $Files) {
        if ($File.LastWriteTime -gt $Newest) { $Newest = $File.LastWriteTime }
    }
    return $Newest
}

function Test-ExeStale {
    param([string]$Exe)
    if (-not (Test-Path $Exe)) { return $true }
    return (Get-Item $Exe).LastWriteTime -lt (Get-NewestSourceTime)
}

# Builds $Preset when $Exe is missing or older than the sources. A running engine holds the
# executable open, so it is closed first.
function Invoke-BuildIfStale {
    param([string]$Exe, [string]$Preset, [string]$What)
    if (-not (Test-ExeStale -Exe $Exe)) { return $true }
    if (Test-Path $Exe) {
        Write-Host "`n[빌드] '$What' 실행 파일이 소스보다 오래되어 증분 빌드를 시작합니다..." -ForegroundColor Yellow
        if (Test-EngineAlive) { Stop-RunningEngine }
    } else {
        Write-Host "`n[빌드] '$What' 실행 파일이 없어 자동 빌드를 시작합니다..." -ForegroundColor Yellow
    }
    & powershell -NoProfile -ExecutionPolicy Bypass -File $BuildScript -Preset $Preset -SkipTests
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $Exe)) {
        Write-Host "[오류] 빌드에 실패했습니다." -ForegroundColor Red
        return $false
    }
    return $true
}

function Ensure-EngineBuilt {
    param([string]$Preset = "windows-debug")
    return Invoke-BuildIfStale -Exe (Get-PlanaExe -Preset $Preset) -Preset $Preset -What "$Preset plana"
}

function Ensure-ProjectBuilt {
    param($Project, [string]$Preset = "windows-debug")
    return Invoke-BuildIfStale -Exe (Get-ProjectExe -Project $Project -Preset $Preset) -Preset $Preset -What $Project.Executable
}

function Start-EngineWindow {
    param(
        [string]$SceneArg = "sandbox",
        [switch]$RebuildFirst,
        # Game / sample project (from Get-GameProjects) whose executable hosts the scene; $null = plana.exe.
        $Project = $null
    )

    if ($RebuildFirst) {
        Stop-RunningEngine
        Write-Host "`n[빌드] windows-debug 증분 빌드 중..." -ForegroundColor Cyan
        & powershell -NoProfile -ExecutionPolicy Bypass -File $BuildScript -Preset windows-debug -SkipTests
        if ($LASTEXITCODE -ne 0) {
            Write-Host "[오류] 빌드 실패로 실행을 중단합니다." -ForegroundColor Red
            Wait-ForContinue
            return
        }
    } else {
        if (-not (Ensure-EngineBuilt -Preset "windows-debug")) {
            Wait-ForContinue
            return
        }
        if ($null -ne $Project -and -not (Ensure-ProjectBuilt -Project $Project -Preset "windows-debug")) {
            Wait-ForContinue
            return
        }
        if (Test-EngineAlive) {
            Stop-RunningEngine
        }
    }

    New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
    $Exe = if ($null -ne $Project) { Get-ProjectExe -Project $Project -Preset "windows-debug" } else { Get-PlanaExe -Preset "windows-debug" }
    $PortToUse = Find-FreeLoopbackPort -PreferredPort 19777

    $SceneLabel = switch ($SceneArg) {
        "sandbox" { "기본 샘플 씬" }
        "cube" { "회전 큐브 데모" }
        "triangle" { "컬러 삼각형 데모" }
        "empty" { "빈 3D 월드" }
        default { [System.IO.Path]::GetFileName($SceneArg) }
    }
    if ($null -ne $Project) {
        $SceneLabel = "{0} / {1}" -f $Project.DisplayName, $SceneLabel
    }

    Initialize-LogSessionFiles
    $Script:EngineFailure = ""

    $ModeFlag = "--window"
    $ArgList = @(
        $ModeFlag,
        "--scene", $SceneArg,
        "--content-root", $ContentDir,
        "--agent-port", "$PortToUse",
        "--maximized"
    )

    $Proc = Start-Process -FilePath $Exe `
        -ArgumentList $ArgList `
        -WorkingDirectory $RepoRoot `
        -NoNewWindow `
        -RedirectStandardOutput $EngineOutLog `
        -RedirectStandardError $EngineErrLog `
        -PassThru
    # Without this, Windows PowerShell 5.1 leaves ExitCode empty after the process ends.
    $null = $Proc.Handle

    # The engine listens on its agent port only once the scene has loaded; before that a load error ends the process.
    Write-Host "`n씬을 여는 중입니다..." -ForegroundColor Cyan
    $Deadline = (Get-Date).AddSeconds(60)
    while (-not $Proc.HasExited -and (Get-Date) -lt $Deadline -and -not (Test-LoopbackPortListening -Port $PortToUse)) {
        Start-Sleep -Milliseconds 100
    }
    if ($Proc.HasExited -and $Proc.ExitCode -ne 0) {
        $Script:EngineFailure = Get-EngineFailureText -ExitCode $Proc.ExitCode
        Write-Host "`n[오류] 씬을 열지 못했습니다. 로그:" -ForegroundColor Red
        if (Test-Path $EngineOutLog) { Get-Content $EngineOutLog | Select-Object -Last 15 }
        if (Test-Path $EngineErrLog) { Get-Content $EngineErrLog | Select-Object -Last 15 }
        Wait-ForContinue
        return
    }

    $Script:EngineProcess = $Proc
    $Script:EnginePort = $PortToUse
    $Script:EngineSceneRaw = $SceneArg
    $Script:EngineSceneLabel = $SceneLabel
    $Script:LastSpawnedEntity = ""
    $Script:LastSceneArg = $SceneArg
    $Script:LastSceneProject = $Project
}

function Invoke-ScenePicker {
    if (-not (Ensure-EngineBuilt -Preset "windows-debug")) {
        Wait-ForContinue
        return
    }
    $ScenesDir = Join-Path $ContentDir "scenes"
    $LocalScenesDir = Join-Path $ContentDir "local\scenes"
    $SceneFiles = @()
    # Committed scenes (content/scenes/, any depth) first, then gitignored local-only scenes under
    # content/local/scenes/<asset>/, matching the DevTools "Load Scene" grouping.
    if (Test-Path $ScenesDir) {
        $SceneFiles += @(Get-ChildItem -File -Recurse -Path $ScenesDir -Filter "*.scene.json" |
            Where-Object { $_.Name -ne "default_sandbox.scene.json" } |
            Sort-Object FullName)
    }
    if (Test-Path $LocalScenesDir) {
        $SceneFiles += @(Get-ChildItem -File -Recurse -Path $LocalScenesDir -Filter "*.scene.json" | Sort-Object FullName)
    }

    $SubItems = @(
        @{ Id = "sandbox"; Key = "1"; Label = "기본 샘플 씬"; Desc = "바닥/구체/박스/조명이 배치된 기본 3D 월드(default_sandbox.scene.json)입니다."; Color = "Green"; Enabled = $true },
        @{ Id = "cube"; Key = "2"; Label = "회전 큐브 데모"; Desc = "렌더링 파이프라인 동작 확인용 내장 회전 정육면체 화면입니다."; Color = "White"; Enabled = $true },
        @{ Id = "triangle"; Key = "3"; Label = "컬러 삼각형 데모"; Desc = "그래픽 장치 초기화 확인용 가장 단순한 내장 삼각형 화면입니다."; Color = "White"; Enabled = $true },
        @{ Id = "empty"; Key = "4"; Label = "빈 3D 월드"; Desc = "아무 물체도 없는 빈 공간입니다."; Color = "White"; Enabled = $true }
    )
    # Scenes declaring `required_game_module` open in the game executable that provides that module.
    $SceneProjects = @{}
    # Menu item id -> --scene argument (engine scenes use their path as id; game scenes are "<project>|game://...").
    $SceneArgById = @{}
    $Idx = 5
    foreach ($File in $SceneFiles) {
        # VFS logical path (engine://scenes/... or engine://local/scenes/...), the same form DevTools "Load Scene" uses.
        $SceneId = "engine://" + $File.FullName.Substring($ContentDir.Length + 1).Replace("\", "/")
        $IsLocal = $File.FullName.StartsWith($LocalScenesDir + "\", [System.StringComparison]::OrdinalIgnoreCase)
        if ($IsLocal) {
            $RelPath = $File.FullName.Substring($LocalScenesDir.Length + 1).Replace("\", "/")
            $Label = ("{0}  (로컬)" -f ($RelPath -replace "\.scene\.json$", ""))
            $Desc = "content\local\scenes 폴더의 로컬 전용 씬(커밋되지 않음)을 불러와 엽니다."
        } else {
            $RelPath = $File.FullName.Substring($ScenesDir.Length + 1).Replace("\", "/")
            $Label = ($RelPath -replace "\.scene\.json$", "")
            $Desc = "content\scenes 폴더에 저장된 씬 파일을 불러와 엽니다."
        }
        $SceneArgById[$SceneId] = $SceneId
        $Required = Get-SceneRequiredGameModule -ScenePath $File.FullName
        if (-not [string]::IsNullOrWhiteSpace($Required)) {
            $Owner = Find-ProjectByGameModule -GameModule $Required
            if ($null -ne $Owner) {
                $SceneProjects[$SceneId] = $Owner
                $Label = ("{0}  ({1})" -f $Label, $Owner.DisplayName)
                $Desc = ("게임 모듈 '{0}'이 필요한 씬이라 {1}.exe로 엽니다." -f $Required, $Owner.Executable)
            } else {
                $Desc = ("[주의] 게임 모듈 '{0}'을 제공하는 프로젝트가 없어 상호작용 없이 plana.exe로 엽니다." -f $Required)
            }
        }
        $SubItems += @{
            Id = $SceneId
            Key = "$Idx"
            Label = $Label
            Desc = $Desc
            Color = "White"
            Enabled = $true
        }
        $Idx++
    }
    # Each game project's own scenes (games/<name>/content/scenes/) only open in that project's executable.
    foreach ($Project in (Get-GameProjects)) {
        $GameScenesDir = Join-Path $Project.ContentDir "scenes"
        if (-not (Test-Path $GameScenesDir)) { continue }
        foreach ($File in @(Get-ChildItem -File -Recurse -Path $GameScenesDir -Filter "*.scene.json" | Sort-Object FullName)) {
            $RelPath = $File.FullName.Substring($GameScenesDir.Length + 1).Replace("\", "/")
            $SceneId = ("{0}|game://scenes/{1}" -f $Project.Name, $RelPath)
            $SceneArgById[$SceneId] = ("game://scenes/{0}" -f $RelPath)
            $SceneProjects[$SceneId] = $Project
            $SubItems += @{
                Id = $SceneId
                Key = "$Idx"
                Label = ("{0}  ({1})" -f ($RelPath -replace "\.scene\.json$", ""), $Project.DisplayName)
                Desc = ("{0} 프로젝트의 씬이라 {1}.exe로 엽니다." -f $Project.DisplayName, $Project.Executable)
                Color = "White"
                Enabled = $true
            }
            $Idx++
        }
    }
    $SubItems += @{ Id = "__CANCEL__"; Key = "0"; Label = "뒤로 가기"; Desc = "씬을 바꾸지 않고 메인 메뉴로 돌아갑니다. (Esc 키로도 가능)"; Color = "White"; Enabled = $true }

    $Chosen = Select-InteractiveMenu -AllowEscCancel $true -RenderHeader {
        Write-Host "============================================================================" -ForegroundColor DarkCyan
        Write-Host "   열고 싶은 씬 선택" -ForegroundColor Cyan
        Write-Host "============================================================================" -ForegroundColor DarkCyan
    } -Items $SubItems

    if ([string]::IsNullOrWhiteSpace($Chosen) -or $Chosen -eq "__CANCEL__") {
        return
    }
    Start-EngineWindow -SceneArg $SceneArgById[$Chosen] -Project $SceneProjects[$Chosen]
}

function Invoke-HeadlessCapturePreview {
    Clear-Host
    if (-not (Ensure-EngineBuilt -Preset "windows-debug")) {
        return
    }
    $CaptureDir = Join-Path $RepoRoot "scratch\captures"
    New-Item -ItemType Directory -Force -Path $CaptureDir | Out-Null
    $OutPng = Join-Path $CaptureDir "m5_showcase_preview.png"

    $Exe = Get-PlanaExe -Preset "windows-debug"
    Write-Host "[화면 캡처] 3D 창을 띄우지 않고 M5 휴머노이드 쇼케이스 1280x720 화면을 그리는 중 (15 프레임 진행)..." -ForegroundColor Cyan
    & $Exe --headless --scene engine://scenes/m5_humanoid_showcase.scene.json --content-root $ContentDir --frames 15 --width 1280 --height 720 --capture $OutPng
    if ($LASTEXITCODE -eq 0 -and (Test-Path $OutPng)) {
        Write-Host "[완료] PNG 이미지가 저장되어 바로 엽니다: $OutPng" -ForegroundColor Green
        Invoke-Item $OutPng
    } else {
        Write-Host "[오류] 이미지 렌더링 캡처에 실패했습니다. (종료 코드: $LASTEXITCODE)" -ForegroundColor Red
    }
}

function Invoke-LiveIpcSpawnDemo {
    param([switch]$Silent)
    if (-not $Silent) {
        Clear-Host
    }
    if (-not (Ensure-EngineBuilt -Preset "windows-debug")) {
        return
    }

    $TargetPort = 19777
    if (Test-EngineAlive) {
        $TargetPort = $Script:EnginePort
    } else {
        $Listening19777 = Get-NetTCPConnection -LocalAddress "127.0.0.1" -LocalPort 19777 -State Listen -ErrorAction SilentlyContinue
        if (-not $Listening19777) {
            if (-not $Silent) {
                Write-Host "[자동 시작] 열려 있는 3D 창이 없어 기본 3D 화면을 먼저 엽니다..." -ForegroundColor Yellow
            }
            Start-EngineWindow -SceneArg "engine://scenes/m5_humanoid_showcase.scene.json"
            if (-not (Test-EngineAlive)) {
                return
            }
            $TargetPort = $Script:EnginePort
            Start-Sleep -Milliseconds 300
        }
    }

    $Exe = Get-PlanaExe -Preset "windows-debug"
    $RandX = [Math]::Round((Get-Random -Minimum -25 -Maximum 26) / 10.0, 2)
    $RandY = [Math]::Round((Get-Random -Minimum 8 -Maximum 28) / 10.0, 2)
    $RandZ = [Math]::Round((Get-Random -Minimum -20 -Maximum 21) / 10.0, 2)
    $Shape = @("sphere", "box")[(Get-Random -Minimum 0 -Maximum 2)]
    $EntityName = "Live" + $Shape + "_" + (Get-Random -Minimum 100 -Maximum 999)

    $TmpScript = Join-Path $RepoRoot "scratch\launcher_ipc_spawn.jsonl"
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $TmpScript) | Out-Null

    $Lines = @(
        ('{"jsonrpc":"2.0","id":1,"method":"entity.spawn","params":{"name":"' + $EntityName + '","components":{"Transform":{"position":[' + $RandX + ',' + $RandY + ',' + $RandZ + '],"scale":[0.9,0.9,0.9]},"StaticMesh":{"mesh_asset_path":"engine://primitives/' + $Shape + '","material_override_path":"engine://materials/checker","tint_color":[1.0,0.82,0.22,1.0],"wireframe_debug":true},"KinematicMotion":{"angular_velocity_rad":[0.4,1.3,0.2],"enabled":true}}}}'),
        '{"jsonrpc":"2.0","id":2,"method":"debug.draw","params":{"kind":"axes","origin":[0.0,0.05,0.0],"length":2.0,"duration_frames":0}}',
        '{"jsonrpc":"2.0","id":3,"method":"perf.snapshot","params":{}}'
    )
    [System.IO.File]::WriteAllLines($TmpScript, $Lines, (New-Object System.Text.UTF8Encoding($false)))

    if ($Silent) {
        & $Exe --connect-port $TargetPort --script $TmpScript >$null 2>&1
        if ($LASTEXITCODE -eq 0) {
            $Script:LastSpawnedEntity = $EntityName
        }
    } else {
        Write-Host ("[외부 제어 전송] 실행 중인 3D 창(127.0.0.1:{0})에 새 도형 '{1}' 추가 요청..." -f $TargetPort, $EntityName) -ForegroundColor Cyan
        & $Exe --connect-port $TargetPort --script $TmpScript
        if ($LASTEXITCODE -eq 0) {
            $Script:LastSpawnedEntity = $EntityName
            Write-Host "`n[완료] 열려 있는 3D 화면에 회전 도형과 좌표축이 실시간으로 추가되었습니다!" -ForegroundColor Green
        } else {
            Write-Host "`n[오류] 실행 중인 엔진에 명령을 보내지 못했습니다." -ForegroundColor Red
        }
    }
}

function Invoke-TestMenu {
    if (-not (Ensure-EngineBuilt -Preset "windows-debug")) {
        Wait-ForContinue
        return
    }
    $TestsExe = Get-TestsExe -Preset "windows-debug"
    if (-not (Test-Path $TestsExe)) {
        Clear-Host
        Stop-RunningEngine
        & powershell -NoProfile -ExecutionPolicy Bypass -File $BuildScript -Preset windows-debug
        Wait-ForContinue
        return
    }

    $TestItems = @(
        @{ Id = "all"; Key = "1"; Label = "전체 테스트 실행"; Desc = "모든 엔진 모듈의 자동 검증 테스트를 처음부터 끝까지 실행합니다."; Color = "Green"; Enabled = $true },
        @{ Id = "humanoid"; Key = "2"; Label = "휴머노이드 / IK / 래그돌 테스트"; Desc = "VRM 휴머노이드 가져오기, 리타게팅, 발·시선·손 IK, 래그돌, 휴머노이드 렌더링을 검증합니다."; Color = "Cyan"; Enabled = $true },
        @{ Id = "physics"; Key = "3"; Label = "물리 / 입력 / 애니메이션 기본 테스트"; Desc = "Jolt 물리(차량 포함), 입력 액션, 스켈레탈 애니메이션 블렌드와 2본 IK 기본 동작을 검증합니다."; Color = "White"; Enabled = $true },
        @{ Id = "agent"; Key = "4"; Label = "외부 제어 / AI 연동 테스트"; Desc = "실행 중인 엔진 원격 제어(IPC)와 AI 연동(MCP) 기능만 검증합니다."; Color = "White"; Enabled = $true },
        @{ Id = "world"; Key = "5"; Label = "월드 / 실시간 반영 테스트"; Desc = "오브젝트 관리(ECS), 씬 저장/불러오기, 실시간 수정 반영을 검증합니다."; Color = "White"; Enabled = $true },
        @{ Id = "render"; Key = "6"; Label = "그래픽 렌더링 테스트"; Desc = "그래픽 장치 동작과 렌더링 결과가 기준 이미지와 일치하는지 검증합니다."; Color = "White"; Enabled = $true },
        @{ Id = "smoke"; Key = "7"; Label = "로컬 씬 로드 점검"; Desc = "content\local\scenes의 로컬 전용 씬(CI가 보지 못함)을 모두 헤드리스로 열어 봅니다."; Color = "White"; Enabled = $true },
        @{ Id = "__CANCEL__"; Key = "0"; Label = "뒤로 가기"; Desc = "테스트를 실행하지 않고 메인 메뉴로 돌아갑니다. (Esc 키로도 가능)"; Color = "White"; Enabled = $true }
    )

    $Choice = Select-InteractiveMenu -AllowEscCancel $true -RenderHeader {
        Write-Host "============================================================================" -ForegroundColor DarkCyan
        Write-Host "   자동 테스트 선택" -ForegroundColor Cyan
        Write-Host "============================================================================" -ForegroundColor DarkCyan
    } -Items $TestItems

    if ([string]::IsNullOrWhiteSpace($Choice) -or $Choice -eq "__CANCEL__") {
        return
    }

    Clear-Host
    Push-Location $RepoRoot
    try {
        switch ($Choice) {
            "humanoid" { & $TestsExe "[m5]" }
            "physics" { & $TestsExe "[m4]" }
            "agent" { & $TestsExe "[agent]" }
            "world" { & $TestsExe "[world]" }
            "render" { & $TestsExe "[render],[rhi]" }
            "smoke" { & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "smoke_scenes.ps1") -Preset windows-debug }
            default { & $TestsExe }
        }
    } finally {
        Pop-Location
    }
    Wait-ForContinue
}

function Invoke-FullBuildMenu {
    $BuildItems = @(
        @{ Id = "windows-debug"; Key = "1"; Label = "일반 디버그 빌드 (windows-debug)"; Desc = "3D 창 지원 개발용 빌드와 코드 검사/전체 테스트를 실행합니다."; Color = "Green"; Enabled = $true },
        @{ Id = "headless-debug"; Key = "2"; Label = "창 없는 빌드 (headless-debug)"; Desc = "창 기능 없이 동작하는 백그라운드 빌드가 정상인지 검증합니다."; Color = "White"; Enabled = $true },
        @{ Id = "windows-release"; Key = "3"; Label = "릴리스 최적화 빌드 (windows-release)"; Desc = "실행 속도를 최적화한 배포용 빌드를 만들고 검증합니다."; Color = "White"; Enabled = $true },
        @{ Id = "__CANCEL__"; Key = "0"; Label = "뒤로 가기"; Desc = "빌드를 시작하지 않고 메인 메뉴로 돌아갑니다. (Esc 키로도 가능)"; Color = "White"; Enabled = $true }
    )

    $Choice = Select-InteractiveMenu -AllowEscCancel $true -RenderHeader {
        Write-Host "============================================================================" -ForegroundColor DarkCyan
        Write-Host "   빌드 프리셋 선택" -ForegroundColor Cyan
        Write-Host "============================================================================" -ForegroundColor DarkCyan
    } -Items $BuildItems

    if ([string]::IsNullOrWhiteSpace($Choice) -or $Choice -eq "__CANCEL__") {
        return
    }

    Clear-Host
    Stop-RunningEngine
    & powershell -NoProfile -ExecutionPolicy Bypass -File $BuildScript -Preset $Choice
    Wait-ForContinue
}

$RenderMainHeader = {
    $WinBuilt = Test-Path (Get-PlanaExe -Preset "windows-debug")
    $HeadlessBuilt = Test-Path (Get-PlanaExe -Preset "headless-debug")
    $StatusWin = if ($WinBuilt) { "준비됨" } else { "미빌드" }
    $StatusHead = if ($HeadlessBuilt) { "준비됨" } else { "미빌드" }
    $Alive = Test-EngineAlive

    Write-Host "============================================================================" -ForegroundColor DarkCyan
    Write-Host "   PlanaEngine 실행기" -ForegroundColor White
    Write-Host "============================================================================" -ForegroundColor DarkCyan
    Write-Host ("  빌드 상태  : 3D 창 모드 [{0}]  |  창 없는 모드(Headless) [{1}]" -f $StatusWin, $StatusHead) -ForegroundColor DarkGray
    if ($Alive) {
        $Line = ("  3D 엔진 창 : [실행 중] 씬: {0} | 제어 포트: {1} | PID: {2}          " -f $Script:EngineSceneLabel, $Script:EnginePort, $Script:EngineProcess.Id)
        Write-Host $Line -ForegroundColor Green
    } else {
        Write-Host "  3D 엔진 창 : [꺼져 있음] [1] 씬 열기를 선택하면 3D 화면이 열립니다. " -ForegroundColor DarkGray
    }
    if (-not [string]::IsNullOrWhiteSpace($Script:EngineFailure)) {
        Split-FixedColumns -Text $Script:EngineFailure -Prefix "  엔진 오류  : " -Indent "               " -LineCount 4 |
            ForEach-Object { Write-Host $_ -ForegroundColor Red }
    }
    $FailedScenes = @(Get-Content -Encoding UTF8 -Path $FailedScenesLog -ErrorAction SilentlyContinue)
    if ($FailedScenes.Count -gt 0) {
        Split-FixedColumns -Text ("{0}개가 열리지 않습니다. 첫 오류: {1}" -f $FailedScenes.Count, $FailedScenes[0]) `
            -Prefix "  로컬 씬    : " -Indent "               " -LineCount 4 |
            ForEach-Object { Write-Host $_ -ForegroundColor Red }
    }
    if (-not [string]::IsNullOrWhiteSpace($Script:BuildCleanupWarning)) {
        Write-Host ("  build 정리 : {0} [5] build 정리 목록에서 확인하세요." -f $Script:BuildCleanupWarning) -ForegroundColor Yellow
    }
    Write-Host "----------------------------------------------------------------------------" -ForegroundColor DarkCyan
}

$RenderSandboxControls = {
    param([int]$Cols = 76)
    # Engine-wide viewport controls only; game-specific controls belong to each game's own docs / in-game UI.
    Write-Host ("-" * $Cols) -ForegroundColor DarkCyan
    Write-Host (Format-FixedColumn -Text "  [3D 창 기본 조작]" -TargetColumns $Cols) -ForegroundColor Cyan
    Write-Host (Format-FixedColumn -Text "   우클릭 드래그: 시점 회전 | W/A/S/D: 이동 | Shift: 빠르게 이동" -TargetColumns $Cols) -ForegroundColor Gray
    Write-Host (Format-FixedColumn -Text "   우클릭 누른 채 E / Q: 위 / 아래로 이동" -TargetColumns $Cols) -ForegroundColor Gray
}

# build/ leftovers (AGENTS.md rule `workflow`): scripts/clean_build.py lists finished worktrees, idle build folders and
# old captures with sizes. The header warns when they pile up; menu [5] shows the list. Nothing is deleted
# automatically: the person checks the list and removes what they want by hand.
# Python command line that runs clean_build.py ($null when no Python is installed).
function Get-CleanBuildCommand {
    foreach ($Name in @("py", "python")) {
        $Command = Get-Command $Name -ErrorAction SilentlyContinue
        if ($null -ne $Command) {
            [string[]]$Prefix = if ($Name -eq "py") { "-3" } else { @() }
            return @{ Exe = $Command.Source; Args = @($Prefix + @("-B", (Join-Path $PSScriptRoot "clean_build.py"))) }
        }
    }
    return $null
}

function Invoke-CleanBuildScript {
    param([string[]]$Arguments = @())
    $Command = Get-CleanBuildCommand
    if ($null -eq $Command) { return $null }
    $CommandArgs = $Command.Args
    return @(& $Command.Exe @CommandArgs @Arguments 2>$null)
}

# The --warn scan sums file sizes under build/ and can take a minute, so it runs in a hidden background process
# while the menu is already on screen; Receive-BuildCleanupWarning picks up its line on the menu's idle tick.
$Script:BuildCleanupWarning = ""
$Script:BuildCleanupProcess = $null
$Script:BuildCleanupOutput = ""
function Start-BuildCleanupWarning {
    if ($null -ne $Script:BuildCleanupProcess) { return }
    $Command = Get-CleanBuildCommand
    if ($null -eq $Command) { return }
    try {
        $Script:BuildCleanupOutput = [System.IO.Path]::GetTempFileName()
        $QuotedArgs = @($Command.Args + @("--warn") | ForEach-Object { if ($_ -match ' ') { "`"$_`"" } else { $_ } })
        $Script:BuildCleanupProcess = Start-Process -FilePath $Command.Exe -ArgumentList $QuotedArgs `
            -WorkingDirectory $RepoRoot -WindowStyle Hidden -RedirectStandardOutput $Script:BuildCleanupOutput -PassThru
    } catch {
        $Script:BuildCleanupProcess = $null
    }
}

function Receive-BuildCleanupWarning {
    if ($null -eq $Script:BuildCleanupProcess -or -not $Script:BuildCleanupProcess.HasExited) { return }
    $Script:BuildCleanupProcess = $null
    try {
        $Script:BuildCleanupWarning = ((Get-Content -Encoding UTF8 -Path $Script:BuildCleanupOutput -ErrorAction Stop) -join " ").Trim()
        Remove-Item -Path $Script:BuildCleanupOutput -ErrorAction SilentlyContinue
    } catch {}
}

function Invoke-BuildCleanupMenu {
    Clear-Host
    Write-Host "build 폴더를 살펴보는 중입니다. 1분쯤 걸릴 수 있습니다..." -ForegroundColor Cyan
    $Listing = Invoke-CleanBuildScript
    if ($null -eq $Listing) {
        Write-Host "Python을 찾지 못해 build 정리 목록을 만들 수 없습니다." -ForegroundColor Yellow
        Wait-ForContinue
        return
    }
    $Listing | ForEach-Object { Write-Host $_ }
    Write-Host "`n자동으로 지우지 않습니다. 목록을 확인한 뒤 필요 없는 것만 직접 지우세요." -ForegroundColor Yellow
    Start-BuildCleanupWarning
    Wait-ForContinue
}

function Get-MainMenuItems {
    $Desc2 = if ([string]::IsNullOrWhiteSpace($Script:LastSceneArg)) {
        "바뀐 C++/셰이더 코드만 빠르게 컴파일한 뒤 M5 휴머노이드 쇼케이스를 3D 창으로 엽니다."
    } else {
        ("바뀐 C++/셰이더 코드만 빠르게 컴파일한 뒤 마지막으로 연 씬({0})을 다시 엽니다." -f [System.IO.Path]::GetFileName($Script:LastSceneArg))
    }

    return @(
        @{ Id = "1"; Key = "1"; Label = "씬 열기"; Desc = "열 씬을 골라 3D 창으로 엽니다. 게임 규칙이 필요한 씬(예: 3인칭 샘플)은 해당 게임 실행 파일로 열립니다."; Color = "Green"; Enabled = $true },
        @{ Id = "2"; Key = "2"; Label = "빠른 빌드 후 재실행"; Desc = $Desc2; Color = "White"; Enabled = $true },
        @{ Id = "3"; Key = "3"; Label = "자동 테스트 실행"; Desc = "전체 또는 분야별(휴머노이드, 물리, AI 제어, 월드, 렌더링) 자동 테스트를 골라 실행합니다."; Color = "White"; Enabled = $true },
        @{ Id = "4"; Key = "4"; Label = "전체 빌드 / 코드 검사"; Desc = "디버그/창 없는 모드/릴리스 중 골라 전체 빌드와 검사를 수행합니다."; Color = "White"; Enabled = $true },
        @{ Id = "5"; Key = "5"; Label = "build 정리 목록"; Desc = "끝난 작업 폴더(워크트리), 오래 안 쓴 빌드 폴더, 오래된 캡처·영상을 크기와 함께 보여줍니다. 지우지는 않습니다."; Color = "White"; Enabled = $true },
        @{ Id = "Q"; Key = "6"; Label = "실행기 종료"; Desc = "열려 있는 3D 창을 닫고 종료합니다."; Color = "White"; Enabled = $true }
    )
}

if ($Action -like "game:*") {
    # -Action game:<project name>  (e.g. game:third_person_sample) opens a registered game / sample directly.
    $ProjectName = $Action.Substring(5)
    $Project = Get-GameProjects | Where-Object { $_.Name -eq $ProjectName } | Select-Object -First 1
    if ($null -eq $Project) {
        Write-Host ("알 수 없는 프로젝트 '{0}'. 등록된 프로젝트: {1}" -f $ProjectName, ((Get-GameProjects | ForEach-Object { $_.Name }) -join ", "))
        exit 2
    }
    Start-EngineWindow -SceneArg $Project.DefaultScene -Project $Project
    exit $(if (Test-EngineAlive) { 0 } else { 1 })
}

if (-not [string]::IsNullOrWhiteSpace($Action)) {
    switch ($Action.ToLowerInvariant()) {
        "sandbox" { Start-EngineWindow -SceneArg "sandbox"; exit $(if (Test-EngineAlive) { 0 } else { 1 }) }
        "build-run" { Start-EngineWindow -SceneArg "engine://scenes/m5_humanoid_showcase.scene.json" -RebuildFirst; exit $(if (Test-EngineAlive) { 0 } else { 1 }) }
        "capture" { Invoke-HeadlessCapturePreview; exit $LASTEXITCODE }
        "spawn" { Invoke-LiveIpcSpawnDemo; exit $LASTEXITCODE }
        "build-if-stale" {
            # run_plana.bat calls this before passing its arguments straight to plana.exe.
            if (-not (Ensure-EngineBuilt -Preset "windows-debug")) { exit 1 }
            exit 0
        }
        "test" {
            if (-not (Ensure-EngineBuilt -Preset "windows-debug")) { exit 1 }
            $TestsExe = Get-TestsExe -Preset "windows-debug"
            if (-not (Test-Path $TestsExe)) {
                & powershell -NoProfile -ExecutionPolicy Bypass -File $BuildScript -Preset windows-debug
                if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
            }
            Push-Location $RepoRoot
            try { & $TestsExe } finally { Pop-Location }
            exit $LASTEXITCODE
        }
        "smoke-scenes" {
            if (-not (Ensure-EngineBuilt -Preset "windows-debug")) { exit 1 }
            & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "smoke_scenes.ps1") -Preset windows-debug
            exit $LASTEXITCODE
        }
        default {
            Write-Host "지원되는 -Action 값: sandbox | build-run | build-if-stale | capture | spawn | test | smoke-scenes | game:<프로젝트 이름>"
            exit 2
        }
    }
}

if ($NonInteractive) {
    & $RenderMainHeader
    $SnapshotItems = Get-MainMenuItems
    foreach ($Item in $SnapshotItems) {
        $IsEn = Test-ItemEnabled $Item
        $RowColor = if ($IsEn) { "White" } else { "DarkGray" }
        Write-Host ("  [{0}] {1}" -f $Item.Key, $Item.Label) -ForegroundColor $RowColor
        Write-Host ("      - {0}" -f $Item.Desc) -ForegroundColor DarkGray
    }
    & $RenderSandboxControls 76
    exit 0
}

Initialize-LogSessionFiles
Start-BuildCleanupWarning

$CurrentSelectionIdx = 0

try {
    while ($true) {
        $Choice = Select-InteractiveMenu -AllowEscCancel $true -RenderHeader $RenderMainHeader -GetItems ${function:Get-MainMenuItems} -RenderFooter $RenderSandboxControls -DefaultIndex $CurrentSelectionIdx

        $LatestItems = Get-MainMenuItems
        for ($m = 0; $m -lt $LatestItems.Count; $m++) {
            if ($LatestItems[$m].Id -eq $Choice) {
                $CurrentSelectionIdx = $m
                break
            }
        }

        switch ($Choice) {
            "1" {
                Invoke-ScenePicker
                Clear-Host
            }
            "2" {
                Clear-Host
                if ([string]::IsNullOrWhiteSpace($Script:LastSceneArg)) {
                    Start-EngineWindow -SceneArg "engine://scenes/m5_humanoid_showcase.scene.json" -RebuildFirst
                } else {
                    Start-EngineWindow -SceneArg $Script:LastSceneArg -Project $Script:LastSceneProject -RebuildFirst
                }
                Clear-Host
            }
            "3" {
                Invoke-TestMenu
                Clear-Host
            }
            "4" {
                Invoke-FullBuildMenu
                Clear-Host
            }
            "5" {
                Invoke-BuildCleanupMenu
                Clear-Host
            }
            { $_ -eq "Q" -or $_ -eq "__CANCEL__" } {
                Clear-Host
                Stop-RunningEngine
                exit 0
            }
        }
    }
} finally {
    Stop-RunningEngine
}
