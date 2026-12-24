# Runs in the guest: load the module in every mode, run the tests, unload it.
# Usage: guest.sh [stress seconds per mode] [load/unload cycles]
seconds=${1:-5} cycles=${2:-100} bad=0
fail() { echo "FAILED: $*"; bad=1; }

# A checker that is built in but switched off would find nothing.
if grep -q " __tsan_read1$" /proc/kallsyms; then
  dmesg | grep "kcsan: " | head -4
  dmesg | grep -q "kcsan: enabled early" || fail "KCSAN is off"
fi
if grep -q " __asan_load1$" /proc/kallsyms; then
  dmesg | grep "kasan: " | head -2
  dmesg | grep -q "KernelAddressSanitizer initialized" || fail "KASAN is off"
fi

if [ -f /kmodring_kunit.ko ]; then
  insmod /kmodring_kunit.ko || fail "load the KUnit tests"
  dmesg | grep -q "\] ok 1 kmodring$" || fail "KUnit"
  rmmod kmodring_kunit
fi

for args in "slot_size=100" "slot_count=3" "slot_size=32" "slot_count=131072" "alloc_mode=none"; do
  insmod /kmodring.ko $args 2>/dev/null && { fail "loaded with $args"; rmmod kmodring; }
done

for args in "" "alloc_mode=dma" "slot_size=64 slot_count=2048" "slot_size=8192 slot_count=16 alloc_mode=dma" \
  "slot_size=4096 slot_count=4"; do
  echo "== module arguments: ${args:-default}"
  insmod /kmodring.ko $args || { fail "load"; continue; }
  selftest || fail "self-tests"
  stress "$seconds" || fail "stress"
  rmmod kmodring || fail "unload"
  [ -e /dev/kmodring ] && fail "device node left behind"
done

i=0
while [ $i -lt "$cycles" ]; do
  mode=pages; [ $((i % 2)) = 1 ] && mode=dma
  insmod /kmodring.ko alloc_mode=$mode && { [ $((i % 5)) = 0 ] && kmodring_reader 2 5000 > /dev/null; rmmod kmodring; } || fail "cycle $i"
  i=$((i + 1))
done
echo "load/unload: $i cycles"

if [ -e /sys/kernel/debug/kmemleak ]; then
  sleep 6
  echo scan > /sys/kernel/debug/kmemleak; sleep 6; echo scan > /sys/kernel/debug/kmemleak
  leaks=$(grep -c "unreferenced object" /sys/kernel/debug/kmemleak)
  echo "kmemleak: $leaks unreferenced objects"
  [ "$leaks" = 0 ] || { cat /sys/kernel/debug/kmemleak | head -60; bad=1; }
fi
exit $bad
