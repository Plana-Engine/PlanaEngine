<#
.SYNOPSIS
    Records a scene playing in real time in a window, with the system audio, to an mp4, and reports whether
    dropped frames came from the recorder or from the engine.

.DESCRIPTION
    Launches plana.exe in window mode, waits until the scene (and its timeline, if any) is loaded, holds the
    timeline at time 0, starts recording, then plays the timeline. Video: ffmpeg gdigrab of the window's client
    area on screen (grabbing a Vulkan swapchain window by title often captures black). Audio: the default playback
    device through WASAPI loopback (a small C# helper; ffmpeg on Windows has no WASAPI input). Both streams are
    aligned by wall clock and cut where the timeline started, so the clip starts at timeline time 0 and shows the
    real audio/video sync a player sees.

    Capture runs at the display's exact refresh rate (DWM, e.g. 60000/1001) unless -Fps is given, so the recorder
    neither drops nor duplicates frames just because the display is 59.94 Hz.

    While recording, the engine is sampled over the agent IPC with `perf_inspect {"gpu": false}` (no GPU wait, so
    sampling does not stall the frames it measures). Engine hitches are counted as missed refreshes: per sample,
    the engine's own elapsed wall time times the refresh rate, minus the frames it presented. (CPU frame times
    alone cannot tell: with FIFO vsync the frame loop blocks in bursts, ~3 refreshes every third frame, while the
    display still gets a new image every refresh.) Audio output underruns come from the same snapshots. The result
    JSON next to the mp4 puts those beside ffmpeg's dropped/duplicated frames and gives a verdict:
      clean     no recorder drops, no missed refreshes, no audio underruns
      recorder  only the recorder dropped or duplicated frames; the engine kept pace
      engine    the engine missed refreshes or underran audio (times listed in engine.hitch_events)

    Audio and video are cut at the same wall-clock instant (the play request), so the clip keeps the real
    audio/video offset a player sees (on the reference PC video leads audio by about 40 ms; the timeline sits about
    0.1 s into the clip).

    Windows only. Needs an unlocked desktop with the window unobscured, ffmpeg (on PATH, ShareX's copy, or
    -Ffmpeg), and the engine playing on the default playback device. Close other apps that make sound first.
    For frame-exact, repeatable images use the offline render path (--render --capture) instead.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts/record_realtime.ps1
    powershell -ExecutionPolicy Bypass -File scripts/record_realtime.ps1 -Scene lookdev_day -Seconds 15
