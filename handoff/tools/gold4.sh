W=/root/plana-checks; exec 9> $W/lock; flock 9; cd $W/src; export PATH="$W/venv/bin:$PATH" PLANA_REQUIRE_GPU=1 VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json
git fetch --quiet --no-tags /mnt/c/PlanaEngine/.git $1; git checkout --quiet --force --detach $1; git log --oneline -1
nice -n 10 ctest --preset headless-debug -j 4 -R "[Gg]olden" 2>&1 | grep -vi gcov | tail -14
