cd /root/plana-checks/src; exec 9> /root/plana-checks/lock; flock 9; S=/mnt/c/PlanaEngine.worktrees/rays/scratch
export PATH="/root/plana-checks/venv/bin:$PATH" VCPKG_ROOT=/root/vcpkg PLANA_REQUIRE_GPU=1 VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json CMAKE_CXX_COMPILER_LAUNCHER=ccache
cp $S/taatest_probe.cpp tests/render/TestTemporalAntiAliasing.cpp; nice -n 10 cmake --build --preset headless-debug 2>&1 | tail -1
B=$(find build/headless-debug -name plana_tests -type f -perm -u+x | head -1); N="Temporal anti-aliasing keeps fine detail and clean edges in motion"
echo SOFT NEW; $B "$N" 2>&1 | grep -E " fine |FAILED"
cp $S/pbr_old.slang engine/render/shaders/PbrLit.slang; echo SOFT OLD; $B "$N" 2>&1 | grep -E " fine |FAILED"
