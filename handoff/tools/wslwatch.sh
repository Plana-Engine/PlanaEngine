O=/mnt/c/PlanaEngine.worktrees/rays/scratch/wslwatch.log; : > $O
journalctl -f -n 0 --no-pager >> $O & dmesg -w | tail -n +2000 >> $O &
while sleep 5; do echo "$(date +%T) $(free -m | awk 'NR==2{print $3" used "$7" avail"}') load $(cut -d' ' -f1 /proc/loadavg) tests $(pgrep -c plana_tests)" >> $O; sync; done
