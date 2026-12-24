// SPDX-License-Identifier: GPL-2.0
/* Example: print records from the ring in place. Usage: kmodring_reader [records] [timer Hz] */
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kmodring.h"

int main(int argc, char **argv)
{
	long left = argc > 1 ? atol(argv[1]) : 10;
	struct kmodring_source src = { .mode = KMODRING_SOURCE_TIMER, .len = 16 };
	int fd = open("/dev/kmodring", O_RDWR);
	struct kr_map map;
	int err;

	if (fd < 0) {
		perror("/dev/kmodring");
		return 1;
	}
	if (argc > 2) {
		src.rate_hz = atoi(argv[2]);
		if (ioctl(fd, KMODRING_IOC_SOURCE, &src)) {
			perror("start the timer source");
			return 1;
		}
	}
	err = kr_map(&map, fd);
	if (err) {
		fprintf(stderr, "map: %s\n", strerror(-err));
		return 1;
	}
	while (left > 0) {
		const struct kmodring_record *rec = kr_peek(&map);

		if (!rec) {
			struct pollfd p = { .fd = fd, .events = POLLIN };

			poll(&p, 1, -1);
			continue;
		}
		printf("seq %llu, %u bytes, source %u, at %llu ns\n", (unsigned long long)rec->seq,
		       rec->len, rec->source, (unsigned long long)rec->time_ns);
		kr_consume(&map);
		left--;
	}
	src.mode = KMODRING_SOURCE_OFF;
	if (argc > 2)
		ioctl(fd, KMODRING_IOC_SOURCE, &src);
	return 0;
}
