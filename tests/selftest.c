// SPDX-License-Identifier: GPL-2.0
/* Tests of /dev/kmodring from user space. TAP output; run as root with the module loaded. */
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "kmodring.h"

static int fd;
static struct kmodring_info info;
static uint8_t slot[8192 * 64];

#define CHECK(cond) do { if (!(cond)) { \
	printf("# %s:%d: %s (errno %d: %s)\n", __func__, __LINE__, #cond, errno, strerror(errno)); \
	return false; } } while (0)

static int source(uint32_t mode, uint32_t rate, uint32_t len)
{
	struct kmodring_source s = { .mode = mode, .rate_hz = rate, .len = len };

	return ioctl(fd, KMODRING_IOC_SOURCE, &s);
}

static struct kmodring_record *pop(void)
{
	return read(fd, slot, info.slot_size) == info.slot_size ? (void *)slot : NULL;
}

static unsigned long long counter(const char *name)
{
	char path[100], buf[32] = "";
	int f;

	snprintf(path, sizeof(path), "/sys/class/misc/kmodring/%s", name);
	f = open(path, O_RDONLY);
	if (f < 0 || read(f, buf, sizeof(buf) - 1) <= 0)
		return -1ULL;
	close(f);
	return strtoull(buf, NULL, 10);
}

static bool t_node(void)
{
	struct stat st;

	CHECK(!stat("/dev/kmodring", &st));
	CHECK(S_ISCHR(st.st_mode) && (st.st_mode & 0777) == 0600 && st.st_uid == 0);
	CHECK(info.page_size == sysconf(_SC_PAGESIZE));
	CHECK(info.max_payload == info.slot_size - sizeof(struct kmodring_record));
	return true;
}

static bool t_write_read(void)
{
	char text[] = "hello";
	struct kmodring_record *r;

	CHECK(read(fd, slot, info.slot_size) < 0 && errno == EAGAIN);
	CHECK(write(fd, text, sizeof(text)) == sizeof(text));
	CHECK(read(fd, slot, info.slot_size - 1) < 0 && errno == EINVAL);
	r = pop();
	CHECK(r && r->len == sizeof(text) && r->source == 0 && !strcmp((char *)r->payload, text));
	CHECK(write(fd, slot, info.max_payload) == info.max_payload && pop());
	CHECK(write(fd, slot, info.max_payload + 1) < 0 && errno == EMSGSIZE);
	CHECK(!pop());
	return true;
}

