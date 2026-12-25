# linux.sh <sha>: builds one commit in the shared Linux clone under its lock and runs every test, pictures in scratch/g/<sha>
set -e -o pipefail
W=/root/plana-checks; exec 9> $W/lock; flock 9; h=$1; OUT=/mnt/c/PlanaEngine.worktrees/rays/scratch/g/$h
cd $W/src; export PATH="$W/venv/bin:$PATH" VCPKG_ROOT=/root/vcpkg PLANA_ENABLE_COVERAGE=ON PLANA_REQUIRE_GPU=1 VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json CMAKE_CXX_COMPILER_LAUNCHER=ccache
git cat-file -e $h^{commit} 2>/dev/null || git fetch --quiet --no-tags /mnt/c/PlanaEngine/.git $h
git checkout --quiet --detach $h; git log --oneline -1
cmake --preset headless-debug -DPLANA_CLANG_TIDY_ON_COMPILE=OFF >/dev/null; nice -n 10 cmake --build --preset headless-debug 2>&1 | tee $W/gold8.log | tail -1 || { grep -E "error:" $W/gold8.log | head; exit 4; }
mkdir -p $OUT; export PLANA_TEST_IMAGE_DIR=$OUT
CTEST_PARALLEL_LEVEL=$(($(nproc)/2)) nice -n 10 ctest --preset headless-debug 2>&1 | grep -E "Failed|tests passed" | tee $OUT/result.txt || true
