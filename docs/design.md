# Design

| File | Content |
|---|---|
| `include/uapi/kmodring_uapi.h` | Layout of the mapping, records, ioctls |
| `kernel/kmodring_ring.c` | The ring; also compiled into the KUnit tests |
| `kernel/kmodring_main.c` | Device, `read`, `write`, `poll`, `mmap`, the timer and thread that add records |
| `user/kmodring.h` | Reader for the mapping |

## Positions

`head` counts published records and `tail` consumed ones. Both only grow; the slot is `position & (count - 1)`.

```
writer (holds push_lock)             reader
  load-acquire tail: room?             load-acquire head: a record?
  fill the slot                        read the slot
  store-release head                   store-release tail
```

The writers keep their own copy of `head`. The one in the mapping is only an announcement, so nothing in
user space can change where the kernel writes.

## What the reader is not trusted with

A process can write page 0, so `tail` may hold anything.

- Writer: `head - tail >= count` means full. A tail in the future wraps around to a huge difference, so
  nonsense also reads as full. Writing stops until the position is repaired.
- `read()`: accepts a tail only if it lies between 1 and `count` behind `head`.
- A tail moved back by less than `count` passes. That reader sees old records of the ring again, which it
  could read in its mapping anyway.
- When the writable mapping goes away or on `KMODRING_IOC_FLUSH`, a tail out of range is repaired.
- The kernel zeroes the rest of a slot behind the payload, so no older bytes show.

## One reader at a time

`dev.consumers` is -1 while a writable mapping exists and otherwise counts callers inside `read()`. Each side
gets `EBUSY` while the other is active. A counter instead of a mutex, because `mmap()` runs with the
process's memory map locked and `read()` may fault on user memory: a mutex would be taken in both orders and
could deadlock. A forked copy of the mapping counts as well.

## Mapping rules

- Page 0 can be mapped writable on its own. Any mapping that includes a later page must be read-only, and
  `VM_MAYWRITE` is cleared so that `mprotect()` cannot change that.
- A writable mapping must be shared. No mapping may reach beyond the ring.

## Records from the kernel

- Timer: an hrtimer in softirq context, 1 to 100,000 per second. If the ring is full, the record is dropped
  and counted, and its sequence number is skipped.
- Thread: adds records as fast as possible and waits when the ring is full.

## Checking the checkers

`vm/run.sh` fails if the log contains a report. `vm/reports.awk` decides what counts: strict KCSAN also finds
many races inside the kernel, so only those count where the module makes one of the two accesses.
`tests/guest.sh` fails if KASAN or KCSAN is built in but not active, and `tests/planted.sh` checks that they
find an overflow, a slot released too early, and writers without a lock.
