set -e
W=/root/plana-checks; exec 9> $W/lock; flock 9; cd $W/src
export PATH="$W/venv/bin:$PATH" VCPKG_ROOT=/root/vcpkg PLANA_ENABLE_COVERAGE=ON PLANA_REQUIRE_GPU=1 VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json CMAKE_CXX_COMPILER_LAUNCHER=ccache
git fetch --quiet --no-tags /mnt/c/PlanaEngine/.git $1; git checkout --quiet --force --detach $1
cmake --preset headless-debug -DPLANA_CLANG_TIDY_ON_COMPILE=OFF >/dev/null; cmake --build --preset headless-debug 2>&1 | tail -1
B=$(find build/headless-debug -name plana_tests -type f -perm -u+x | head -1); $B "$2" -s 2>&1 | grep -E "off a straight|luma GI|passed|failed|skipped|SKIP" | sort -u | tail
