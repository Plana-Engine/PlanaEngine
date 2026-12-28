<#
.SYNOPSIS
    Single-window non-blocking interactive developer launcher for PlanaEngine (Windows).
    Supports Up/Down arrow keys + Enter, mouse, and instant number keys (Esc quits).
#>
param(
    [string]$Action = ""
)

$ErrorActionPreference = "Continue"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
try { $Host.UI.RawUI.WindowTitle = "PlanaEngine Launcher" } catch {}

$RepoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$BuildDir = Join-Path $RepoRoot "target\debug"
$PlanaExe = Join-Path $BuildDir "plana.exe"
$ContentDir = Join-Path $RepoRoot "engine/content"
$LogDir = Join-Path $RepoRoot "scratch\logs"
$KeptEngineLogs = 20
$EngineOutLog = ""
$EngineErrLog = ""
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
    private static extern bool SetForegroundWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    private static extern bool IsIconic(IntPtr hWnd);

    [DllImport("user32.dll")]
    private static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);

    public static bool BringToFront(IntPtr hWnd) {
        const int SW_RESTORE = 9;
        if (IsIconic(hWnd)) {
            ShowWindow(hWnd, SW_RESTORE);
        }
        return SetForegroundWindow(hWnd);
    }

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
$Script:EngineFailure = ""
$Script:LastSceneArg = ""
$Script:LastSceneProject = $null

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
                Name         = [string]$Json.Name
                DisplayName  = [string]$Json.DisplayName
                Description  = [string]$Json.Description
                DefaultScene = [string]$Json.DefaultScene
                ContentDir   = (Join-Path $Dir.FullName "engine/content")
            }
        }
    }
    return $Projects
}

function Find-ProjectByName {
    param([string]$Name)
    if ([string]::IsNullOrWhiteSpace($Name)) { return $null }
    foreach ($Project in (Get-GameProjects)) {
        if ($Project.Name -eq $Name) { return $Project }
    }
    return $null
}

function Get-SceneRequiredGameModule {
    param([string]$ScenePath)
    try {
        $Json = Get-Content -Raw -Encoding UTF8 -Path $ScenePath | ConvertFrom-Json
        if ($null -ne $Json.RequiredGameModule) { return [string]$Json.RequiredGameModule }
    } catch {}
    return ""
}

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

