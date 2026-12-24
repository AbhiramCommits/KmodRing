# Runs in the guest: every way of moving records, at four sizes, in rounds. The ring, the pipe and
# the shared memory all hold 1 MiB.
# Usage: bench_guest.sh [rounds] [throughput ms] [latency records]
rounds=${1:-5} ms=${2:-300} records=${3:-2000}
ways="write_read write_read64 write_mmap write_mmap_spin pipe shm_eventfd shm_spin kernel_read kernel_read64 kernel_mmap kernel_mmap_spin"
i=0
until dmesg | grep -q "crng init done"; do # see vm/pack.sh
  i=$((i + 1)); [ $i -gt 30 ] && { echo "random generator not seeded"; exit 1; }
  sleep 1
done
r=0
while [ $r -lt "$rounds" ]; do
  for size in 64 256 1024 4096; do
    insmod /kmodring.ko slot_size=$size slot_count=$((1048576 / size)) || exit 1
    for way in $ways; do
      kmodring_bench throughput $way "$ms" || exit 1
      kmodring_bench latency $way "$records" || exit 1
    done
    rmmod kmodring || exit 1
  done
  r=$((r + 1))
done
