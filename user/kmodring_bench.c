// SPDX-License-Identifier: GPL-2.0
/*
 * Move records from one process to another, or from the kernel to a process, in several ways.
 * Every way moves records of the module's slot size, has room for the same number of bytes, and the
 * receiver adds up every word of a record. Prints one line of JSON per measurement.
 *
 * Usage: kmodring_bench throughput|latency WAY [milliseconds | records]
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "kmodring.h"

#define BATCH 64
#define PACE_NS 500000	/* latency: one record every 0.5 ms */

static struct kmodring_info info;
static uint32_t size;		/* bytes per record, header included */
static int dev = -1, efd, pipefd[2];
static bool spin;		/* the receiver never sleeps */
static volatile uint64_t sink;

/* A ring in ordinary shared memory with the same layout rules; an eventfd wakes the receiver. */
static struct shm {
	_Alignas(64) uint64_t head;
	_Alignas(64) uint64_t tail;
	_Alignas(64) uint32_t sleeping;
	_Alignas(64) uint8_t slots[];
} *shm;

static uint64_t now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000000000ull + t.tv_nsec;
}

static void die(const char *what)
{
	perror(what);
	exit(1);
}

static void use(const void *rec)
{
	const uint64_t *w = rec;
	uint64_t sum = 0;

	for (uint32_t i = 0; i < size / 8; i++)
		sum += w[i];
	sink += sum;
}

/* ---- senders: rec is a whole record; its time_ns is set by the caller ---- */

static void send_dev(const struct kmodring_record *rec)
{
	/* The kernel writes its own header, so the sender's time goes into the payload. */
	while (write(dev, rec->payload, size - sizeof(*rec)) < 0) {
		if (errno != EAGAIN)
			die("write");
		sched_yield();
	}
}

static void send_pipe(const struct kmodring_record *rec)
{
	for (uint32_t done = 0; done < size;) {
		ssize_t w = write(pipefd[1], (const uint8_t *)rec + done, size - done);

		if (w < 0)
			die("pipe write");
		done += w;
	}
}

static void send_shm(const struct kmodring_record *rec)
{
	uint64_t head = shm->head;

	while (head - __atomic_load_n(&shm->tail, __ATOMIC_ACQUIRE) >= info.slot_count)
		sched_yield();
	memcpy(shm->slots + (size_t)(head & (info.slot_count - 1)) * size, rec, size);
	__atomic_store_n(&shm->head, head + 1, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&shm->sleeping, __ATOMIC_SEQ_CST))
		eventfd_write(efd, 1);
}

/* ---- receivers: call got() for every record until it returns false ---- */

typedef bool (*got_fn)(const struct kmodring_record *rec);

static void recv_read(got_fn got, uint32_t batch)
{
	uint8_t *buf = aligned_alloc(4096, ((size_t)size * batch + 4095) & ~4095ul);

	for (;;) {
		ssize_t n = read(dev, buf, (size_t)size * batch);

		if (n < 0)
			die("read");
		for (uint8_t *p = buf; p < buf + n; p += size)
			if (!got((void *)p))
				return;
	}
}

static void recv_read1(got_fn got) { recv_read(got, 1); }
static void recv_readn(got_fn got) { recv_read(got, BATCH); }

static void recv_mmap(got_fn got)
{
	struct pollfd p = { .fd = dev, .events = POLLIN };
	struct kr_map m;
	int err = kr_map(&m, dev);

	if (err) {
		errno = -err;
		die("map");
	}
	for (;;) {
		const struct kmodring_record *rec = kr_peek(&m);
		bool more;

		if (!rec) {
			if (!spin)
				poll(&p, 1, -1);
			continue;
		}
		more = got(rec);
		kr_consume(&m);
		if (!more)
			break;
	}
	kr_unmap(&m);
}

static void recv_pipe(got_fn got)
{
	uint8_t *buf = aligned_alloc(4096, 8192);

	do {
		for (uint32_t done = 0; done < size;) {
			ssize_t n = read(pipefd[0], buf + done, size - done);

			if (n <= 0)
				die("pipe read");
			done += n;
		}
	} while (got((void *)buf));
}

static void recv_shm(got_fn got)
{
	uint64_t tail = 0;
	bool more = true;

	while (more) {
		if (__atomic_load_n(&shm->head, __ATOMIC_ACQUIRE) == tail) {
			eventfd_t v;

			if (spin)
				continue;
			__atomic_store_n(&shm->sleeping, 1, __ATOMIC_SEQ_CST);
			if (__atomic_load_n(&shm->head, __ATOMIC_SEQ_CST) == tail)
				eventfd_read(efd, &v);
			__atomic_store_n(&shm->sleeping, 0, __ATOMIC_RELAXED);
			continue;
		}
		more = got((void *)(shm->slots + (size_t)(tail & (info.slot_count - 1)) * size));
		__atomic_store_n(&shm->tail, ++tail, __ATOMIC_RELEASE);
	}
}

/* The first payload word is the sender's clock; the kernel source sends zeros. */
static uint64_t sent_at(const struct kmodring_record *rec)
{
	uint64_t t;

	memcpy(&t, rec->payload, 8);
	return t ? t : rec->time_ns;
}

