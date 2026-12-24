/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _KMODRING_H
#define _KMODRING_H

#include <linux/mm.h>
#include <linux/spinlock.h>
#include <linux/types.h>

#include "kmodring_uapi.h"

/*
 * The kernel's side of the ring. User space can write the consumer page at any time, so
 * everything that the kernel relies on is kept here and only copied to the shared pages.
 */
struct kmodring {
	struct kmodring_consumer *cons;	/* shared, writable by user space */
	struct kmodring_producer *prod;	/* shared, read-only for user space */
	u8 *slots;			/* shared, read-only for user space */
	u32 slot_size;
	u32 slot_count;			/* a power of two */

	spinlock_t push_lock;		/* protects the fields below and the slots being written */
	u64 head;
	u64 seq;
	u64 dropped;
};

#define KMODRING_HEADER_PAGES 2

static inline size_t kmodring_bytes(u32 slot_size, u32 slot_count)
{
	return KMODRING_HEADER_PAGES * PAGE_SIZE + PAGE_ALIGN((size_t)slot_size * slot_count);
}

static inline u32 kmodring_max_payload(const struct kmodring *ring)
{
	return ring->slot_size - sizeof(struct kmodring_record);
}

void kmodring_ring_init(struct kmodring *ring, void *mem, u32 slot_size, u32 slot_count);
int kmodring_push(struct kmodring *ring, const void *payload, u32 len, u32 source);
struct kmodring_record *kmodring_peek(struct kmodring *ring, u64 *tail);
void kmodring_consume(struct kmodring *ring, u64 tail);
void kmodring_flush(struct kmodring *ring);
bool kmodring_empty(struct kmodring *ring);

#endif /* _KMODRING_H */
