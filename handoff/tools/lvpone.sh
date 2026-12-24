# lvpone.sh <sha> <old sha> <test filter> : builds <sha> for Lavapipe and runs the test with its shaders and with those of <old sha>
set -e; W=/root/plana-checks; exec 9> $W/lock; flock 9; cd $W/src
export PATH="$W/venv/bin:$PATH" VCPKG_ROOT=/root/vcpkg PLANA_ENABLE_COVERAGE=ON PLANA_REQUIRE_GPU=1 VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json CMAKE_CXX_COMPILER_LAUNCHER=ccache
git fetch --quiet --no-tags /mnt/c/PlanaEngine/.git $1; git checkout --quiet --force --detach $1
cmake --preset headless-debug -DPLANA_CLANG_TIDY_ON_COMPILE=OFF >/dev/null; cmake --build --preset headless-debug --target plana_tests 2>&1 | tail -1
run(){ build/headless-debug/bin/plana_tests "$1" 2>&1 | grep -aE "FAILED|  [0-9.]+ <|passed|failed" || true; }
echo "== new"; run "$3"; git checkout --quiet $2 -- engine/render/shaders; echo "== old"; run "$3"; git checkout --quiet --force $1; git checkout --quiet $1 -- engine/render/shaders; git status --short | head -3