#>
param(
    # Scene name under engine://scenes/, or a VFS path / .scene.json path (relative paths start at the repository).
    [string]$Scene = "tests/scenes/stage_timeline.scene.json",
    # Recorded length after the timeline starts. 0 = timeline duration + 0.5 s (20 s for scenes without one).
    [double]$Seconds = 0,
    [int]$Width = 1280,
    [int]$Height = 720,
    # Capture/output frame rate. 0 = the display's refresh rate.
    [double]$Fps = 0,
    [string]$Preset = "windows-release",
    # Default: scratch/video/<scene name>_realtime.mp4 (the result JSON goes next to it).
    [string]$Out = "",
    # Default: ffmpeg on PATH, then the copy ShareX installs.
    [string]$Ffmpeg = "",
    # Seconds recorded before the timeline starts (cut from the output; covers recorder start-up).
    [double]$LeadIn = 1.0,
    # Engine sampling interval while recording.
    [int]$SampleMs = 250,
    [int]$AgentPort = 19787,
    # Keep scratch/video/realtime_tmp (raw capture, raw audio, ffmpeg log) for debugging.
    [switch]$KeepTemp
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
Push-Location $RepoRoot
$Plana = $null
$FfmpegProc = $null
$Agent = $null
$Work = Join-Path $RepoRoot "scratch\video\realtime_tmp"

function Write-Step([string]$Text) { Write-Host "[record_realtime] $Text" -ForegroundColor Cyan }

# ---- Agent IPC client (newline-delimited JSON-RPC over loopback TCP, agent.auth first) ----------------------------
function Connect-Agent([int]$Port, [System.Diagnostics.Process]$Process, [double]$TimeoutSeconds) {
    $TokenDir = $env:PLANA_AGENT_TOKEN_DIR
    if (-not $TokenDir) { $TokenDir = Join-Path $env:LOCALAPPDATA "PlanaEngine\agent" }
    $TokenFile = Join-Path $TokenDir "$Port.token"
    $Deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    while ([DateTime]::UtcNow -lt $Deadline) {
        if ($Process.HasExited) { throw "plana.exe exited with code $($Process.ExitCode) during start-up" }
        if (Test-Path $TokenFile) {
            try {
                $Client = New-Object System.Net.Sockets.TcpClient
                $Client.Connect("127.0.0.1", $Port)
                $Stream = $Client.GetStream()
                $Utf8 = New-Object System.Text.UTF8Encoding($false)
                $Writer = New-Object System.IO.StreamWriter($Stream, $Utf8)
                $Writer.NewLine = "`n"
                $Writer.AutoFlush = $true
                $Reader = New-Object System.IO.StreamReader($Stream, $Utf8)
                $Conn = @{ Client = $Client; Writer = $Writer; Reader = $Reader; NextId = 1 }
                $Token = (Get-Content -Raw $TokenFile).Trim()
                $null = Invoke-Agent $Conn "agent.auth" @{ token = $Token }
                return $Conn
            } catch {
                if ($Client) { $Client.Close() }
            }
        }
        Start-Sleep -Milliseconds 250
    }
    throw "Could not connect to the engine's agent port $Port within $TimeoutSeconds s"
}

function Invoke-Agent($Conn, [string]$Method, $Params) {
    $Id = $Conn.NextId
    $Conn.NextId = $Id + 1
    $Request = @{ jsonrpc = "2.0"; id = $Id; method = $Method; params = $Params } | ConvertTo-Json -Compress -Depth 10
    $Conn.Writer.WriteLine($Request)
    $Line = $Conn.Reader.ReadLine()
    if ($null -eq $Line) { throw "Agent connection closed during '$Method'" }
    $Response = $Line | ConvertFrom-Json
    if ($Response.error) { throw "Agent '$Method' failed: $($Response.error.message)" }
    return $Response.result
}

function Get-Perf($Conn) {
    $Perf = Invoke-Agent $Conn "perf_inspect" @{ gpu = $false; reset_peaks = $true }
    return [pscustomobject]@{
        T = $script:Clock.Elapsed.TotalSeconds
        Frames = [double]$Perf.frames_executed
        TotalMs = [double]$Perf.frame_wall_time_ms.total_ms
        LongFrames = [double]$Perf.frame_wall_time_ms.long_frames
        MaxMs = [double]$Perf.frame_wall_time_ms.max_ms
        Underruns = [double]$Perf.audio_output.underrun_frames
        DeviceOpen = [bool]$Perf.audio_output.device_open
        PendingAssets = [int]$Perf.assets.pending_async_jobs
        ThresholdMs = [double]$Perf.frame_wall_time_ms.long_frame_threshold_ms
    }
}

# ---- ffmpeg log parsing --------------------------------------------------------------------------------------------
function Get-FfmpegProgress([string]$LogPath) {
    if (-not (Test-Path $LogPath)) { return @() }
    $Text = ""
    try {
        $Fs = [System.IO.File]::Open($LogPath, 'Open', 'Read', 'ReadWrite')
        $Sr = New-Object System.IO.StreamReader($Fs)
        $Text = $Sr.ReadToEnd()
        $Sr.Close()
    } catch { return @() }
    # ffmpeg prints dup=/drop= on a progress line only once they are non-zero.
    $Lines = @()
    foreach ($Line in ($Text -split "[`r`n]+")) {
        if ($Line -notmatch '^frame=\s*(\d+)') { continue }
        $Frame = [int]$Matches[1]
        $Dup = 0
        $Drop = 0
        if ($Line -match 'dup=\s*(\d+)') { $Dup = [int]$Matches[1] }
        if ($Line -match 'drop=\s*(\d+)') { $Drop = [int]$Matches[1] }
        $Lines += [pscustomobject]@{ Frame = $Frame; Dup = $Dup; Drop = $Drop }
    }
    return $Lines
}

try {
    $Exe = Join-Path $RepoRoot "build\$Preset\bin\plana.exe"
    if (-not (Test-Path $Exe)) {
        Write-Step "$Exe is missing; building $Preset..."
        & powershell -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "build.ps1") -Preset $Preset -SkipTests
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $Exe)) { throw "Build failed: $Preset" }
    }

    if (-not $Ffmpeg) {
        $OnPath = Get-Command ffmpeg -ErrorAction SilentlyContinue
        if ($OnPath) { $Ffmpeg = $OnPath.Source }
        elseif (Test-Path "C:\Program Files\ShareX\ffmpeg.exe") { $Ffmpeg = "C:\Program Files\ShareX\ffmpeg.exe" }
        else { throw "ffmpeg not found. Pass -Ffmpeg <path> (ShareX installs one under C:\Program Files\ShareX)." }
    }

    if ($Scene -notmatch '://' -and $Scene -notmatch '\.json$') { $Scene = "engine://scenes/$Scene.scene.json" }
    if ($Scene -notmatch '://' -and -not [IO.Path]::IsPathRooted($Scene)) { $Scene = [IO.Path]::GetFullPath((Join-Path $RepoRoot $Scene)) }
    $SceneName = [IO.Path]::GetFileName($Scene) -replace '\.scene\.json$', '' -replace '\.json$', ''
    if (-not $Out) { $Out = "scratch\video\${SceneName}_realtime.mp4" }
    $Out = [IO.Path]::GetFullPath((Join-Path $RepoRoot $Out))
    $ResultPath = [IO.Path]::ChangeExtension($Out, ".json")
    New-Item -ItemType Directory -Force (Split-Path -Parent $Out) | Out-Null
    if (Test-Path $Work) { Remove-Item -Recurse -Force $Work }
    New-Item -ItemType Directory -Force $Work | Out-Null
    $GrabFile = Join-Path $Work "grab.mkv"
    $AudioFile = Join-Path $Work "audio.raw"
    $GrabLog = Join-Path $Work "grab.log"

    Add-Type -TypeDefinition @'
