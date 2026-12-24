# Measurements

Script: `tests/bench_guest.sh` with `user/kmodring_bench.c`. Data: `results/bench.json`.

- Guest: Debian's stock 6.12.122 kernel on 4 virtual CPUs of an Apple M3 (macOS Virtualization framework).
  The host has fast and slow cores and decides which ones the guest gets.
- Every way moves records of the same size and has 1 MiB of buffer. The receiver adds up each whole record.
- Throughput: 5 rounds of 0.3 s each, after 50 ms of warming up. The rounds go through all ways in turn.
- Latency: 5 rounds of 2,000 records, one every 0.5 ms, from the sender's clock reading to the receiver's.
  "Spinning" receivers never sleep. For the kernel's records it starts when the timer publishes the record.
- The shared memory ring has the same layout rules as the module's, but its sender writes it directly.
- The guest's random generator must be seeded first. Otherwise each system call takes about 1 µs longer,
  because the kernel picks a random stack offset for it. The script waits for that.

The kernel's latencies vary a lot between rounds and sizes (medians of 8 to 37 µs): its timer often has
to wake an idle CPU first. I would not draw conclusions from differences between those rows.

Million records per second, median (lowest to highest)

| | 64 B | 256 B | 1024 B | 4096 B |
|---|---|---|---|---|
| write() → ring → read(), 1 per call | 4.02 (3.95 to 4.08) | 3.91 (3.86 to 3.92) | 4.26 (4.15 to 4.37) | 2.32 (2.31 to 2.37) |
| write() → ring → read(), 64 per call | 3.77 (3.70 to 3.97) | 2.36 (2.34 to 2.41) | 2.26 (2.23 to 2.31) | 2.65 (2.54 to 2.66) |
| write() → ring → mapping | 4.17 (4.02 to 4.19) | 2.34 (2.23 to 2.35) | 1.94 (1.91 to 1.96) | 1.67 (1.66 to 1.69) |
| write() → ring → mapping, spinning | 4.97 (4.93 to 5.06) | 3.93 (3.84 to 4.03) | 2.22 (2.21 to 2.40) | 2.78 (2.74 to 2.80) |
| pipe | 4.35 (4.29 to 4.47) | 3.36 (3.32 to 3.40) | 2.35 (2.34 to 3.23) | 2.22 (2.09 to 2.23) |
| shared memory + eventfd | 4.58 (4.52 to 4.71) | 3.21 (3.15 to 3.28) | 22.57 (21.22 to 23.54) | 6.19 (6.11 to 6.23) |
| shared memory, spinning | 18.16 (16.95 to 18.39) | 9.12 (8.45 to 9.59) | 21.29 (19.15 to 22.80) | 6.19 (6.02 to 6.31) |
| kernel → ring → read(), 1 per call | 5.85 (5.81 to 6.20) | 5.34 (5.24 to 5.36) | 4.30 (4.25 to 4.32) | 2.51 (2.51 to 2.51) |
| kernel → ring → read(), 64 per call | 13.66 (13.47 to 13.84) | 10.49 (9.92 to 10.84) | 9.03 (8.60 to 9.16) | 3.58 (3.57 to 3.58) |
| kernel → ring → mapping | 17.91 (17.43 to 18.68) | 8.97 (8.11 to 9.91) | 20.32 (15.05 to 22.00) | 6.26 (6.20 to 6.35) |
| kernel → ring → mapping, spinning | 17.20 (15.50 to 20.10) | 11.30 (9.43 to 11.99) | 16.14 (13.08 to 20.90) | 6.27 (6.19 to 6.38) |

Latency in µs, median of the runs' p50

| | 64 B | 256 B | 1024 B | 4096 B |
|---|---|---|---|---|
| write() → ring → read(), 1 per call | 10.46 | 10.83 | 10.83 | 11.25 |
| write() → ring → read(), 64 per call | 10.79 | 10.67 | 11.08 | 11.33 |
| write() → ring → mapping | 10.54 | 10.54 | 10.67 | 10.96 |
| write() → ring → mapping, spinning | 0.17 | 0.25 | 0.33 | 0.38 |
| pipe | 10.54 | 10.54 | 10.58 | 10.71 |
| shared memory + eventfd | 10.38 | 10.46 | 10.42 | 10.79 |
| shared memory, spinning | 0.08 | 0.08 | 0.08 | 0.12 |
| kernel → ring → read(), 1 per call | 20.75 | 9.08 | 29.21 | 36.62 |
| kernel → ring → read(), 64 per call | 9.12 | 27.38 | 9.38 | 36.17 |
| kernel → ring → mapping | 34.38 | 24.79 | 29.71 | 7.83 |
| kernel → ring → mapping, spinning | 0.21 | 0.21 | 0.21 | 0.25 |

Latency in µs, median of the runs' p99

| | 64 B | 256 B | 1024 B | 4096 B |
|---|---|---|---|---|
| write() → ring → read(), 1 per call | 15.71 | 15.67 | 15.79 | 23.21 |
| write() → ring → read(), 64 per call | 15.62 | 15.58 | 15.79 | 16.46 |
| write() → ring → mapping | 15.75 | 15.50 | 15.83 | 15.88 |
| write() → ring → mapping, spinning | 0.38 | 0.62 | 0.75 | 1.08 |
| pipe | 15.50 | 15.67 | 15.71 | 15.50 |
| shared memory + eventfd | 15.50 | 15.46 | 15.62 | 15.88 |
| shared memory, spinning | 0.83 | 1.04 | 0.83 | 1.00 |
| kernel → ring → read(), 1 per call | 69.38 | 14.21 | 72.88 | 84.00 |
| kernel → ring → read(), 64 per call | 23.29 | 68.33 | 61.17 | 75.62 |
| kernel → ring → mapping | 73.33 | 65.46 | 65.29 | 13.50 |
| kernel → ring → mapping, spinning | 0.25 | 0.33 | 0.33 | 0.58 |

## Profile

`results/perf.txt`: samples of all CPUs by a software clock, for 256-byte records. The guest has no
hardware counters. For `write()` and `read()`, the largest busy entries are the entry into the kernel
(`el0_svc`, `invoke_syscall`) and the C library's call wrapper; `kmodring_write`, `kmodring_read` and
`kmodring_peek` follow with 16% together. The pipe spends about a third on its mutex.
