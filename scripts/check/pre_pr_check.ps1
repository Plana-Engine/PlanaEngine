<#
.SYNOPSIS
    Check a committed branch before opening or pushing a pull request on a PC (AGENTS.md rule `workflow`). Format and
    commit all changes first, then run it from the worktree of the change:
        powershell -ExecutionPolicy Bypass -File scripts/check/pre_pr_check.ps1
        powershell -ExecutionPolicy Bypass -File scripts/check/pre_pr_check.ps1 -FullTests   # the whole suite in step 7
        powershell -ExecutionPolicy Bypass -File scripts/check/pre_pr_check.ps1 -Linux       # steps 9 and 10 too
        powershell -ExecutionPolicy Bypass -File scripts/check/pre_pr_check.ps1 -Mutation    # step 11 too
    By default it checks only what breaks fast on a PC (steps 0 to 8, step 7 on the changed modules). -FullTests and
    -Linux bring a pull request CI result forward; -Mutation runs what CI only reports nightly.
.DESCRIPTION
    Steps, in order; each prints one PASS/FAIL/SKIP line with its time in the summary, and the script exits 1 when any
    step fails:
      0. committed  working tree has no uncommitted or untracked files (`git status --porcelain`), so every later step
                    checks the exact commit that will be pushed
      1. stack   the branch's stacked pull requests: base main, no commits of an already merged pull request (rebase
                 first, the command is printed), upper pull requests of a stack are drafts (scripts/check/check_pr_stack.py,
                 which also lists the stacking steps; SKIP without gh)
      2. merge   git fetch origin main, then merge origin/main into the current branch (stops on a conflict)
      3. open-prs  merge HEAD with every other open pull request in memory (git merge-tree) and fail on a conflict in
                 a file this branch changes (scripts/check/check_open_pr_conflicts.py; SKIP without gh)
      4. format  clang-format / canonical JSON / one-sentence-per-line Markdown / ruff on the files changed vs origin/main
      5. build   windows-debug (scripts/dev/build.ps1 -SkipTests, without clang-tidy)
      6. tidy    clang-tidy (CI's pinned version, project config and custom checks) on the changed C++ files and the
                 source files a changed header reaches (Ninja's header dependencies), read from the windows-debug
                 compile_commands.json; headers included
      7. tests   the windows-debug CTest tests tagged with the changed modules ([runtime] for engine/runtime,
                 tests/runtime ...) and the repository-wide checks (label repo_checks); the whole suite when a
                 changed file is outside engine/, tools/ and tests/<module>/ or with -FullTests; skipped tests are
                 listed by name
      8. linux-tidy  in WSL, clang-tidy on the changed C++ files with the Linux headless-debug build's (GCC)
                   compile commands: what CI's Linux clang-tidy jobs find and the windows-debug tidy step does not
                   (libstdc++: unchecked std::optional access, use after move); the incremental Linux build comes first
      9. linux     only with -Linux: in WSL, the Linux headless-debug build (GCC, gcov) and its full CTest suite on
                   Lavapipe, which renders the golden images CI compares
     10. coverage  only with -Linux: in WSL, the tests run at least 80% of the changed engine/tools/games lines
                   (scripts/ci/coverage.sh, CI's Linux headless-debug build job)
     11. mutation  only with -Mutation (SKIP otherwise: it takes long; CI's nightly Mutation job reports the day's
                   changes): in WSL, the tests notice at least 60% of the mutants Mull plants on the changed lines
                   (scripts/ci/mutation_changed_lines.py, CI's nightly Mutation job); not needed for a pull request
    A docs-only change (every changed file under docs/ or a .md file, CI's rule in .github/workflows/ci.yml `changes`)
    stops after step 4 with what CI runs for it, the repository checks (cmake/Check*.cmake), plus the windows-debug
    configure when docs/ARCHITECTURE.md changes (cmake/VerifyModuleDag.cmake reads its module table then).
    Steps 4, 6 and 8 are scripts/check/check_changed_files.py; steps 8 to 11 run in scripts/check/wsl_checks.sh, which checks the
    committed HEAD only, in WSL distros on the CI jobs' Ubuntu releases. They are SKIP on a PC without them: make them
    once with scripts/check/setup_wsl_checks.ps1.
    CI still runs: clang-tidy on every file (windows-debug and headless-debug), the shipping games, and the motion
    quality measurement and review movies of animation changes; the merge queue also runs windows-release (build and
    tests) and the sanitizers.
#>
param([switch]$FullTests, [switch]$Linux, [switch]$Mutation)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Preset = "windows-debug"
$BuildDirectory = Join-Path $RepoRoot "build\$Preset"

. (Join-Path $PSScriptRoot "..\dev\build_helpers.ps1")

$Script:Results = [System.Collections.Generic.List[object]]::new()
$Script:SkippedTests = @()

function Add-StepResult([string]$Step, [string]$Status, [TimeSpan]$Time, [string]$Detail = "") {
    $Script:Results.Add([pscustomobject]@{ Step = $Step; Status = $Status; Time = $Time; Detail = $Detail })
    Write-Host ("pre_pr_check: {0} {1} ({2:mm\:ss}) {3}" -f $Status, $Step, $Time, $Detail)
}

function Invoke-Step([string]$Step, [scriptblock]$Body) {
    Write-Host "pre_pr_check: --- $Step ---"
    $Timer = [Diagnostics.Stopwatch]::StartNew()
    $global:LASTEXITCODE = 0
    & $Body | Out-Host
    $Status = if ($LASTEXITCODE -eq 0) { "PASS" } else { "FAIL" }
    Add-StepResult $Step $Status $Timer.Elapsed
    return $Status -eq "PASS"
}

function Get-ChangedModules {
    $Tags = [System.Collections.Generic.SortedSet[string]]::new()
    foreach ($Path in @(git diff --name-only origin/main...HEAD)) {
        if ($Path -notmatch '^(engine|tools|tests)/([a-z_]+)/') {
            return @()
        }
        $Module = $Matches[2]
        if ($Module -in @("support", "games", "scenes", "golden", "scripts")) {
            return @()
        }
        $null = $Tags.Add($Module)
    }
    return @($Tags)
}

function Write-Summary {
    Write-Host ""
    Write-Host "pre_pr_check summary"
    foreach ($Result in $Script:Results) {
        Write-Host ("  {0,-4} {1,-10} {2:mm\:ss}  {3}" -f $Result.Status, $Result.Step, $Result.Time, $Result.Detail)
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
    python -B (Join-Path $PSScriptRoot "..\dev\clean_build.py") --warn | Out-Host
    return $Failed.Count
}

Push-Location $RepoRoot
try {
    Write-Host "pre_pr_check: --- committed ---"
    $Timer = [Diagnostics.Stopwatch]::StartNew()
    $DirtyFiles = @(git status --porcelain)
    if ($LASTEXITCODE -ne 0 -or $DirtyFiles.Count -gt 0) {
        foreach ($Line in $DirtyFiles) {
            Write-Host "  $Line"
        }
        Write-Host "pre_pr_check: working tree has uncommitted or untracked files. Run scripts/check/format.ps1, commit all changes (or delete leftovers), and run scripts/check/pre_pr_check.ps1 again."
        Add-StepResult "committed" "FAIL" $Timer.Elapsed "$($DirtyFiles.Count) uncommitted/untracked"
        exit (Write-Summary)
    }
    Add-StepResult "committed" "PASS" $Timer.Elapsed

    Enter-VsDevShellIfNeeded

    Write-Host "pre_pr_check: --- stack ---"
    $Timer = [Diagnostics.Stopwatch]::StartNew()
    python -B scripts/check/check_pr_stack.py | Out-Host
    $Status = switch ($LASTEXITCODE) { 0 { "PASS" } 2 { "SKIP" } default { "FAIL" } }
    Add-StepResult "stack" $Status $Timer.Elapsed $(if ($Status -eq "SKIP") { "gh unavailable" } else { "" })
    if ($Status -eq "FAIL") { exit (Write-Summary) }

    $Merged = Invoke-Step "merge" {
        git fetch origin main
        if ($LASTEXITCODE -ne 0) { return }
        git merge --no-edit origin/main
        if ($LASTEXITCODE -ne 0) {
            Write-Host "pre_pr_check: merging origin/main conflicts. Resolve the files git lists, commit, and run this again."
        }
    }
    if (-not $Merged) { exit (Write-Summary) }

    Write-Host "pre_pr_check: --- open-prs ---"
    $Timer = [Diagnostics.Stopwatch]::StartNew()
    python -B scripts/check/check_open_pr_conflicts.py | Out-Host
    $Status = switch ($LASTEXITCODE) { 0 { "PASS" } 2 { "SKIP" } default { "FAIL" } }
    Add-StepResult "open-prs" $Status $Timer.Elapsed $(if ($Status -eq "SKIP") { "gh unavailable" } else { "" })

    $null = Invoke-Step "format" { python -B scripts/check/check_changed_files.py --step format }

    $Changed = @(git diff --name-only origin/main...HEAD)
    if ($Changed.Count -gt 0 -and -not ($Changed | Where-Object { $_ -notmatch '^docs/|\.md$' })) {
        $null = Invoke-Step "checks" {
            foreach ($Check in Get-ChildItem (Join-Path $RepoRoot "cmake\Check*.cmake")) {
                cmake "-DSOURCE_ROOT=$RepoRoot" -P $Check.FullName
                if ($LASTEXITCODE -ne 0) { return }
            }
        }
        if ($Changed -contains "docs/ARCHITECTURE.md") {
            $null = Invoke-Step "configure" { cmake --preset $Preset }
        }
        exit (Write-Summary)
    }

    # 5. Build (configure included), without clang-tidy.
    $Built = Invoke-Step "build" { & (Join-Path $PSScriptRoot "..\dev\build.ps1") -Preset $Preset -SkipTests }

    # 6. clang-tidy with CI's pinned version on the changed files and the source files a changed header reaches.
    $null = Invoke-Step "tidy" { python -B scripts/check/check_changed_files.py --step tidy --build-directory $BuildDirectory }

    $Modules = if ($FullTests) { @() } else { @(Get-ChangedModules) }
    if ($Built) {
        $TestLog = Join-Path $BuildDirectory "pre_pr_check_ctest.log"
        $Timer = [Diagnostics.Stopwatch]::StartNew()
        Write-Host "pre_pr_check: --- tests ---"
        $Parallel = if ($env:CTEST_PARALLEL_LEVEL) { $env:CTEST_PARALLEL_LEVEL } else { "4" }
        $LabelArguments = @()
        if ($Modules.Count -gt 0) {
            $Labels = @($Modules) + "repo_checks"
            Write-Host "pre_pr_check: tests tagged $($Labels -join ', ') (changed modules + repository checks; -FullTests runs all)"
            $LabelArguments = @("--label-regex", "^($($Labels -join '|'))$")
        }
        ctest --preset $Preset --parallel $Parallel @LabelArguments | Tee-Object -FilePath $TestLog | Write-Host
        $Status = if ($LASTEXITCODE -eq 0) { "PASS" } else { "FAIL" }
        $Skipped = @(Select-String -Path $TestLog -Pattern '^\s*\d+ - (.+) \(Skipped\)\s*$' |
            ForEach-Object { $_.Matches[0].Groups[1].Value })
        $Script:SkippedTests = $Skipped
        $Detail = if ($Skipped.Count -gt 0) { "$($Skipped.Count) skipped (listed below)" } else { "" }
        Add-StepResult "tests" $Status $Timer.Elapsed $Detail
    } else {
        Add-StepResult "tests" "SKIP" ([TimeSpan]::Zero) "build failed"
    }

    # 8-11. The Linux-only CI checks in WSL (scripts/check/wsl_checks.sh), each in the distro of its CI job's Ubuntu release.
    # With -Mutation the two distros build at the same time: mutation runs in the background, its output shown when it
    # ends.
    $WslScript = ConvertTo-WslPath (Join-Path $PSScriptRoot "wsl_checks.sh")
    $GitDirectory = ConvertTo-WslPath (git rev-parse --path-format=absolute --git-common-dir)
    $Head = git rev-parse HEAD
    $Base = git rev-parse origin/main
    $SetupHint = "run scripts/check/setup_wsl_checks.ps1 once"

    $LinuxSkip = "CI's Linux build job runs it; -Linux runs it here"
    $MutationProcess = $null
    if (-not $Mutation) {
        $MutationSkip = "CI's nightly Mutation job reports it; -Mutation runs it here"
    } elseif (-not (Test-WslDistro $PlanaWslDistros.mutation.Name)) {
        $MutationSkip = "no WSL distro $($PlanaWslDistros.mutation.Name); $SetupHint"
    } else {
        New-Item -ItemType Directory -Force $BuildDirectory | Out-Null
        $MutationLog = Join-Path $BuildDirectory "pre_pr_check_mutation.log"
        $MutationTimer = [Diagnostics.Stopwatch]::StartNew()
        $MutationProcess = Start-Process wsl.exe -NoNewWindow -PassThru -RedirectStandardOutput $MutationLog `
            -RedirectStandardError "$MutationLog.err" -ArgumentList @("-d", $PlanaWslDistros.mutation.Name, "-u", "root",
            "--", "bash", $WslScript, "mutation", $GitDirectory, $Head, $Base)
        # Windows PowerShell reports no ExitCode for a Start-Process process whose handle was never read.
        $null = $MutationProcess.Handle
    }

    # Linux clang-tidy on the changed files: on by default, since its findings (libstdc++ only) kept failing CI.
    if (Test-WslDistro $PlanaWslDistros.coverage.Name) {
        Write-Host "pre_pr_check: --- linux-tidy ---"
        $Timer = [Diagnostics.Stopwatch]::StartNew()
        wsl.exe -d $PlanaWslDistros.coverage.Name -u root -- bash $WslScript tidy $GitDirectory $Head $Base | Out-Host
        $Status = if ($LASTEXITCODE -eq 0) { "PASS" } else { "FAIL" }
        $Detail = if ($LASTEXITCODE -eq 3) { "Linux build failed" } else { "" }
        Add-StepResult "linux-tidy" $Status $Timer.Elapsed $Detail
    } else {
        Add-StepResult "linux-tidy" "SKIP" ([TimeSpan]::Zero) "no WSL distro $($PlanaWslDistros.coverage.Name); $SetupHint"
    }

    if (-not $Linux) {
        foreach ($Step in @("linux", "coverage")) {
            Add-StepResult $Step "SKIP" ([TimeSpan]::Zero) $LinuxSkip
        }
    } elseif (Test-WslDistro $PlanaWslDistros.coverage.Name) {
        Write-Host "pre_pr_check: --- linux, coverage ---"
        $Timer = [Diagnostics.Stopwatch]::StartNew()
        wsl.exe -d $PlanaWslDistros.coverage.Name -u root -- bash $WslScript coverage $GitDirectory $Head $Base | Out-Host
        $CoverageExit = $LASTEXITCODE
        if ($CoverageExit -eq 3) {
            Add-StepResult "linux" "FAIL" $Timer.Elapsed
            Add-StepResult "coverage" "SKIP" ([TimeSpan]::Zero) "Linux build or tests failed"
        } else {
            Add-StepResult "linux" "PASS" $Timer.Elapsed
            Add-StepResult "coverage" $(if ($CoverageExit -eq 0) { "PASS" } else { "FAIL" }) ([TimeSpan]::Zero)
        }
    } else {
        foreach ($Step in @("linux", "coverage")) {
            Add-StepResult $Step "SKIP" ([TimeSpan]::Zero) "no WSL distro $($PlanaWslDistros.coverage.Name); $SetupHint"
        }
    }

    if ($MutationProcess) {
        Write-Host "pre_pr_check: --- mutation ---"
        $MutationProcess.WaitForExit()
        Get-Content $MutationLog, "$MutationLog.err" | Out-Host
        $Status = if ($MutationProcess.ExitCode -eq 0) { "PASS" } else { "FAIL" }
        Add-StepResult "mutation" $Status $MutationTimer.Elapsed
    } else {
        Add-StepResult "mutation" "SKIP" ([TimeSpan]::Zero) $MutationSkip
    }

    exit (Write-Summary)
} finally {
    Pop-Location
}