using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;

public static class RealtimeRecorder {
    [StructLayout(LayoutKind.Sequential)] public struct Rect { public int L, T, R, B; }
    [StructLayout(LayoutKind.Sequential)] public struct Point { public int X, Y; }
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out Rect r);
    [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref Point p);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int cx, uint flags);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();

    // DWM_TIMING_INFO is declared with 1-byte packing (292 bytes); only cbSize and rateRefresh are read here.
    [DllImport("dwmapi.dll")] static extern int DwmGetCompositionTimingInfo(IntPtr hwnd, byte[] info);
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct DevMode {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string DeviceName;
        public short SpecVersion, DriverVersion, Size, DriverExtra; public int Fields;
        public int PositionX, PositionY, DisplayOrientation, DisplayFixedOutput;
        public short Color, Duplex, YResolution, TTOption, Collate;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string FormName;
        public short LogPixels; public int BitsPerPel, PelsWidth, PelsHeight, DisplayFlags, DisplayFrequency;
        public int IcmMethod, IcmIntent, MediaType, DitherType, Reserved1, Reserved2, PanningWidth, PanningHeight;
    }
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool EnumDisplaySettings(string device, int mode, ref DevMode dm);

    // Exact refresh rate as "<numerator> <denominator>" (e.g. "60000 1001"). Falls back to the mode's integer rate,
    // read the NTSC way Windows reports it (59 -> 60000/1001).
    public static string GetRefreshRate() {
        var info = new byte[292];
        BitConverter.GetBytes(292).CopyTo(info, 0);
        if (DwmGetCompositionTimingInfo(IntPtr.Zero, info) >= 0) {
            uint num = BitConverter.ToUInt32(info, 4), den = BitConverter.ToUInt32(info, 8);
            if (num > 0 && den > 0) return num + " " + den;
        }
        var dm = new DevMode(); dm.Size = (short)Marshal.SizeOf(typeof(DevMode));
        if (EnumDisplaySettings(null, -1 /* ENUM_CURRENT_SETTINGS */, ref dm) && dm.DisplayFrequency > 1) {
            int hz = dm.DisplayFrequency;
            if (hz == 23 || hz == 29 || hz == 59 || hz == 119) return ((hz + 1) * 1000) + " 1001";
            return hz + " 1";
        }
        return "60 1";
    }

    [ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] class MMDeviceEnumeratorCo {}
    [ComImport, Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IMMDeviceEnumerator {
        int EnumAudioEndpoints(int dataFlow, int mask, out IntPtr devices);
        int GetDefaultAudioEndpoint(int dataFlow, int role, out IMMDevice device);
    }
    [ComImport, Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IMMDevice {
        int Activate(ref Guid iid, int clsCtx, IntPtr p, [MarshalAs(UnmanagedType.IUnknown)] out object iface);
    }
    [ComImport, Guid("1CB9AD4C-DBFA-4c32-B178-C2F568A703B2"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IAudioClient {
        int Initialize(int shareMode, int flags, long bufferDuration, long periodicity, IntPtr format, IntPtr session);
        int GetBufferSize(out uint frames);
        int GetStreamLatency(out long latency);
        int GetCurrentPadding(out uint padding);
        int IsFormatSupported(int shareMode, IntPtr format, out IntPtr closest);
        int GetMixFormat(out IntPtr format);
        int GetDevicePeriod(out long def, out long min);
        int Start();
        int Stop();
        int Reset();
        int SetEventHandle(IntPtr h);
        int GetService(ref Guid iid, [MarshalAs(UnmanagedType.IUnknown)] out object service);
    }
    [ComImport, Guid("C8ADBD64-E71E-48a0-A4DE-185C395CD317"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IAudioCaptureClient {
        int GetBuffer(out IntPtr data, out uint frames, out uint flags, out ulong devPos, out ulong qpc);
        int ReleaseBuffer(uint frames);
        int GetNextPacketSize(out uint frames);
    }

    static Thread LoopbackThread; static string LoopbackResult; static Exception LoopbackError;
    static volatile bool StopRequested;
    // Stopwatch.GetTimestamp() when the capture client started (0 until then): sample 0 of the file.
    public static long StartTimestamp;

    public static void StartLoopback(string path) {
        StopRequested = false; StartTimestamp = 0; LoopbackError = null; LoopbackResult = null;
        LoopbackThread = new Thread(() => {
            try { LoopbackResult = RecordLoopback(path); } catch (Exception e) { LoopbackError = e; }
        });
        LoopbackThread.SetApartmentState(ApartmentState.MTA);
        LoopbackThread.Start();
    }
    public static string StopLoopback() {
        StopRequested = true;
        LoopbackThread.Join();
        if (LoopbackError != null) throw LoopbackError;
        return LoopbackResult;
    }

    // Records the default playback device's shared-mode mix (32-bit float) into raw interleaved samples until
    // StopLoopback. WASAPI loopback delivers no packets while nothing plays, so those gaps are zero-filled by wall
    // clock to keep the file real-time. Returns "<rate> <channels>".
    static string RecordLoopback(string path) {
        var en = (IMMDeviceEnumerator)new MMDeviceEnumeratorCo();
        IMMDevice dev; Check(en.GetDefaultAudioEndpoint(0, 0, out dev));
        Guid iidClient = typeof(IAudioClient).GUID; object o;
        Check(dev.Activate(ref iidClient, 23, IntPtr.Zero, out o));
        var client = (IAudioClient)o;
        IntPtr fmt; Check(client.GetMixFormat(out fmt));
        int ch = Marshal.ReadInt16(fmt, 2), rate = Marshal.ReadInt32(fmt, 4);
        int blockAlign = Marshal.ReadInt16(fmt, 12), bits = Marshal.ReadInt16(fmt, 14);
        if (bits != 32) throw new InvalidOperationException("Unsupported mix format: " + bits + "-bit");
        Check(client.Initialize(0, 0x00020000 /* AUDCLNT_STREAMFLAGS_LOOPBACK */, 10000000, 0, fmt, IntPtr.Zero));
        Guid iidCap = typeof(IAudioCaptureClient).GUID;
        Check(client.GetService(ref iidCap, out o));
        var cap = (IAudioCaptureClient)o;
        using (var fs = new FileStream(path, FileMode.Create)) {
            Check(client.Start());
            var sw = Stopwatch.StartNew();
            StartTimestamp = Stopwatch.GetTimestamp();
            long written = 0; byte[] buf = new byte[0];
            while (!StopRequested) {
                Thread.Sleep(5);
                uint packet; Check(cap.GetNextPacketSize(out packet));
                bool got = false;
                while (packet > 0) {
                    IntPtr data; uint frames, flags; ulong a, b;
                    Check(cap.GetBuffer(out data, out frames, out flags, out a, out b));
                    int bytes = (int)frames * blockAlign;
                    if (buf.Length < bytes) buf = new byte[bytes];
                    if ((flags & 2) != 0) Array.Clear(buf, 0, bytes); else Marshal.Copy(data, buf, 0, bytes);
                    fs.Write(buf, 0, bytes); written += frames; got = true;
                    Check(cap.ReleaseBuffer(frames));
                    Check(cap.GetNextPacketSize(out packet));
                }
                if (!got) {
                    long expected = (long)(sw.Elapsed.TotalSeconds * rate) - rate / 10;
                    if (expected > written) {
                        int bytes = (int)(expected - written) * blockAlign;
                        fs.Write(new byte[bytes], 0, bytes); written = expected;
                    }
                }
            }
            client.Stop();
        }
        Marshal.FreeCoTaskMem(fmt);
        return rate + " " + ch;
    }
    static void Check(int hr) { if (hr < 0) Marshal.ThrowExceptionForHR(hr); }
}
'@
    [void][RealtimeRecorder]::SetProcessDPIAware()
    $null = [RealtimeRecorder]::GetRefreshRate() -match '(\d+) (\d+)'
    $RefreshNum = [long]$Matches[1]
    $RefreshDen = [long]$Matches[2]
    $RefreshHz = $RefreshNum / [double]$RefreshDen
    if ($Fps -le 0) {
        $Fps = $RefreshHz
        $FpsArg = "$RefreshNum/$RefreshDen"
    } else {
        $FpsArg = "$Fps"
    }
    $script:Clock = [System.Diagnostics.Stopwatch]::StartNew()
    $TicksToSeconds = 1.0 / [System.Diagnostics.Stopwatch]::Frequency
    $ClockStartTicks = [System.Diagnostics.Stopwatch]::GetTimestamp()
    # The same instant in Unix seconds, to place gdigrab's wall-clock start timestamp on the script clock.
    $ClockStartUnix = ([DateTime]::UtcNow - [DateTime]::new(1970, 1, 1, 0, 0, 0, [DateTimeKind]::Utc)).TotalSeconds

    # ---- Engine ------------------------------------------------------------------------------------------------------
    Write-Step ("Launching $SceneName (${Width}x${Height}, agent port $AgentPort); display {0:F3} Hz, capture $FpsArg fps" -f $RefreshHz)
    $PlanaArgs = @("--window", "--no-validation", "--no-hot-reload", "--content-root", "content", "--scene", $Scene,
        "--width", "$Width", "--height", "$Height", "--agent-port", "$AgentPort")
    $Plana = Start-Process -FilePath $Exe -ArgumentList $PlanaArgs -WorkingDirectory $RepoRoot -PassThru
    $Agent = Connect-Agent $AgentPort $Plana 120

    # Wait for assets and the timeline (clip + audio), then hold the timeline at 0 while the recorders start.
    $HasTimeline = $true
    $Timeline = $null
    $Deadline = [DateTime]::UtcNow.AddSeconds(120)
    while ($true) {
        $Perf = Get-Perf $Agent
        $Timelines = @((Invoke-Agent $Agent "world_query" @{ with_components = @("Timeline") }).entities)
        if ($Timelines.Count -eq 0) { $HasTimeline = $false; $Timeline = $null } else { $Timeline = $Timelines[0] }
        $TimelineReady = (-not $HasTimeline) -or ($Timeline.components.TimelineRuntime.clip_ready -and $Timeline.components.TimelineRuntime.audio_ready)
        if ($Perf.PendingAssets -eq 0 -and $TimelineReady) { break }
        if ([DateTime]::UtcNow -gt $Deadline) { throw "Scene did not finish loading within 120 s" }
        Start-Sleep -Milliseconds 250
    }
    # Rewinds the timeline to 0 on the next tick, playing or held: the same edit commands DevTools uses.
    function Reset-Timeline([bool]$Play) {
        $null = Invoke-Agent $Agent "world_send_request" @{ type = "TimelineSeekRequest"; fields = @{ target = $Timeline.uuid; time_sec = 0.0 } }
        $null = Invoke-Agent $Agent "entity_patch" @{ uuid = $Timeline.uuid; components = @{ Timeline = @{ playing = $Play } } }
    }
    if ($HasTimeline) { Reset-Timeline $false }
    if ($Seconds -le 0) {
        if ($HasTimeline) { $Seconds = [double]$Timeline.components.TimelineRuntime.duration_sec + 0.5 } else { $Seconds = 20 }
    }
    Start-Sleep -Seconds 2   # first frames compile pipelines; let the held frame settle

    $Plana.Refresh()
    $Hwnd = $Plana.MainWindowHandle
    if ($Hwnd -eq [IntPtr]::Zero) { throw "plana.exe has no main window" }
    [void][RealtimeRecorder]::SetForegroundWindow($Hwnd)
    # gdigrab records the screen region, so a window raised over the engine (a notification, the user switching apps)
    # would be recorded. Keep the engine on top until it exits: HWND_TOPMOST, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE.
    [void][RealtimeRecorder]::SetWindowPos($Hwnd, [IntPtr](-1), 0, 0, 0, 0, 0x0013)
    $Rect = New-Object RealtimeRecorder+Rect
    [void][RealtimeRecorder]::GetClientRect($Hwnd, [ref]$Rect)
    $Origin = New-Object RealtimeRecorder+Point
    [void][RealtimeRecorder]::ClientToScreen($Hwnd, [ref]$Origin)
    $GrabW = [int](($Rect.R - $Rect.L) / 2) * 2
    $GrabH = [int](($Rect.B - $Rect.T) / 2) * 2
    Start-Sleep -Milliseconds 300

    # ---- Recorders ---------------------------------------------------------------------------------------------------
    $Total = $LeadIn + $Seconds + 1.0
    Write-Step "Recording ${GrabW}x${GrabH} at $($Origin.X),$($Origin.Y) for $([math]::Round($Total, 1)) s with $Ffmpeg"
    [RealtimeRecorder]::StartLoopback($AudioFile)
    $GrabArgs = @("-hide_banner", "-y", "-stats_period", "0.1", "-f", "gdigrab", "-framerate", $FpsArg, "-draw_mouse", "0",
        "-offset_x", "$($Origin.X)", "-offset_y", "$($Origin.Y)", "-video_size", "${GrabW}x${GrabH}", "-i", "desktop",
        "-t", ("{0:F3}" -f $Total), "-c:v", "libx264", "-preset", "ultrafast", "-crf", "14", "`"$GrabFile`"")
    $FfmpegProc = Start-Process -FilePath $Ffmpeg -ArgumentList $GrabArgs -RedirectStandardError $GrabLog -NoNewWindow -PassThru

    # Video start on the script clock: each progress line seen at time T with N frames means capture began at about
    # T - N/Fps; the earliest estimate has the least log latency in it.
    $VideoStart = [double]::MaxValue
    $Deadline = $script:Clock.Elapsed.TotalSeconds + 15
    while ($script:Clock.Elapsed.TotalSeconds -lt $Deadline) {
        $Progress = @(Get-FfmpegProgress $GrabLog)
        if ($Progress.Count -gt 0) {
            $Estimate = $script:Clock.Elapsed.TotalSeconds - ($Progress[$Progress.Count - 1].Frame / [double]$Fps)
            if ($Estimate -lt $VideoStart) { $VideoStart = $Estimate }
            if ($Progress[$Progress.Count - 1].Frame -ge [int]($Fps * [math]::Min($LeadIn, 0.5))) { break }
        }
        if ($FfmpegProc.HasExited) { throw "ffmpeg exited early; see $GrabLog" }
        Start-Sleep -Milliseconds 20
    }
    if ($VideoStart -eq [double]::MaxValue) { throw "ffmpeg reported no frames within 15 s; see $GrabLog" }
    # The progress-line estimate runs late by libx264's frame-thread delay (~0.25 s on a 22-thread CPU, which put the
    # cuts ~15 frames late). gdigrab stamps its first frame with the wall clock ("start: <unix seconds>"); prefer that.
    $LogStream = [System.IO.File]::Open($GrabLog, 'Open', 'Read', 'ReadWrite')
    $LogReader = New-Object System.IO.StreamReader($LogStream)
    $GrabHeader = $LogReader.ReadToEnd()
    $LogReader.Close()
    if ($GrabHeader -match 'Input #0, gdigrab[^\r\n]*\r?\n\s*Duration: [^,]*, start: ([\d\.]+)') {
        $VideoStart = [double]$Matches[1] - $ClockStartUnix
    }
    while ([RealtimeRecorder]::StartTimestamp -eq 0) { Start-Sleep -Milliseconds 10 }
    $AudioStart = ([RealtimeRecorder]::StartTimestamp - $ClockStartTicks) * $TicksToSeconds

    # ---- Play and sample ---------------------------------------------------------------------------------------------
    while ($script:Clock.Elapsed.TotalSeconds -lt $VideoStart + $LeadIn) { Start-Sleep -Milliseconds 5 }
    $Baseline = Get-Perf $Agent
    if ($HasTimeline) { Reset-Timeline $true }
    $PlayAt = $script:Clock.Elapsed.TotalSeconds
    $WindowEnd = $PlayAt + $Seconds
    Write-Step ("Playing; video started at {0:F3} s, audio at {1:F3} s, play at {2:F3} s (script clock)" -f $VideoStart, $AudioStart, $PlayAt)

    $Samples = New-Object System.Collections.Generic.List[object]
    $Samples.Add($Baseline)
    while (-not $FfmpegProc.HasExited) {
        Start-Sleep -Milliseconds $SampleMs
        if ($script:Clock.Elapsed.TotalSeconds -le $WindowEnd + $SampleMs / 1000.0) { $Samples.Add((Get-Perf $Agent)) }
    }
    $null = [RealtimeRecorder]::StopLoopback() -match '(\d+) (\d+)'
    $AudioRate = [int]$Matches[1]
    $AudioChannels = [int]$Matches[2]
    try { $null = Invoke-Agent $Agent "engine_quit" @{} } catch {}
    $Agent.Client.Close()
    $Agent = $null
    if (-not $Plana.WaitForExit(15000)) { Stop-Process -Id $Plana.Id -Force }
    $Plana = $null

    # ---- Engine stats over the recorded window -----------------------------------------------------------------------
    # Missed refreshes per sample: the engine's own elapsed wall time (sum of its frame times, so agent latency does
    # not enter) times the refresh rate, minus the frames it presented. The per-sample values telescope, so the total
    # only carries frame-boundary noise from the two ends.
    $End = $Samples[$Samples.Count - 1]
    $Elapsed = ($End.TotalMs - $Baseline.TotalMs) / 1000.0
    $Events = @()
    $MaxMs = 0.0
    # Running missed-refresh total after each sample. A vsync block (~3 refreshes) straddling a sample boundary lifts
    # it by up to ~3 for one sample and the next sample takes it back, so an event needs the rise (from the level at
    # the last event, or the lowest point since) to hold on the following sample as well.
    $Cumulative = New-Object 'double[]' $Samples.Count
    for ($I = 1; $I -lt $Samples.Count; $I++) {
        $Prev = $Samples[$I - 1]
        $Cur = $Samples[$I]
        if ($Cur.MaxMs -gt $MaxMs) { $MaxMs = $Cur.MaxMs }
        $Missed = ($Cur.TotalMs - $Prev.TotalMs) / 1000.0 * $RefreshHz - ($Cur.Frames - $Prev.Frames)
        $Cumulative[$I] = $Cumulative[$I - 1] + $Missed
    }
    $MissedSum = $Cumulative[$Samples.Count - 1]
    $EventLevel = 0.0
    for ($I = 1; $I -lt $Samples.Count; $I++) {
        if ($Cumulative[$I] -lt $EventLevel) { $EventLevel = $Cumulative[$I] }
        $Rise = $Cumulative[$I] - $EventLevel
        $Held = ($I -eq $Samples.Count - 1) -or ($Cumulative[$I + 1] - $EventLevel -ge 2.5)
        $Under = $Samples[$I].Underruns - $Samples[$I - 1].Underruns
        $Hitch = ($Rise -ge 2.5) -and $Held
        if ($Hitch -or $Under -gt 0) {
            if ($Hitch) { $EventLevel = $Cumulative[$I] }
            $MissedHere = 0.0
            if ($Hitch) { $MissedHere = $Rise }
            $Events += [ordered]@{
                timeline_seconds = [math]::Round($Samples[$I - 1].T - $PlayAt, 2)
                missed_refreshes = [math]::Round($MissedHere, 1)
                max_frame_ms = [math]::Round($Samples[$I].MaxMs, 2)
                audio_underrun_frames = [int]$Under
            }
        }
    }
    $Presented = $End.Frames - $Baseline.Frames
    $MissedTotal = [int][math]::Round([math]::Max(0.0, $MissedSum))
    $LongTotal = [int]($End.LongFrames - $Baseline.LongFrames)
    $UnderrunTotal = [int]($End.Underruns - $Baseline.Underruns)

    # ---- Recorder stats (ffmpeg's last progress line) ----------------------------------------------------------------
    $AllProgress = @(Get-FfmpegProgress $GrabLog)
    if ($AllProgress.Count -eq 0) { throw "No ffmpeg progress in $GrabLog" }
    $Final = $AllProgress[$AllProgress.Count - 1]
    $CapturedSeconds = $Final.Frame / [double]$Fps

    # ---- Cut both streams at the play request (same wall-clock instant), encode ---------------------------------------
    $VideoCut = [math]::Max(0.0, $PlayAt - $VideoStart)
    $AudioCut = [math]::Max(0.0, $PlayAt - $AudioStart)
    $Duration = [math]::Min($Seconds, $CapturedSeconds - $VideoCut)
    Write-Step "Encoding $Out ..."
    $EncodeArgs = @("-hide_banner", "-loglevel", "error", "-y",
        "-ss", ("{0:F3}" -f $VideoCut), "-i", $GrabFile,
        "-f", "f32le", "-ar", "$AudioRate", "-ac", "$AudioChannels", "-ss", ("{0:F3}" -f $AudioCut), "-i", $AudioFile,
        "-t", ("{0:F3}" -f $Duration), "-map", "0:v", "-map", "1:a",
        "-c:v", "libx264", "-preset", "slow", "-crf", "22", "-pix_fmt", "yuv420p", "-r", $FpsArg,
        "-c:a", "aac", "-b:a", "192k", "-movflags", "+faststart", $Out)
    & $Ffmpeg @EncodeArgs
    if ($LASTEXITCODE -ne 0) { throw "ffmpeg encode failed" }

    # ffmpeg writes this report to stderr; under "Stop", PS 5.1 turns 2>&1 native stderr into a terminating error.
    $ErrorActionPreference = "Continue"
    $LevelLog = & $Ffmpeg -hide_banner -nostats -i $Out -map 0:a -af "volumedetect" -f null - 2>&1 | Out-String
    $ErrorActionPreference = "Stop"
    $MeanDb = $null
    if ($LevelLog -match 'mean_volume:\s*(-?[\d\.]+) dB') { $MeanDb = [double]$Matches[1] }

    # ---- Verdict -----------------------------------------------------------------------------------------------------
    $RecorderLoss = $Final.Drop + $Final.Dup
    if ($MissedTotal -ge 2 -or $UnderrunTotal -gt 0) {
        $Verdict = "engine"
        $Explain = "engine missed $MissedTotal refresh(es) and underran $UnderrunTotal audio frame(s); recorder dropped $($Final.Drop), duplicated $($Final.Dup)"
    } elseif ($RecorderLoss -gt 0) {
        $Verdict = "recorder"
        $Explain = "engine kept pace (no missed refreshes, no audio underruns); the $($Final.Drop) dropped / $($Final.Dup) duplicated frames are recorder-side (gdigrab capture timing)"
    } else {
        $Verdict = "clean"
        $Explain = "no recorder drops, no missed refreshes, no audio underruns"
    }

    $Result = [ordered]@{
        output = $Out
        scene = $Scene
        seconds = [math]::Round($Duration, 3)
        fps = [math]::Round($Fps, 3)
        display_refresh_hz = [math]::Round($RefreshHz, 3)
        capture = [ordered]@{ x = $Origin.X; y = $Origin.Y; width = $GrabW; height = $GrabH }
        verdict = $Verdict
        verdict_detail = $Explain
        recorder = [ordered]@{
            frames_captured = $Final.Frame
            frames_expected = [int][math]::Round($Total * $Fps)
            dropped = $Final.Drop
            duplicated = $Final.Dup
        }
        engine = [ordered]@{
            window_seconds = [math]::Round($Elapsed, 3)
            frames_presented = [int]$Presented
            presented_fps = [math]::Round($Presented / [math]::Max($Elapsed, 0.001), 2)
            missed_refreshes = $MissedTotal
            max_frame_ms = [math]::Round($MaxMs, 2)
            # CPU-side only: with FIFO vsync the loop blocks in bursts, so this is not a display-miss count.
            cpu_long_frames = $LongTotal
            cpu_long_frame_threshold_ms = $Baseline.ThresholdMs
            audio_device_open = $End.DeviceOpen
            audio_underrun_frames = $UnderrunTotal
            samples = $Samples.Count
            hitch_events = $Events
        }
        audio = [ordered]@{
            sample_rate = $AudioRate
            channels = $AudioChannels
            mean_volume_db = $MeanDb
            offset_video_minus_audio_start_seconds = [math]::Round($VideoStart - $AudioStart, 3)
        }
    }
    $Json = $Result | ConvertTo-Json -Depth 6
    [IO.File]::WriteAllText($ResultPath, $Json, (New-Object System.Text.UTF8Encoding($false)))
    Write-Output $Json
    $Color = if ($Verdict -eq "engine") { "Yellow" } else { "Green" }
    Write-Host "[record_realtime] $Verdict - $Explain" -ForegroundColor $Color
    Write-Host "[record_realtime] $Out" -ForegroundColor Green
} finally {
    if ($Agent) { try { $Agent.Client.Close() } catch {} }
    if ($FfmpegProc -and -not $FfmpegProc.HasExited) { Stop-Process -Id $FfmpegProc.Id -Force -ErrorAction SilentlyContinue }
    if ($Plana -and -not $Plana.HasExited) { Stop-Process -Id $Plana.Id -Force -ErrorAction SilentlyContinue }
    if (-not $KeepTemp -and (Test-Path $Work)) { Remove-Item -Recurse -Force $Work -ErrorAction SilentlyContinue }
    Pop-Location
}
