# Runs in the guest (PERF=1 vm/run.sh debian tests/perf_guest.sh): where the time goes, by a clock
# that samples every CPU, for three ways of moving 256-byte records.
export HOME=/tmp
echo -1 > /proc/sys/kernel/perf_event_paranoid; echo 0 > /proc/sys/kernel/kptr_restrict
insmod /kmodring.ko slot_size=256 slot_count=4096 || exit 1
perf stat -e cycles,instructions kmodring_bench throughput write_read 200 2>&1 | grep -E "cycles|instr"
for way in write_read pipe kernel_mmap; do
  echo "== $way"
  perf record -q -e cpu-clock -F 5000 -a -o /tmp/p kmodring_bench throughput $way 1500 || exit 1
  perf report -i /tmp/p --stdio --no-children -g none --sort sym 2>/dev/null | grep -E "^ +[0-9]" | head -12
done
rmmod kmodring
