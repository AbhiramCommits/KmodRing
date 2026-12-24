// SPDX-License-Identifier: GPL-2.0
/*
 * The ring itself. Producers take a lock; one consumer at a time runs beside them without one.
 *
 *   producer                              consumer
 *   write the slot                        load-acquire head
 *   store-release head          ->        read the slot
 *   load-acquire tail           <-        store-release tail
 *   overwrite the slot
 */
#include <linux/errno.h>
#include <linux/ktime.h>
#include <linux/string.h>

#include "kmodring.h"

void kmodring_ring_init(struct kmodring *ring, void *mem, u32 slot_size, u32 slot_count)
{
	ring->cons = mem;
	ring->prod = mem + PAGE_SIZE;
	ring->slots = mem + KMODRING_HEADER_PAGES * PAGE_SIZE;
	ring->slot_size = slot_size;
	ring->slot_count = slot_count;
	spin_lock_init(&ring->push_lock);
	ring->head = 0;
	ring->seq = 0;
	ring->dropped = 0;
}

static struct kmodring_record *kmodring_slot(struct kmodring *ring, u64 index)
{
	return (void *)(ring->slots + (size_t)(index & (ring->slot_count - 1)) * ring->slot_size);
}

/*
 * Publish one record. A NULL payload means zeros. Called from process and softirq context.
 * Returns -ENOSPC if the ring is full, which includes a tail that makes no sense.
 */
int kmodring_push(struct kmodring *ring, const void *payload, u32 len, u32 source)
{
	struct kmodring_record *rec;
	int ret = 0;

	if (len > kmodring_max_payload(ring))
		return -EMSGSIZE;

	spin_lock_bh(&ring->push_lock);
	/* Pairs with the consumer's store-release: it is done with the slot. */
	if (ring->head - smp_load_acquire(&ring->cons->tail) >= ring->slot_count) {
		ret = -ENOSPC;
		if (source) {
			ring->seq++;
			WRITE_ONCE(ring->dropped, ring->dropped + 1);
			WRITE_ONCE(ring->prod->dropped, ring->dropped);
		}
		goto unlock;
	}

	rec = kmodring_slot(ring, ring->head);
	rec->seq = ring->seq++;
	rec->time_ns = ktime_get_ns();
	rec->len = len;
	rec->source = source;
	if (payload)
		memcpy(rec->payload, payload, len);
	else
		memset(rec->payload, 0, len);
	/* Do not leave an older record's bytes behind the payload. */
	memset(rec->payload + len, 0, kmodring_max_payload(ring) - len);

	WRITE_ONCE(ring->head, ring->head + 1);
	/* Pairs with the consumer's load-acquire: the slot is written. */
	smp_store_release(&ring->prod->head, ring->head);
unlock:
	spin_unlock_bh(&ring->push_lock);
	return ret;
}

/* The oldest record, or NULL. The caller must be the only consumer. */
struct kmodring_record *kmodring_peek(struct kmodring *ring, u64 *tail)
{
	u64 head = smp_load_acquire(&ring->prod->head);	/* pairs with kmodring_push() */

	*tail = READ_ONCE(ring->cons->tail);
	if (head - *tail - 1 >= ring->slot_count)	/* empty, or a tail that makes no sense */
		return NULL;
	return kmodring_slot(ring, *tail);
}

void kmodring_consume(struct kmodring *ring, u64 tail)
{
	/* Pairs with the load-acquire in kmodring_push(): the slot may be reused. */
	smp_store_release(&ring->cons->tail, tail + 1);
}

/* Discard all records, and repair whatever a consumer left in tail. */
void kmodring_flush(struct kmodring *ring)
{
	spin_lock_bh(&ring->push_lock);
	smp_store_release(&ring->cons->tail, ring->head);	/* as kmodring_consume() */
	spin_unlock_bh(&ring->push_lock);
}

bool kmodring_empty(struct kmodring *ring)
{
	/* Pairs with kmodring_push(). */
	return smp_load_acquire(&ring->prod->head) == READ_ONCE(ring->cons->tail);
}