# Every run keeps its own log, so the run that went wrong can still be read after the next start.
function Initialize-LogSessionFiles {
    New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
    $RunName = "engine_{0}_{1}" -f (Get-Date -Format "yyyyMMdd_HHmmss"), $PID
    $Script:EngineOutLog = Join-Path $LogDir "$RunName.log"
    $Script:EngineErrLog = Join-Path $LogDir "${RunName}_err.log"
    Get-ChildItem -File -Path $LogDir -Filter "engine_*.log" -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending | Select-Object -Skip ($KeptEngineLogs * 2) |
        Remove-Item -ErrorAction SilentlyContinue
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
    Receive-LeftoversWarning
    $Parts = @("$AliveFlag`:$($Script:EnginePort)`:$($Script:EngineSceneRaw)`:$($Script:LeftoversWarning)`:$($Script:EngineFailure)")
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
    if (-not [string]::IsNullOrWhiteSpace($Action)) { return }
    if (Test-InteractiveConsole) {
        Write-Host "`n메뉴로 돌아가려면 아무 키(Enter/Esc/Space)나 누르세요..." -ForegroundColor DarkGray
        $null = [Console]::ReadKey($true)
    } else {
        $null = Read-Host "`n메뉴로 돌아가려면 Enter를 누르세요"
    }
}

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

                if ($null -ne $RenderFooter) {
                    & $RenderFooter $BarCols
                }
                $NeedRedraw = $false
            }

            $Ev = [PlanaConsoleTui]::ReadNextEvent()
            switch ($Ev.Kind) {
                0 {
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
                    $RowIdx = $Ev.MouseY - $MenuStartRow
                    if ($RowIdx -ge 0 -and $RowIdx -lt $Items.Count -and $Ev.MouseX -ge 0 -and $Ev.MouseX -lt $BarCols) {
                        if ($Selected -ne $RowIdx) {
                            $Selected = $RowIdx
                            $NeedRedraw = $true
                        }
                    }
                }
                3 {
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

# Runs cargo, whose output goes to this console, and tells whether it succeeded.
function Invoke-Cargo {
    param([string[]]$Arguments)
    Push-Location $RepoRoot
    try { & cargo @Arguments | Out-Host } finally { Pop-Location }
    return $LASTEXITCODE -eq 0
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
    param($Project = $null)
    return @(Get-Process -Name "plana" -ErrorAction SilentlyContinue | Where-Object {
        $_.Path -like "$PlanaExe*" -and $_.MainWindowHandle -ne [IntPtr]::Zero
    } | Where-Object {
        $CommandLine = (Get-CimInstance Win32_Process -Filter "ProcessId = $($_.Id)" -ErrorAction SilentlyContinue).CommandLine
        $Game = if ($CommandLine -match '--game[\s=]+"?([^"\s]+)') { $Matches[1] } else { "" }
        $Game -eq [string]$Project.Name -and -not (Test-FileWindowCommandLine $CommandLine)
    })
}

# Whether a window runs code from before the last build.
function Test-WindowOutdated {
    param([System.Diagnostics.Process]$Proc, $Project = $null)
    $Files = @($PlanaExe, (Join-Path $BuildDir "plana_dylib.dll")) +
        @(if ($null -ne $Project) { Join-Path $BuildDir "$($Project.Name).dll" })
    return [bool](Get-Item -LiteralPath $Files | Where-Object { $_.LastWriteTime -gt $Proc.StartTime })
}

# A failed build leaves the programs of the last one, which the person may open instead when no window shows them yet.
function Confirm-PreviousBuild {
    param($Project = $null)
    if (-not (Test-Path $PlanaExe) -or -not (Test-InteractiveConsole) -or @(Get-SceneEditors -Project $Project).Count -gt 0) { return $false }
    Write-Host "지난번에 빌드한 실행 파일로 열까요? 바뀐 코드는 들어 있지 않습니다. [Y: 열기 / 다른 키: 그만두기]" -ForegroundColor Yellow
    return [Console]::ReadKey($true).Key -eq [ConsoleKey]::Y
}

# cargo finds out what changed and builds only that.
function Invoke-Build {
    param($Project = $null)
    Write-Host "`n[빌드] 바뀐 코드를 빌드합니다..." -ForegroundColor Yellow
    Unlock-BuiltFiles
    if (Invoke-Cargo @("build")) { return $true }
    Write-Host "[오류] 빌드에 실패했습니다. 열려 있던 창은 그대로 있습니다." -ForegroundColor Red
    return Confirm-PreviousBuild -Project $Project
}

# One key works one line of a menu: 1 to 9, then A to Z; the lines after those are for the arrows and the mouse.
function Get-MenuLineKey {
    param([int]$Number)
    if ($Number -le 9) { return "$Number" }
    if ($Number -le 35) { return [string][char]([int][char]"A" + $Number - 10) }
    return ""
}

function Start-EngineWindow {
    param(
        [string]$SceneArg = "engine://scenes/default_sandbox.scene.json",
        $Project = $null
    )

    if (-not (Invoke-Build -Project $Project)) {
        Wait-ForContinue
        return
    }
    # The new window takes the place of this launcher's one and of those that run the code from before the build.
    $Outdated = @(Get-SceneEditors -Project $Project | Where-Object { Test-WindowOutdated -Proc $_ -Project $Project })
    if (Test-EngineAlive) { $Outdated += @($Script:EngineProcess | Where-Object { $Outdated.Id -notcontains $_.Id }) }
    foreach ($Proc in $Outdated) {
        if (-not (Close-EngineWindow -Proc $Proc)) {
            Write-Host "열려 있던 창을 그대로 두고, 새 창은 열지 않았습니다." -ForegroundColor Yellow
            Wait-ForContinue
            return
        }
    }

    New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
    $PortToUse = Find-FreeLoopbackPort -PreferredPort 19777

    $SceneLabel = [System.IO.Path]::GetFileName($SceneArg)
    if ($null -ne $Project) {
        $SceneLabel = "{0} / {1}" -f $Project.DisplayName, $SceneLabel
    }

    Initialize-LogSessionFiles
    $Script:EngineFailure = ""

    $ArgList = @(
        "--editor",
        "--scene", $SceneArg,
        "--content-root", $ContentDir,
        "--agent-port", "$PortToUse",
        "--maximized"
    )
    if ($null -ne $Project) { $ArgList += @("--game", $Project.Name) }

    # A hidden console of its own: the window outlives this launcher and the console it runs in.
    $Proc = Start-Process -FilePath $PlanaExe `
        -ArgumentList (ConvertTo-QuotedArguments $ArgList) `
        -WorkingDirectory $RepoRoot `
        -RedirectStandardOutput $EngineOutLog `
        -RedirectStandardError $EngineErrLog `
        -WindowStyle Hidden -PassThru
    # Without this, Windows PowerShell 5.1 leaves ExitCode empty after the process ends.
    $null = $Proc.Handle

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
    $Script:LastSceneArg = $SceneArg
    $Script:LastSceneProject = $Project
}

function Invoke-ScenePicker {
    $ScenesDir = Join-Path $ContentDir "scenes"
    $LocalScenesDir = Join-Path $ContentDir "local\scenes"
    $SceneFiles = @()
    if (Test-Path $ScenesDir) {
        $SceneFiles += @(Get-ChildItem -File -Recurse -Path $ScenesDir -Filter "*.scene.json" | Sort-Object FullName)
    }
    if (Test-Path $LocalScenesDir) {
        $SceneFiles += @(Get-ChildItem -File -Recurse -Path $LocalScenesDir -Filter "*.scene.json" | Sort-Object FullName)
    }

    $SubItems = @()
    $SceneProjects = @{}
    $SceneArgById = @{}
    $Idx = 1
    foreach ($File in $SceneFiles) {
        $SceneId = "engine://" + $File.FullName.Substring($ContentDir.Length + 1).Replace("\", "/")
        $IsLocal = $File.FullName.StartsWith($LocalScenesDir + "\", [System.StringComparison]::OrdinalIgnoreCase)
        if ($IsLocal) {
            $RelPath = $File.FullName.Substring($LocalScenesDir.Length + 1).Replace("\", "/")
            $Label = ("{0}  (로컬)" -f ($RelPath -replace "\.scene\.json$", ""))
        } else {
            $RelPath = $File.FullName.Substring($ScenesDir.Length + 1).Replace("\", "/")
            $Label = ($RelPath -replace "\.scene\.json$", "")
        }
        $SceneArgById[$SceneId] = $SceneId
        $Required = Get-SceneRequiredGameModule -ScenePath $File.FullName
        if (-not [string]::IsNullOrWhiteSpace($Required)) {
            $Owner = Find-ProjectByName -Name $Required
            if ($null -ne $Owner) {
                $SceneProjects[$SceneId] = $Owner
                $Label = ("{0}  ({1})" -f $Label, $Owner.DisplayName)
            } else {
                $Label = ("{0}  (게임 모듈 '{1}' 없음)" -f $Label, $Required)
            }
        }
        $SubItems += @{
            Id = $SceneId
            Key = Get-MenuLineKey -Number $Idx
            Label = $Label
            Color = "White"
            Enabled = $true
        }
        $Idx++
    }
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
                Key = Get-MenuLineKey -Number $Idx
                Label = ("{0}  ({1})" -f ($RelPath -replace "\.scene\.json$", ""), $Project.DisplayName)
                Color = "White"
                Enabled = $true
            }
            $Idx++
        }
    }
    $SubItems += @{ Id = "__CANCEL__"; Key = "0"; Label = "뒤로 가기"; Color = "White"; Enabled = $true }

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

function Invoke-AllTests {
    Clear-Host
    Unlock-BuiltFiles
    $null = Invoke-Cargo @("test", "--workspace")
    Wait-ForContinue
}

$RenderMainHeader = {
    $Alive = Test-EngineAlive

    Write-Host "============================================================================" -ForegroundColor DarkCyan
    Write-Host "   PlanaEngine 실행기" -ForegroundColor White
    Write-Host "============================================================================" -ForegroundColor DarkCyan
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
    if (-not [string]::IsNullOrWhiteSpace($Script:LeftoversWarning)) {
        Write-Host ("  폴더 정리  : {0} [4] 정리할 폴더 목록에서 확인하세요." -f $Script:LeftoversWarning) -ForegroundColor Yellow
    }
    Write-Host "----------------------------------------------------------------------------" -ForegroundColor DarkCyan
}

$RenderSandboxControls = {
    param([int]$Cols = 76)
    Write-Host ("-" * $Cols) -ForegroundColor DarkCyan
    Write-Host (Format-FixedColumn -Text "  [3D 창 기본 조작]" -TargetColumns $Cols) -ForegroundColor Cyan
    Write-Host (Format-FixedColumn -Text "   우클릭 드래그: 시점 회전 | W/A/S/D: 이동 | Shift: 빠르게 이동" -TargetColumns $Cols) -ForegroundColor Gray
    Write-Host (Format-FixedColumn -Text "   우클릭 누른 채 E / Q: 위 / 아래로 이동" -TargetColumns $Cols) -ForegroundColor Gray
}

function Get-LeftoversCommand {
    foreach ($Name in @("py", "python")) {
        $Command = Get-Command $Name -ErrorAction SilentlyContinue
        if ($null -ne $Command) {
            [string[]]$Prefix = if ($Name -eq "py") { "-3" } else { @() }
            return @{ Exe = $Command.Source; Args = @($Prefix + @("-B", (Join-Path $PSScriptRoot "clean_leftovers.py"))) }
        }
    }
    return $null
}

function Invoke-LeftoversScript {
    param([string[]]$Arguments = @())
    $Command = Get-LeftoversCommand
    if ($null -eq $Command) { return $null }
    $CommandArgs = $Command.Args
    return @(& $Command.Exe @CommandArgs @Arguments 2>$null)
}

$Script:LeftoversWarning = ""
$Script:LeftoversProcess = $null
$Script:LeftoversOutput = ""
function Start-LeftoversWarning {
    if ($null -ne $Script:LeftoversProcess) { return }
    $Command = Get-LeftoversCommand
    if ($null -eq $Command) { return }
    try {
        $Script:LeftoversOutput = [System.IO.Path]::GetTempFileName()
        $QuotedArgs = ConvertTo-QuotedArguments ($Command.Args + @("--warn"))
        $Script:LeftoversProcess = Start-Process -FilePath $Command.Exe -ArgumentList $QuotedArgs `
            -WorkingDirectory $RepoRoot -WindowStyle Hidden -RedirectStandardOutput $Script:LeftoversOutput -PassThru
    } catch {
        $Script:LeftoversProcess = $null
    }
}

function Receive-LeftoversWarning {
    if ($null -eq $Script:LeftoversProcess -or -not $Script:LeftoversProcess.HasExited) { return }
    $Script:LeftoversProcess = $null
    try {
        $Script:LeftoversWarning = ((Get-Content -Encoding UTF8 -Path $Script:LeftoversOutput -ErrorAction Stop) -join " ").Trim()
        Remove-Item -Path $Script:LeftoversOutput -ErrorAction SilentlyContinue
    } catch {}
}

function Invoke-LeftoversMenu {
    Clear-Host
    Write-Host "남은 worktree와 scratch 폴더를 살펴보는 중입니다. 1분쯤 걸릴 수 있습니다..." -ForegroundColor Cyan
    $Listing = Invoke-LeftoversScript
    if ($null -eq $Listing) {
        Write-Host "Python을 찾지 못해 정리 목록을 만들 수 없습니다." -ForegroundColor Yellow
        Wait-ForContinue
        return
    }
    $Listing | ForEach-Object { Write-Host $_ }
    Write-Host "`n위 목록은 자동으로 지우지 않습니다. 확인한 뒤 필요 없는 것만 직접 지우세요." -ForegroundColor Yellow
    Write-Host "`n빈 폴더 지우기 (.git과 target 등 git이 무시하는 폴더는 건드리지 않음):" -ForegroundColor Cyan
    Invoke-LeftoversScript -Arguments @("--remove-empty-dirs") | ForEach-Object { Write-Host $_ }
    Start-LeftoversWarning
    Wait-ForContinue
}

function Get-MainMenuItems {
    return @(
        @{ Id = "1"; Key = "1"; Label = "씬 열기"; Color = "Green"; Enabled = $true },
        @{ Id = "2"; Key = "2"; Label = "빌드 후 재실행"; Color = "White"; Enabled = $true },
        @{ Id = "3"; Key = "3"; Label = "전체 테스트 실행"; Color = "White"; Enabled = $true },
        @{ Id = "4"; Key = "4"; Label = "정리할 폴더 목록"; Color = "White"; Enabled = $true },
        @{ Id = "Q"; Key = "5"; Label = "실행기 종료 (열린 에디터는 그대로 둠)"; Color = "White"; Enabled = $true }
    )
}

# Two launchers must not build into one folder or open one scene twice. Windows frees it when this launcher ends.
function Wait-ForOtherLauncher {
    $Script:LauncherLock = New-Object System.Threading.Mutex($false, ("PlanaLauncher_" + ($RepoRoot -replace '[\\/:]', '_').ToLowerInvariant()))
    try {
        if ($Script:LauncherLock.WaitOne(0)) { return }
        Write-Host "다른 실행기가 빌드하거나 에디터를 여는 중입니다. 끝나기를 기다립니다..." -ForegroundColor Yellow
        $null = $Script:LauncherLock.WaitOne()
    } catch [System.Threading.AbandonedMutexException] {
        # The other launcher was closed halfway; the lock is this one's now.
    }
}

function Exit-WhenEditorIsOpen {
    param($Project = $null)
    $Running = @(Get-SceneEditors -Project $Project)
    if ($Running.Count -gt 0 -and (Invoke-Build -Project $Project) -and -not (Test-WindowOutdated -Proc $Running[0] -Project $Project)) {
        $null = [PlanaConsoleTui]::BringToFront($Running[0].MainWindowHandle)
        Write-Host "에디터가 이미 열려 있어 그 창을 앞으로 가져왔습니다." -ForegroundColor Green
        exit 0
    }
}

if ($Action -eq "editor") {
    # run_plana.bat with no arguments: build what changed, then open the Editor and close this window.
    Wait-ForOtherLauncher
    Exit-WhenEditorIsOpen
    Start-EngineWindow
    exit $(if (Test-EngineAlive) { 0 } else { 1 })
}

if ($Action -like "game:*") {
    $ProjectName = $Action.Substring(5)
    $Project = Get-GameProjects | Where-Object { $_.Name -eq $ProjectName } | Select-Object -First 1
    if ($null -eq $Project) {
        Write-Host ("알 수 없는 프로젝트 '{0}'. 등록된 프로젝트: {1}" -f $ProjectName, ((Get-GameProjects | ForEach-Object { $_.Name }) -join ", "))
        exit 2
    }
    Wait-ForOtherLauncher
    Exit-WhenEditorIsOpen -Project $Project
    Start-EngineWindow -SceneArg $Project.DefaultScene -Project $Project
    exit $(if (Test-EngineAlive) { 0 } else { 1 })
}

if (-not [string]::IsNullOrWhiteSpace($Action)) {
    Write-Host "지원되는 -Action 값: editor, game:<프로젝트 이름>"
    exit 2
}

Initialize-LogSessionFiles
Start-LeftoversWarning

$CurrentSelectionIdx = 0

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
                Start-EngineWindow -SceneArg "engine://scenes/default_sandbox.scene.json"
            } else {
                Start-EngineWindow -SceneArg $Script:LastSceneArg -Project $Script:LastSceneProject
            }
            Clear-Host
        }
        "3" {
            Invoke-AllTests
            Clear-Host
        }
        "4" {
            Invoke-LeftoversMenu
            Clear-Host
        }
        { $_ -eq "Q" -or $_ -eq "__CANCEL__" } {
            Clear-Host
            exit 0
        }
    }
}
