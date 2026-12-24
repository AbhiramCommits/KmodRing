/* SPDX-License-Identifier: GPL-2.0 */
/* User-space side of the ring: map it and consume records in place. One consumer only. */
#ifndef KMODRING_USER_H
#define KMODRING_USER_H

#include <errno.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include "kmodring_uapi.h"

struct kr_map {
	struct kmodring_info info;
	struct kmodring_consumer *cons;
	const struct kmodring_producer *prod;
	const uint8_t *slots;
	size_t shared_bytes;
	uint64_t tail, head;
};

static inline void kr_unmap(struct kr_map *m)
{
	munmap(m->cons, m->info.page_size);
	munmap((void *)m->prod, m->shared_bytes);
}

/* Returns 0 or -errno. -EBUSY: somebody else is consuming. */
static inline int kr_map(struct kr_map *m, int fd)
{
	void *p;

	if (ioctl(fd, KMODRING_IOC_INFO, &m->info))
		return -errno;
	m->shared_bytes = m->info.page_size + (size_t)m->info.slot_size * m->info.slot_count;
	p = mmap(NULL, m->shared_bytes, PROT_READ, MAP_SHARED, fd, m->info.page_size);
	if (p == MAP_FAILED)
		return -errno;
	m->prod = p;
	m->slots = (const uint8_t *)p + m->info.page_size;
	p = mmap(NULL, m->info.page_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (p == MAP_FAILED) {
		int err = errno;

		munmap((void *)m->prod, m->shared_bytes);
		return -err;
	}
	m->cons = p;
	m->tail = __atomic_load_n(&m->cons->tail, __ATOMIC_RELAXED);
	m->head = m->tail;
	return 0;
}

/* The oldest record, or NULL. It stays valid until kr_consume(). */
static inline const struct kmodring_record *kr_peek(struct kr_map *m)
{
	if (m->tail == m->head) {
		m->head = __atomic_load_n(&m->prod->head, __ATOMIC_ACQUIRE);
		if (m->tail == m->head)
			return NULL;
	}
	return (const void *)(m->slots +
			      (size_t)(m->tail & (m->info.slot_count - 1)) * m->info.slot_size);
}

static inline void kr_consume(struct kr_map *m)
{
	__atomic_store_n(&m->cons->tail, ++m->tail, __ATOMIC_RELEASE);
}

#endif
