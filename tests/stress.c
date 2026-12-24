// SPDX-License-Identifier: GPL-2.0
/*
 * Many processes misuse /dev/kmodring at once, for a debug kernel to watch. Records are checked
 * where that is possible; a kernel report in the log is what this is really about.
 * Usage: stress [seconds]
 */
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "kmodring.h"

static struct { uint64_t writes, reads, maps, tails, forks, sources, flushes, signals, unloads, wrong; } *n;
static struct kmodring_info info;
static uint8_t buf[8192 * 16];
static unsigned int seed;

#define ADD(field) __atomic_fetch_add(&n->field, 1, __ATOMIC_RELAXED)

static void on_signal(int sig) { (void)sig; }

static void writer(int fd)
{
	uint32_t len = rand_r(&seed) % (info.max_payload + 1);

	memset(buf, len, len);
	if (write(fd, buf, len) == (ssize_t)len)
		ADD(writes);
	else
		usleep(rand_r(&seed) % 50);
}

static void reader(int fd)
{
	ssize_t got = read(fd, buf, info.slot_size * (1 + rand_r(&seed) % 16));

	if (got < 0)	/* EBUSY or a signal */
		usleep(rand_r(&seed) % 50);
	for (uint8_t *p = buf; p < buf + got; p += info.slot_size) {
		struct kmodring_record *r = (void *)p;
		uint8_t want = r->source ? 0 : r->len;

		for (uint32_t i = 0; r->len <= info.max_payload && i < info.max_payload; i++)
			if (r->payload[i] != (i < r->len ? want : 0)) {
				ADD(wrong);
				break;
			}
		if (r->len > info.max_payload)
			ADD(wrong);
		ADD(reads);
	}
}

static void mapper(int fd)
{
	struct kr_map m;
	int st;

	if (kr_map(&m, fd)) {
		usleep(rand_r(&seed) % 200);
		return;
	}
	ADD(maps);
	for (int i = rand_r(&seed) % 2000; i > 0; i--)
		if (kr_peek(&m))
			kr_consume(&m);
	if (rand_r(&seed) % 4 == 0) {
		pid_t pid = fork();

		if (!pid) {
			__atomic_store_n(&m.cons->tail, m.prod->head - 1, __ATOMIC_RELEASE);
			_exit(0);
		}
		ADD(forks);
		while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
			;
	}
	if (rand_r(&seed) % 2) {	/* leave nonsense behind */
		uint64_t bad = ((uint64_t)rand_r(&seed) << 40) ^ rand_r(&seed);

		__atomic_store_n(&m.cons->tail, bad, __ATOMIC_RELEASE);
		ADD(tails);
	}
	kr_unmap(&m);
	usleep(rand_r(&seed) % 500);
}

static void poller(int fd)
{
	struct pollfd p = { .fd = fd, .events = POLLIN };

	poll(&p, 1, rand_r(&seed) % 5);
}

static void controller(int fd)
{
	struct kmodring_source s = { .mode = rand_r(&seed) % 3, .rate_hz = 1 + rand_r(&seed) % 100000,
				     .len = rand_r(&seed) % (info.max_payload + 1) };

	if (!ioctl(fd, KMODRING_IOC_SOURCE, &s))
		ADD(sources);
	usleep(rand_r(&seed) % 3000);
	if (!ioctl(fd, KMODRING_IOC_FLUSH))
		ADD(flushes);
}

static void opener(int fd)
{
	int again = open("/dev/kmodring", O_RDWR);

	(void)fd;
	if (syscall(SYS_delete_module, "kmodring", O_NONBLOCK) == 0)
		ADD(wrong);	/* it is in use */
	ADD(unloads);
	close(again);
	usleep(200);
}

int main(int argc, char **argv)
{
	static void (*const roles[])(int) = { writer, writer, writer, reader, reader, reader,
					      mapper, mapper, poller, controller, controller, opener };
	enum { N = sizeof(roles) / sizeof(roles[0]) };
	struct sigaction sa = { .sa_handler = on_signal };
	time_t end = time(NULL) + (argc > 1 ? atoi(argv[1]) : 30);
	pid_t pid[N];
	int st, failed = 0;

	n = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	sigaction(SIGUSR1, &sa, NULL);
	for (int i = 0; i < N; i++) {
		pid[i] = fork();
		if (!pid[i]) {
			int fd = open("/dev/kmodring", O_RDWR);

			seed = i + 1;
			if (fd < 0 || ioctl(fd, KMODRING_IOC_INFO, &info))
				_exit(1);
			while (time(NULL) < end)
				roles[i](fd);
			_exit(0);
		}
	}
	/* Interrupt everybody all the time, which also ends blocking reads at the end. */
	for (int alive = N; alive;) {
		usleep(300);
		for (int i = 0; i < N; i++) {
			if (pid[i] && waitpid(pid[i], &st, WNOHANG) == pid[i]) {
				failed |= st;
				pid[i] = 0;
				alive--;
			} else if (pid[i] && rand() % 4 == 0) {
				kill(pid[i], SIGUSR1);
				ADD(signals);
			}
		}
	}
	printf("stress: %llu writes, %llu reads, %llu mappings, %llu invalid tails, %llu forks, "
	       "%llu source changes, %llu flushes, %llu signals, %llu unload attempts, %llu wrong\n",
	       (unsigned long long)n->writes, (unsigned long long)n->reads,
	       (unsigned long long)n->maps, (unsigned long long)n->tails,
	       (unsigned long long)n->forks, (unsigned long long)n->sources,
	       (unsigned long long)n->flushes, (unsigned long long)n->signals,
	       (unsigned long long)n->unloads, (unsigned long long)n->wrong);
	return failed || n->wrong || !n->writes || !n->reads || !n->maps;
}
