cd /root/plana-checks/src; export PLANA_REQUIRE_GPU=1 VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json; git rev-parse --short HEAD
T=$(find build/headless-debug -name plana_tests -type f | head -1)
for i in 1 2 3 4 5; do export PLANA_TEST_IMAGE_DIR=/mnt/c/PlanaEngine.worktrees/rays/scratch/g/rep$i; mkdir -p $PLANA_TEST_IMAGE_DIR; $T "[antialiasing][golden]" >/dev/null 2>&1; done
