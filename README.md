# KmodRing

A Linux kernel module with a ring buffer that a process can map and read in place. Records come from
`write()`, a timer in softirq context, or a kernel thread. One reader at a time.

Tested on Linux 6.12.122 in virtual machines with 4 CPUs: arm64 on an Apple M3, where the numbers below come
from, and x86-64 in CI. Not tested on a physical machine or any other kernel version.

How it works: [docs/design.md](docs/design.md). User interface: [one header](include/uapi/kmodring_uapi.h).

## Results

Million records per second between two CPUs, median of 5 rounds
([all ways, sizes and latencies](docs/measurements.md), [raw data](results/bench.json)):

| 1 MiB of buffer | 64 B | 256 B | 1 KiB | 4 KiB |
|---|---|---|---|---|
| Process → ring → process, `read()` | 4.0 | 3.9 | 4.3 | 2.3 |
| Process → ring → process, mapped | 4.2 | 2.3 | 1.9 | 1.7 |
| Pipe | 4.4 | 3.4 | 2.4 | 2.2 |
| Shared memory, eventfd to wake up | 4.6 | 3.2 | 22.6 | 6.2 |
| Kernel → ring, `read()` | 5.9 | 5.3 | 4.3 | 2.5 |
| Kernel → ring, `read()` of 64 | 13.7 | 10.5 | 9.0 | 3.6 |
| Kernel → ring, mapped | 17.9 | 9.0 | 20.3 | 6.3 |

- Between two processes, the ring reaches 0.7 to 1.0 times a pipe's rate when mapped and 0.9 to 1.8 times with
  `read()`: each record costs a system call. Shared memory is far faster from 1 KiB, where the reader hardly sleeps.
- For records that start in the kernel, the mapping is 2.2 times as fast as `read()` of 64 records at
  1 KiB. At 256 B it was slower.
- Waking a sleeping reader takes about 10 µs at the median, for the ring, the pipe and the eventfd alike.

## Validated

| Check | Kernel |
|---|---|
| 13 self-tests, a stress test with 12 processes, 100 load/unload cycles | stock Debian, KASAN, KCSAN |
| 5 KUnit tests | KASAN, KCSAN |
| No reports from KASAN, UBSAN, lockdep, kmemleak | KASAN |
| No data race that involves the module | KCSAN, strict |
| Three planted bugs are reported (`tests/planted.sh`) | KASAN, KCSAN |
| `W=1`, sparse, `checkpatch.pl --strict` | 6.12 headers |

Not validated: other kernels, real DMA devices (`alloc_mode=dma` only changes the allocation), CPU hotplug,
suspend, and hardware counters, which the virtual machine lacks.

## How to run

With Docker, on Apple silicon or Linux with KVM. Your own kernel stays untouched.

```sh
docker build -t kmodring-dev vm
vm/run.sh debian tests/guest.sh                    # build, boot, test
docker run --rm -v kmodring-kernels:/k -v "$PWD":/w:ro kmodring-dev /w/vm/build_kernel.sh kasan  # or kcsan
vm/run.sh kasan tests/guest.sh
```

On a Linux machine of your own: `make && sudo insmod kernel/kmodring.ko && sudo user/kmodring_reader 10 1000`.

## Limitations

- One reader, one ring.
- On arm64, KCSAN cannot see acquire and release accesses, so there it checks the slots but not the positions.

## What I learned

- A checker that finds nothing proves little until it has found something. My first KCSAN runs were clean
  because KCSAN was switched off, and the next ones because the ring never filled up.
- My first benchmark was up to 4 times too slow: the virtual machine's random generator was not seeded, which
  slows every system call. Only the single rounds gave it away.
- Zero copy did not make the ring fast between processes, because the system call was the cost.
