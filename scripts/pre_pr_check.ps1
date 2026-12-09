<#
.SYNOPSIS
    Check before opening or pushing a pull request on a PC (AGENTS.md rule `workflow`). Run it from the worktree of the
    change:
        powershell -ExecutionPolicy Bypass -File scripts/pre_pr_check.ps1
.DESCRIPTION
    Steps, in order; each prints one PASS/FAIL/SKIP line with its time in the summary, and the script exits 1 when any
    step fails:
      1. merge   git fetch origin main, then merge origin/main into the current branch (stops on a conflict)
      2. format  clang-format / canonical JSON / one-sentence-per-line Markdown / ruff on the files changed vs origin/main
      3. build   windows-debug (scripts/build.ps1 -SkipTests; clang-tidy runs on every compiled file)
      4. tidy    clang-tidy (CI's pinned version, project config and custom checks) on the changed C++ files, read
                 from the windows-debug compile_commands.json; headers included
      5. tests   the full windows-debug CTest suite; skipped tests are listed by name
      6. coverage  not run here: MSVC builds have no gcov; CI's Linux headless-debug job checks changed lines
    Steps 2 and 4 are scripts/check_changed_files.py.
    CI still runs what a PC cannot: Linux GCC, the sanitizers, Release builds, the software-rendered golden images
    and changed-line coverage.
#>
param()

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$Preset = "windows-debug"
$BuildDirectory = Join-Path $RepoRoot "build\$Preset"

. (Join-Path $PSScriptRoot "build_helpers.ps1")
Enter-VsDevShellIfNeeded

$Script:Results = [System.Collections.Generic.List[object]]::new()
$Script:SkippedTests = @()

function Add-StepResult([string]$Step, [string]$Status, [TimeSpan]$Time, [string]$Detail = "") {
    $Script:Results.Add([pscustomobject]@{ Step = $Step; Status = $Status; Time = $Time; Detail = $Detail })
    Write-Host ("pre_pr_check: {0} {1} ({2:mm\:ss}) {3}" -f $Status, $Step, $Time, $Detail)
}

# Runs $Body (which sets $global:LASTEXITCODE) and records PASS/FAIL with its time.
function Invoke-Step([string]$Step, [scriptblock]$Body) {
    Write-Host "pre_pr_check: --- $Step ---"
    $Timer = [Diagnostics.Stopwatch]::StartNew()
    $global:LASTEXITCODE = 0
    # Out-Host: the step's output is shown, never returned with the result.
    & $Body | Out-Host
    $Status = if ($LASTEXITCODE -eq 0) { "PASS" } else { "FAIL" }
    Add-StepResult $Step $Status $Timer.Elapsed
    return $Status -eq "PASS"
}

function Write-Summary {
    Write-Host ""
    Write-Host "pre_pr_check summary"
    foreach ($Result in $Script:Results) {
        Write-Host ("  {0,-4} {1,-8} {2:mm\:ss}  {3}" -f $Result.Status, $Result.Step, $Result.Time, $Result.Detail)
    }
    foreach ($Name in $Script:SkippedTests) {
        Write-Host "    skipped test: $Name"
    }
    $Failed = @($Script:Results | Where-Object { $_.Status -eq "FAIL" })
    if ($Failed.Count -gt 0) {
        Write-Host "pre_pr_check: FAILED ($(($Failed | ForEach-Object { $_.Step }) -join ', '))"
    } else {
        Write-Host "pre_pr_check: PASSED"
    }
    python -B (Join-Path $PSScriptRoot "clean_build.py") --warn | Out-Host
    return $Failed.Count
}

Push-Location $RepoRoot
try {
    # 1. Merge the latest main, so the checks below see what the merge queue will build.
    $Merged = Invoke-Step "merge" {
        git fetch origin main
        if ($LASTEXITCODE -ne 0) { return }
        git merge --no-edit origin/main
        if ($LASTEXITCODE -ne 0) {
            Write-Host "pre_pr_check: merging origin/main conflicts. Resolve the files git lists, commit, and run this again."
        }
    }
    if (-not $Merged) { exit (Write-Summary) }

    # 2. Formatting of the changed files.
    $null = Invoke-Step "format" { python -B scripts/check_changed_files.py --step format }

    # 3. Build (configure included); clang-tidy runs as each file compiles.
    $Built = Invoke-Step "build" { & (Join-Path $PSScriptRoot "build.ps1") -Preset $Preset -SkipTests }

    # 4. clang-tidy on the changed files with CI's pinned version (headers and files the build did not recompile).
    $null = Invoke-Step "tidy" { python -B scripts/check_changed_files.py --step tidy --build-directory $BuildDirectory }

    # 5. The full test suite, with the CI's parallelism; skipped tests are listed so a skip is never silent.
    if ($Built) {
        $TestLog = Join-Path $BuildDirectory "pre_pr_check_ctest.log"
        $Timer = [Diagnostics.Stopwatch]::StartNew()
        Write-Host "pre_pr_check: --- tests ---"
        $Parallel = if ($env:CTEST_PARALLEL_LEVEL) { $env:CTEST_PARALLEL_LEVEL } else { "4" }
        ctest --preset $Preset --parallel $Parallel | Tee-Object -FilePath $TestLog | Write-Host
        $Status = if ($LASTEXITCODE -eq 0) { "PASS" } else { "FAIL" }
        $Skipped = @(Select-String -Path $TestLog -Pattern '^\s*\d+ - (.+) \(Skipped\)\s*$' |
            ForEach-Object { $_.Matches[0].Groups[1].Value })
        $Script:SkippedTests = $Skipped
        $Detail = if ($Skipped.Count -gt 0) { "$($Skipped.Count) skipped (listed below)" } else { "" }
        Add-StepResult "tests" $Status $Timer.Elapsed $Detail
    } else {
        Add-StepResult "tests" "SKIP" ([TimeSpan]::Zero) "build failed"
    }

    # 6. Changed-line coverage needs gcov (GCC); MSVC builds have none.
    Add-StepResult "coverage" "SKIP" ([TimeSpan]::Zero) "runs in CI only (Linux headless-debug, gcovr)"

    exit (Write-Summary)
} finally {
    Pop-Location
}
