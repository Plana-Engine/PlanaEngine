cd /root/plana-checks/src; exec 9> /root/plana-checks/lock; flock 9
export PLANA_REQUIRE_GPU=1 VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json
B=$(find build/headless-debug -name plana_tests -type f -perm -u+x | head -1); time nice -n 10 $B "$1" 2>&1 | grep -vi gcov | tail -40