static bool t_bad_pointers(void)
{
	void *bad = mmap(NULL, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	CHECK(write(fd, bad, 8) < 0 && errno == EFAULT);
	CHECK(!pop());
	CHECK(write(fd, "x", 1) == 1);
	CHECK(read(fd, bad, info.slot_size) < 0 && errno == EFAULT);
	CHECK(pop() && slot[sizeof(struct kmodring_record)] == 'x');	/* it was not lost */
	CHECK(ioctl(fd, KMODRING_IOC_INFO, bad) < 0 && errno == EFAULT);
	CHECK(ioctl(fd, KMODRING_IOC_SOURCE, bad) < 0 && errno == EFAULT);
	CHECK(ioctl(fd, _IO('k', 99)) < 0 && errno == ENOTTY);
	return !munmap(bad, 4096);
}

static bool t_full(void)
{
	uint32_t i;

	for (i = 0; i < info.slot_count; i++)
		CHECK(write(fd, &i, sizeof(i)) == sizeof(i));
	CHECK(write(fd, &i, sizeof(i)) < 0 && errno == EAGAIN);
	for (i = 0; i < info.slot_count; i++) {
		struct kmodring_record *r = pop();

		CHECK(r && !memcmp(r->payload, &i, sizeof(i)));
	}
	CHECK(!pop());
	return true;
}

static bool t_map_rules(void)
{
	size_t ps = info.page_size, total = 2 * ps + (size_t)info.slot_size * info.slot_count;
	int rw = PROT_READ | PROT_WRITE;
	void *p, *q;

	/* The kernel's pages can never be made writable. */
	CHECK(mmap(NULL, ps, rw, MAP_SHARED, fd, ps) == MAP_FAILED && errno == EPERM);
	CHECK(mmap(NULL, total, rw, MAP_SHARED, fd, 0) == MAP_FAILED && errno == EPERM);
	CHECK(mmap(NULL, ps, rw, MAP_PRIVATE, fd, 0) == MAP_FAILED && errno == EPERM);
	p = mmap(NULL, total, PROT_READ, MAP_SHARED, fd, 0);
	CHECK(p != MAP_FAILED);
	CHECK(mprotect(p, total, rw) < 0 && errno == EACCES);
	munmap(p, total);
	/* Nothing beyond the end. */
	total = (total + ps - 1) / ps * ps;
	CHECK(mmap(NULL, total + ps, PROT_READ, MAP_SHARED, fd, 0) == MAP_FAILED);
	CHECK(mmap(NULL, ps, PROT_READ, MAP_SHARED, fd, total) == MAP_FAILED);
	CHECK(mmap(NULL, ps, PROT_READ, MAP_SHARED, fd, (off_t)1 << 40) == MAP_FAILED);
	/* One consumer: a second one and read() are refused until it is gone. */
	p = mmap(NULL, ps, rw, MAP_SHARED, fd, 0);
	CHECK(p != MAP_FAILED);
	q = mmap(NULL, ps, rw, MAP_SHARED, fd, 0);
	CHECK(q == MAP_FAILED && errno == EBUSY);
	CHECK(read(fd, slot, info.slot_size) < 0 && errno == EBUSY);
	CHECK(ioctl(fd, KMODRING_IOC_FLUSH) < 0 && errno == EBUSY);
	munmap(p, ps);
	CHECK(read(fd, slot, info.slot_size) < 0 && errno == EAGAIN);
	return true;
}

static bool t_map_fork(void)
{
	struct kr_map m;
	pid_t pid;
	int st;

	CHECK(!kr_map(&m, fd));
	pid = fork();
	if (!pid) {
		usleep(50000);
		_exit(0);
	}
	kr_unmap(&m);
	/* The child still has the mapping. */
	CHECK(read(fd, slot, info.slot_size) < 0 && errno == EBUSY);
	waitpid(pid, &st, 0);
	CHECK(read(fd, slot, info.slot_size) < 0 && errno == EAGAIN);
	return true;
}

/* Everything that the timer source tried is either consumed or counted as dropped. */
static bool t_timer_source(void)
{
	unsigned long long dropped0 = counter("dropped"), n = 0, next = 0, gaps = 0;
	const struct kmodring_record *r;
	struct kr_map m;
	bool last = false;

	CHECK(!kr_map(&m, fd));
	CHECK(!source(KMODRING_SOURCE_TIMER, 20000, 8));
	usleep(3 * 1000000 * (info.slot_count / 20000.0));	/* overflow it */
	for (int round = 0; ; ) {
		r = kr_peek(&m);
		if (!r) {
			/* Stop after a while. One written record then shows drops at the very end. */
			if (++round == 200) {
				CHECK(!source(KMODRING_SOURCE_OFF, 0, 0));
			} else if (round > 200 && !kr_peek(&m)) {
				CHECK(!last);
				CHECK(write(fd, "last", 4) == 4);
				last = true;
			}
			usleep(1000);
			continue;
		}
		if (last) {
			gaps += r->seq - next;
			kr_consume(&m);
			break;
		}
		CHECK(r->source == 1 && r->len == 8);
		CHECK(!n || r->seq >= next);
		gaps += n ? r->seq - next : 0;
		next = r->seq + 1;
		n++;
		kr_consume(&m);
	}
	kr_unmap(&m);
	printf("# %llu records, %llu dropped\n", n, gaps);
	CHECK(gaps > 0 && n > info.slot_count);
	CHECK(gaps == counter("dropped") - dropped0);
	return true;
}

static bool t_bad_source(void)
{
	struct kmodring_source s = { .mode = KMODRING_SOURCE_TIMER, .rate_hz = 10, .reserved = 1 };

	CHECK(source(7, 0, 0) < 0 && errno == EINVAL);
	CHECK(source(KMODRING_SOURCE_TIMER, 0, 0) < 0 && errno == EINVAL);
	CHECK(source(KMODRING_SOURCE_TIMER, 100001, 0) < 0 && errno == EINVAL);
	CHECK(source(KMODRING_SOURCE_FLOOD, 0, info.max_payload + 1) < 0 && errno == EMSGSIZE);
	CHECK(ioctl(fd, KMODRING_IOC_SOURCE, &s) < 0 && errno == EINVAL);
	return true;
}

static bool t_poll(void)
{
	struct pollfd p = { .fd = fd, .events = POLLIN };
	pid_t pid;
	int st;

	CHECK(poll(&p, 1, 20) == 0);
	pid = fork();
	if (!pid) {
		usleep(30000);
		_exit(write(fd, "w", 1) != 1);
	}
	CHECK(poll(&p, 1, 5000) == 1 && p.revents == POLLIN);
	waitpid(pid, &st, 0);
	CHECK(st == 0 && pop());
	CHECK(poll(&p, 1, 0) == 0);
	return true;
}

static void on_alarm(int sig) { (void)sig; }

static bool t_signal(void)
{
	struct sigaction sa = { .sa_handler = on_alarm };	/* no SA_RESTART */
	int blocking = open("/dev/kmodring", O_RDWR);
	struct timespec a, b;

	sigaction(SIGALRM, &sa, NULL);
	clock_gettime(CLOCK_MONOTONIC, &a);
	alarm(1);
	CHECK(read(blocking, slot, info.slot_size) < 0 && errno == EINTR);
	clock_gettime(CLOCK_MONOTONIC, &b);
	CHECK(b.tv_sec - a.tv_sec <= 2);
	close(blocking);
	return true;
}

/* Tails that a broken or hostile consumer may leave. */
static bool t_hostile_tail(void)
{
	uint64_t bad[] = { ~0ULL, 1ULL << 63, 12345678, 0 };

	for (unsigned int i = 0; i < 4; i++) {
		struct kr_map m;

		CHECK(write(fd, "a", 1) == 1);
		CHECK(!kr_map(&m, fd));
		m.cons->tail = i < 3 ? bad[i] : m.prod->head + 1;
		CHECK(write(fd, "b", 1) < 0 && errno == EAGAIN);
		kr_unmap(&m);
		CHECK(write(fd, "c", 1) == 1);	/* repaired when the mapping went away */
		CHECK(pop() && slot[sizeof(struct kmodring_record)] == 'c' && !pop());
	}
	return true;
}

/* Every record of several writers arrives exactly once, spread over several readers. */
static bool t_many_processes(void)
{
	enum { WRITERS = 3, READERS = 3, EACH = 20000 };
	uint8_t *seen = mmap(NULL, WRITERS * EACH, PROT_READ | PROT_WRITE,
			     MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	pid_t w[WRITERS], r[READERS];
	int st, bad = 0;

	for (int i = 0; i < READERS; i++) {
		r[i] = fork();
		if (!r[i]) {
			int f = open("/dev/kmodring", O_RDWR);
			long last[WRITERS] = { -1, -1, -1 };

			for (;;) {
				ssize_t got = read(f, slot, info.slot_size * (i ? 8 : 1));
				if (got < 0)
					_exit(2);
				for (uint8_t *p = slot; p < slot + got; p += info.slot_size) {
					uint32_t *v = (void *)((struct kmodring_record *)p)->payload;

					if (v[0] == 99)
						_exit(p + info.slot_size != slot + got);
					if (v[0] >= WRITERS || v[1] >= EACH || (long)v[1] <= last[v[0]])
						_exit(3);
					last[v[0]] = v[1];
					__atomic_fetch_add(&seen[v[0] * EACH + v[1]], 1, __ATOMIC_RELAXED);
				}
			}
		}
	}
	for (uint32_t i = 0; i < WRITERS; i++) {
		w[i] = fork();
		if (!w[i]) {
			for (uint32_t v[2] = { i, 0 }; v[1] < EACH;) {
				if (write(fd, v, sizeof(v)) == sizeof(v))
					v[1]++;
				else if (errno != EAGAIN)
					_exit(1);
				else
					usleep(10);
			}
			_exit(0);
		}
	}
	for (int i = 0; i < WRITERS; i++) {
		waitpid(w[i], &st, 0);
		bad |= st;
	}
	for (int i = 0; i < READERS; i++) {	/* one stop record after the other */
		uint32_t stop[2] = { 99, 0 };

		CHECK(write(fd, stop, sizeof(stop)) == sizeof(stop));
		waitpid(-1, &st, 0);
		bad |= st;
	}
	CHECK(!bad);
	for (int i = 0; i < WRITERS * EACH; i++)
		CHECK(seen[i] == 1);
	return !munmap(seen, WRITERS * EACH);
}

static bool t_busy_unload(void)
{
	struct kr_map m;

	CHECK(syscall(SYS_delete_module, "kmodring", O_NONBLOCK) < 0 && errno == EWOULDBLOCK);
	/* A mapping alone also keeps the module. */
	CHECK(!kr_map(&m, fd));
	close(fd);
	CHECK(syscall(SYS_delete_module, "kmodring", O_NONBLOCK) < 0 && errno == EWOULDBLOCK);
	kr_unmap(&m);
	fd = open("/dev/kmodring", O_RDWR | O_NONBLOCK);
	CHECK(fd >= 0);
	return true;
}

int main(void)
{
	static const struct { const char *name; bool (*fn)(void); } tests[] = {
		{ "device node, permissions and info", t_node },
		{ "write and read", t_write_read },
		{ "bad pointers lose nothing", t_bad_pointers },
		{ "full ring refuses writes and keeps the order", t_full },
		{ "mapping rules", t_map_rules },
		{ "a forked mapping still counts", t_map_fork },
		{ "timer source: every gap is a counted drop", t_timer_source },
		{ "invalid source settings", t_bad_source },
		{ "poll wakes up", t_poll },
		{ "a signal interrupts a blocking read", t_signal },
		{ "invalid tails", t_hostile_tail },
		{ "3 writers and 3 readers: each record once", t_many_processes },
		{ "no unload while in use", t_busy_unload },
	};
	int n = sizeof(tests) / sizeof(tests[0]), failed = 0;

	setvbuf(stdout, NULL, _IOLBF, 0);
	fd = open("/dev/kmodring", O_RDWR | O_NONBLOCK);
	if (fd < 0 || ioctl(fd, KMODRING_IOC_INFO, &info)) {
		perror("/dev/kmodring");
		return 1;
	}
	printf("1..%d\n", n);
	for (int i = 0; i < n; i++) {
		bool ok = tests[i].fn();

		source(KMODRING_SOURCE_OFF, 0, 0);
		ioctl(fd, KMODRING_IOC_FLUSH);
		failed += !ok;
		printf("%sok %d - %s\n", ok ? "" : "not ", i + 1, tests[i].name);
	}
	return failed != 0;
}
