#!/usr/bin/env bash
# The Linux-only CI checks, run on a PC inside the WSL distros scripts/setup_wsl_checks.ps1 makes; the linux-tidy,
# linux, coverage and mutation steps of scripts/pre_pr_check.ps1 call it. Each step runs the CI job's own script and
# preset on the CI job's Ubuntu release, so the thresholds, the lines counted and the Lavapipe golden images are CI's:
#   tidy      distro plana-linux: Linux headless-debug clang-tidy jobs, on the changed files only
#   coverage  distro plana-linux (Ubuntu 26.04, GCC 15, Mesa 26 like ubuntu-latest): Linux headless-debug build job,
#             scripts/ci/coverage.sh
#   mutation  distro plana-mutation (Ubuntu 24.04, Clang 19, Mull 0.39 like the Mutation job):
#             scripts/ci/mutation_changed_lines.py
#
# The commit is checked out in one clone on the distro's own file system (~/plana-checks/src): it builds many times
# faster there than under /mnt/c, and one fixed path lets a run from any worktree reuse the previous run's build.
# Runs from several worktrees take turns (flock). Only committed changes are checked: the clone fetches the commit.
#
#   wsl_checks.sh setup <coverage|mutation>                     # once per distro, as root: packages, vcpkg, venv
#   wsl_checks.sh tidy <git dir> <head commit> <base commit>
#       GCC headless-debug build (the coverage step's build directory and settings, so the two share one build), then
#       clang-tidy on the files changed since <base> with GCC's compile commands (scripts/check_changed_files.py,
#       CI's pinned clang-tidy and config): the Linux clang-tidy jobs' findings that MSVC's compile commands do not
#       show (libstdc++: unchecked std::optional access, use after move). Exits 3 when the build fails.
#   wsl_checks.sh coverage <git dir> <head commit> <base commit>
#       GCC headless-debug with gcov (PLANA_ENABLE_COVERAGE), the full CTest suite on Lavapipe, then changed-line
#       coverage. Exits 3 when the build or a test fails (coverage is then not measured, as in CI).
#   wsl_checks.sh mutation <git dir> <head commit> <base commit>
#       Clang 19 + Mull headless-mutation build of plana_tests, then mull-runner on the changed lines.
set -euo pipefail

WORK="${HOME}/plana-checks"
SOURCE="${WORK}/src"
VENV="${WORK}/venv"
export VCPKG_ROOT="${HOME}/vcpkg"
# The CMake of the CI runner images (the Linux build job prints it in "Read vcpkg toolchain").
CMAKE_VERSION=4.5.1
LAVAPIPE_ICD=/usr/share/vulkan/icd.d/lvp_icd.json

setup() {
    local step="$1"
    export DEBIAN_FRONTEND=noninteractive
    apt-get update
    # The CI job's packages, then what the runners already have (compilers, git, Python venv; ccache in place of the
    # build job's sccache).
    apt-get install -y --no-install-recommends build-essential git ca-certificates python3-venv ninja-build pkg-config         curl zip unzip tar libvulkan1 libxcb1-dev libx11-dev libx11-xcb-dev libxrandr-dev libwayland-dev
    case "${step}" in
        coverage)
            apt-get install -y --no-install-recommends mesa-vulkan-drivers ccache
            ;;
        mutation)
            # Mull comes from the Mull project's package repository, as in CI.
            if ! dpkg -s mull-19 > /dev/null 2>&1; then
                curl -1sLf 'https://dl.cloudsmith.io/public/mull-project/mull-stable/setup.deb.sh' | bash
            fi
            # The same pinned Mull versions as CI (.github/workflows/ci.yml).
            apt-get install -y --no-install-recommends clang-19 libclang-rt-19-dev llvm-19 mull-19=0.39.1 mull=0.39.1 gdb
            mull-runner --version
            ;;
        *)
            echo "wsl_checks: setup takes coverage or mutation" >&2
            return 2
            ;;
    esac
    # The PC's repository lives under /mnt/c, owned by another user as WSL sees it.
    git config --global --add safe.directory '*'
    if [ ! -x "${VENV}/bin/python3" ]; then
        python3 -m venv "${VENV}"
    fi
    "${VENV}/bin/python3" -m pip install --quiet "cmake==${CMAKE_VERSION}"
    if [ ! -d "${VCPKG_ROOT}/.git" ]; then
        git clone --quiet https://github.com/microsoft/vcpkg.git "${VCPKG_ROOT}"
    else
        git -C "${VCPKG_ROOT}" pull --quiet --ff-only
    fi
    "${VCPKG_ROOT}/bootstrap-vcpkg.sh" -disableMetrics
    echo "wsl_checks: ${step} setup done"
}

