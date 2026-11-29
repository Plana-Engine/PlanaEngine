<#
.SYNOPSIS
    Real-time colorized log viewer window for PlanaEngine Launcher.
#>
param(
    [int]$ParentPid = 0,
    [string]$MetaPath = "",
    [string]$OutLogPath = "",
    [string]$ErrLogPath = ""
)

$ErrorActionPreference = "SilentlyContinue"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
try { $Host.UI.RawUI.WindowTitle = "PlanaEngine 실시간 로그" } catch {}

Clear-Host
Write-Host "====================================================================" -ForegroundColor DarkCyan
Write-Host "   PlanaEngine 실시간 로그 창" -ForegroundColor White
Write-Host "   (엔진 상태 / JSON 실시간 반영 / 도형 추가 기록이 즉시 출력됩니다)" -ForegroundColor DarkGray
Write-Host "====================================================================" -ForegroundColor DarkCyan
Write-Host "  대기 중... 실행기에서 3D 화면을 열면 실시간 로그가 표시됩니다." -ForegroundColor DarkGray
Write-Host ""

function Write-ColorizedLogLine {
    param(
        [string]$Line,
        [switch]$IsStdErr
    )
    if ([string]::IsNullOrWhiteSpace($Line)) {
        return
    }
    $Stamp = (Get-Date).ToString("HH:mm:ss")
    $Text = "[$Stamp] $Line"
    if ($Line.Contains("[ERROR]") -or $IsStdErr -and (-not $Line.Contains("[WARN]"))) {
        Write-Host $Text -ForegroundColor Red
    } elseif ($Line.Contains("[WARN]")) {
        Write-Host $Text -ForegroundColor Yellow
    } elseif ($Line.Contains("[HotReload]")) {
        Write-Host $Text -ForegroundColor Green
    } elseif ($Line.Contains("[Agent]")) {
        Write-Host $Text -ForegroundColor Cyan
    } else {
        Write-Host $Text -ForegroundColor Gray
    }
}

function Read-NewCompleteLines {
    param(
        [string]$FilePath,
        [ref]$OffsetRef,
        [switch]$IsStdErr
    )
    if ([string]::IsNullOrWhiteSpace($FilePath) -or -not (Test-Path $FilePath)) {
        return
    }
    $Info = Get-Item $FilePath -ErrorAction SilentlyContinue
    if ($null -eq $Info) {
        return
    }
    if ($Info.Length -lt $OffsetRef.Value) {
        $OffsetRef.Value = [int64]0
    }
    $Available = $Info.Length - $OffsetRef.Value
    if ($Available -le 0) {
        return
    }

    $Fs = $null
    try {
        $Share = [System.IO.FileShare]::ReadWrite -bor [System.IO.FileShare]::Delete
        $Fs = [System.IO.FileStream]::new($FilePath, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, $Share)
        $Fs.Position = $OffsetRef.Value
        $Buf = New-Object byte[] $Available
        $ReadBytes = $Fs.Read($Buf, 0, [int]$Available)
        if ($ReadBytes -le 0) {
            return
        }

        $LastNewline = -1
        for ($i = $ReadBytes - 1; $i -ge 0; $i--) {
            if ($Buf[$i] -eq 10) {
                $LastNewline = $i
                break
            }
        }
        if ($LastNewline -lt 0) {
            return
        }

        $ConsumeCount = $LastNewline + 1
        $OffsetRef.Value += $ConsumeCount
        $Decoded = [System.Text.Encoding]::UTF8.GetString($Buf, 0, $ConsumeCount)
        $Lines = $Decoded -split "`r?`n"
        foreach ($Ln in $Lines) {
            if (-not [string]::IsNullOrWhiteSpace($Ln)) {
                Write-ColorizedLogLine -Line $Ln -IsStdErr:$IsStdErr
            }
        }
    } catch {
        # Ignore transient file rotation
    } finally {
        if ($null -ne $Fs) {
            $Fs.Dispose()
        }
    }
}

$LastSessionId = "IDLE"
if (-not [string]::IsNullOrWhiteSpace($MetaPath) -and (Test-Path $MetaPath)) {
    $InitMeta = ([System.IO.File]::ReadAllText($MetaPath, [System.Text.Encoding]::UTF8)).Trim()
    if ($InitMeta -eq "IDLE") {
        $LastSessionId = "IDLE"
    }
}

[int64]$OutOffset = 0
[int64]$ErrOffset = 0
$ParentCheckTicks = 0

while ($true) {
    if ($ParentPid -gt 0) {
        $ParentCheckTicks++
        if ($ParentCheckTicks -ge 8) {
            $ParentCheckTicks = 0
            $ParentProc = Get-Process -Id $ParentPid -ErrorAction SilentlyContinue
            if ($null -eq $ParentProc -or $ParentProc.HasExited) {
                exit 0
            }
        }
    }

    if (-not [string]::IsNullOrWhiteSpace($MetaPath) -and (Test-Path $MetaPath)) {
        try {
            $RawMeta = ([System.IO.File]::ReadAllText($MetaPath, [System.Text.Encoding]::UTF8)).Trim()
            if (-not [string]::IsNullOrWhiteSpace($RawMeta) -and $RawMeta -ne "IDLE") {
                $Parts = $RawMeta -split "\|"
                $SessId = $Parts[0]
                if ($SessId -ne $LastSessionId) {
                    $LastSessionId = $SessId
                    $SceneText = if ($Parts.Count -ge 2) { $Parts[1] } else { "sandbox" }
                    $PortText = if ($Parts.Count -ge 3) { $Parts[2] } else { "19777" }
                    $TimeText = if ($Parts.Count -ge 4) { $Parts[3] } else { (Get-Date).ToString("HH:mm:ss") }
                    $OutOffset = 0
                    $ErrOffset = 0
                    Write-Host ""
                    Write-Host "--------------------------------------------------------------------" -ForegroundColor DarkCyan
                    Write-Host (" [{0}] 3D 엔진 시작  (씬: {1} | 제어 포트: {2})" -f $TimeText, $SceneText, $PortText) -ForegroundColor Cyan
                    Write-Host "--------------------------------------------------------------------" -ForegroundColor DarkCyan
                }
            }
        } catch {}
    }

    Read-NewCompleteLines -FilePath $OutLogPath -OffsetRef ([ref]$OutOffset)
    Read-NewCompleteLines -FilePath $ErrLogPath -OffsetRef ([ref]$ErrOffset) -IsStdErr

    Start-Sleep -Milliseconds 100
}
