set -e
OUT=/mnt/c/PlanaEngine.worktrees/auto-exposure/scratch/g
W=/root/plana-checks; exec 9> $W/lock; flock 9
cd $W/src; export PATH="$W/venv/bin:$PATH" VCPKG_ROOT=/root/vcpkg PLANA_ENABLE_COVERAGE=ON PLANA_REQUIRE_GPU=1 VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json CMAKE_CXX_COMPILER_LAUNCHER=ccache
for h in "$@"; do
 git fetch --quiet --no-tags /mnt/c/PlanaEngine/.git $h; git checkout --quiet --force --detach $h; git clean --quiet -ffd
 cmake --preset headless-debug -DPLANA_CLANG_TIDY_ON_COMPILE=OFF >/dev/null; cmake --build --preset headless-debug 2>&1 | tail -1
 mkdir -p $OUT/$h; export PLANA_TEST_IMAGE_DIR=$OUT/$h
 CTEST_PARALLEL_LEVEL=$(($(nproc)/2)) ctest --preset headless-debug -R "Temporal anti-aliasing|Slang GPU struct|Anti-aliasing golden" 2>&1 | grep -E "Failed|tests passed" | tee $OUT/$h/result.txt || true
done