# Checks out <head> in the clone; the lock is held until the step's process ends.
checkout() {
    local git_dir="$1" head="$2" base="$3"
    mkdir -p "${WORK}"
    exec 9> "${WORK}/lock"
    if ! flock -n 9; then
        echo "wsl_checks: another worktree's check is running; waiting for it."
        flock 9
    fi
    if [ ! -d "${SOURCE}/.git" ]; then
        git init --quiet "${SOURCE}"
    fi
    cd "${SOURCE}"
    git fetch --quiet --no-tags "${git_dir}" "${head}" "${base}"
    git checkout --quiet --force --detach "${head}"
    # Untracked files an earlier commit left; the ignored build/ directories stay.
    git clean --quiet -ffd
    export PATH="${VENV}/bin:${PATH}"
    echo "wsl_checks: checked out $(git log -1 --format='%h %s'), base $(git log -1 --format=%h "${base}")"
}

# The Linux headless-debug build job's environment (.github/workflows/ci.yml), on Lavapipe only (WSL also has a
# Direct3D 12 based Vulkan driver). The tidy and coverage steps both use it, so they share one build directory.
linux_build_environment() {
    export PLANA_ENABLE_COVERAGE=ON PLANA_REQUIRE_GPU=1 VK_DRIVER_FILES="${LAVAPIPE_ICD}"
    export CMAKE_CXX_COMPILER_LAUNCHER=ccache
}

tidy() {
    local base="$1"
    linux_build_environment
    # The build writes the generated headers the changed files may include.
    if ! cmake --preset headless-debug -DPLANA_CLANG_TIDY_ON_COMPILE=OFF ||
        ! cmake --build --preset headless-debug; then
        echo "wsl_checks: the Linux headless-debug build failed; clang-tidy did not run." >&2
        return 3
    fi
    python3 -B scripts/check_changed_files.py --step tidy --base "${base}" --build-directory build/headless-debug
}

coverage() {
    local base="$1"
    linux_build_environment
    export CTEST_PARALLEL_LEVEL="${CTEST_PARALLEL_LEVEL:-$(($(nproc) / 2))}"
    # Counts of an earlier run would add lines this commit's tests never run.
    if [ -d build/headless-debug ]; then
        find build/headless-debug -name '*.gcda' -delete
    fi
    if ! cmake --preset headless-debug -DPLANA_CLANG_TIDY_ON_COMPILE=OFF ||
        ! cmake --build --preset headless-debug ||
        ! ctest --preset headless-debug; then
        echo "wsl_checks: the Linux headless-debug build or its tests failed; changed-line coverage is not measured." >&2
        return 3
    fi
    bash scripts/ci/coverage.sh build/headless-debug "${base}"
}

mutation() {
    local base="$1"
    export CC=clang-19 CXX=clang++-19
    # Mull plants mutants as it compiles, on the lines mull.yml names, which ninja does not see: touch the files that
    # held mutants in the last run and the ones that get them now, so every object holding mutants is compiled again.
    python3 - "${base}" << 'EOF'
import sys
from pathlib import Path

sys.path.insert(0, "scripts/ci")
import mutation_changed_lines

record = Path("build/headless-mutation/plana_mutated_files.txt")
previous = record.read_text(encoding="utf-8").split() if record.exists() else []
current = mutation_changed_lines.changed_files(sys.argv[1])
for name in sorted(set(previous) | set(current)):
    if Path(name).exists():
        Path(name).touch()
record.parent.mkdir(parents=True, exist_ok=True)
record.write_text("\n".join(current) + "\n", encoding="utf-8")
EOF
    python3 scripts/ci/mutation_changed_lines.py run build/headless-mutation "${base}"
}

# wsl.exe starts in the PC's worktree, whose .git file names a Windows path git cannot follow here.
cd "${HOME}"
case "${1:-}" in
    setup)
        setup "${2:-}"
        ;;
    tidy | coverage | mutation)
        if [ "$#" -ne 4 ]; then
            sed -n '2,/^set -euo/p' "$0" >&2
            exit 2
        fi
        checkout "$2" "$3" "$4"
        "$1" "$4"
        ;;
    *)
        sed -n '2,/^set -euo/p' "$0" >&2
        exit 2
        ;;
esac