static const struct way {
	const char *name;
	void (*send)(const struct kmodring_record *rec);	/* NULL: the kernel */
	void (*recv)(got_fn got);
	bool spin;
} ways[] = {
	{ "write_read", send_dev, recv_read1, false },
	{ "write_read64", send_dev, recv_readn, false },
	{ "write_mmap", send_dev, recv_mmap, false },
	{ "write_mmap_spin", send_dev, recv_mmap, true },
	{ "pipe", send_pipe, recv_pipe, false },
	{ "shm_eventfd", send_shm, recv_shm, false },
	{ "shm_spin", send_shm, recv_shm, true },
	{ "kernel_read", NULL, recv_read1, false },
	{ "kernel_read64", NULL, recv_readn, false },
	{ "kernel_mmap", NULL, recv_mmap, false },
	{ "kernel_mmap_spin", NULL, recv_mmap, true },
};

static uint64_t count, warm, t0, t1, limit, *samples;

static bool got_throughput(const struct kmodring_record *rec)
{
	use(rec);
	count++;
	if (count % 256)
		return true;
	t1 = now();
	if (!t0 && t1 >= warm) {	/* skip the start */
		t0 = t1;
		count = 0;
	}
	return !t0 || t1 - t0 < limit;
}

static bool got_latency(const struct kmodring_record *rec)
{
	uint64_t t = now();

	use(rec);
	if (count >= 100)		/* skip the start */
		samples[count - 100] = t - sent_at(rec);
	return ++count < limit + 100;
}

static int by_value(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;

	return (x > y) - (x < y);
}

int main(int argc, char **argv)
{
	bool latency = argc > 1 && !strcmp(argv[1], "latency");
	struct kmodring_source src = { .mode = KMODRING_SOURCE_FLOOD, .rate_hz = 1000000000 / PACE_NS };
	const struct way *w = NULL;
	struct rusage ru, ru0;
	pid_t pid = 0;

	for (size_t i = 0; argc > 2 && i < sizeof(ways) / sizeof(ways[0]); i++)
		if (!strcmp(argv[2], ways[i].name))
			w = &ways[i];
	if (!w) {
		fprintf(stderr, "usage: kmodring_bench throughput|latency WAY [ms|records]\n");
		return 2;
	}
	limit = argc > 3 ? strtoull(argv[3], NULL, 10) : latency ? 4000 : 500;
	if (!latency)
		limit *= 1000000;
	spin = w->spin;

	dev = open("/dev/kmodring", O_RDWR);
	if (dev < 0 || ioctl(dev, KMODRING_IOC_INFO, &info) || ioctl(dev, KMODRING_IOC_FLUSH))
		die("/dev/kmodring");
	size = info.slot_size;
	shm = mmap(NULL, sizeof(*shm) + (size_t)size * info.slot_count, PROT_READ | PROT_WRITE,
		   MAP_SHARED | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
	efd = eventfd(0, 0);
	if (shm == MAP_FAILED || efd < 0 || pipe(pipefd))
		die("setup");
	if (fcntl(pipefd[1], F_SETPIPE_SZ, size * info.slot_count) < 0)
		die("F_SETPIPE_SZ");
	if (latency) {
		src.mode = KMODRING_SOURCE_TIMER;
		samples = calloc(limit, 8);
	}
	src.len = info.max_payload;

	if (w->send) {
		pid = fork();
		if (!pid) {
			struct kmodring_record *rec = aligned_alloc(4096, 8192);
			uint64_t due = now() + 20000000, t;

			prctl(PR_SET_PDEATHSIG, SIGKILL);
			memset(rec, 1, 8192);
			for (;;) {
				t = now();
				if (latency) {
					if (t < due)
						continue;
					due += PACE_NS;
				}
				memcpy(rec->payload, &t, 8);
				w->send(rec);
			}
		}
	} else if (ioctl(dev, KMODRING_IOC_SOURCE, &src)) {
		die("source");
	}

	getrusage(RUSAGE_SELF, &ru0);
	warm = now() + 50000000;
	w->recv(latency ? got_latency : got_throughput);
	getrusage(RUSAGE_SELF, &ru);

	src.mode = KMODRING_SOURCE_OFF;
	ioctl(dev, KMODRING_IOC_SOURCE, &src);
	if (pid) {
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
	}
	printf("{\"test\":\"%s\",\"way\":\"%s\",\"size\":%u,\"slots\":%u,", argv[1], w->name, size,
	       info.slot_count);
	if (latency) {
		qsort(samples, limit, 8, by_value);
		printf("\"samples\":%llu,\"p50_ns\":%llu,\"p99_ns\":%llu,\"max_ns\":%llu}\n",
		       (unsigned long long)limit, (unsigned long long)samples[limit / 2],
		       (unsigned long long)samples[limit * 99 / 100],
		       (unsigned long long)samples[limit - 1]);
	} else {
		double s = (t1 - t0) / 1e9;

		printf("\"records\":%llu,\"seconds\":%.3f,\"records_per_s\":%.0f,"
		       "\"receiver_user_s\":%.3f,\"receiver_system_s\":%.3f}\n",
		       (unsigned long long)count, s, count / s,
		       ru.ru_utime.tv_sec - ru0.ru_utime.tv_sec +
		       (ru.ru_utime.tv_usec - ru0.ru_utime.tv_usec) / 1e6,
		       ru.ru_stime.tv_sec - ru0.ru_stime.tv_sec +
		       (ru.ru_stime.tv_usec - ru0.ru_stime.tv_usec) / 1e6);
	}
	return 0;
}
