// SPDX-License-Identifier: GPL-2.0
/* KUnit tests of the ring. They include it, so that nothing has to be exported for them. */
#include <kunit/test.h>
#include <linux/module.h>
#include <linux/slab.h>

#include "kmodring_ring.c"

#define SLOT_SIZE 64
#define SLOTS 8

static int ring_test_init(struct kunit *test)
{
	struct kmodring *ring = kunit_kzalloc(test, sizeof(*ring), GFP_KERNEL);
	void *mem = kunit_kzalloc(test, kmodring_bytes(SLOT_SIZE, SLOTS), GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, ring);
	KUNIT_ASSERT_NOT_NULL(test, mem);
	kmodring_ring_init(ring, mem, SLOT_SIZE, SLOTS);
	test->priv = ring;
	return 0;
}

static void expect_pop(struct kunit *test, u64 seq, u8 value)
{
	struct kmodring *ring = test->priv;
	struct kmodring_record *rec;
	u64 tail;

	rec = kmodring_peek(ring, &tail);
	KUNIT_ASSERT_NOT_NULL(test, rec);
	KUNIT_EXPECT_EQ(test, rec->seq, seq);
	KUNIT_EXPECT_EQ(test, rec->len, 1);
	KUNIT_EXPECT_EQ(test, rec->payload[0], value);
	kmodring_consume(ring, tail);
}

static void test_empty(struct kunit *test)
{
	struct kmodring *ring = test->priv;
	u64 tail;

	KUNIT_EXPECT_TRUE(test, kmodring_empty(ring));
	KUNIT_EXPECT_NULL(test, kmodring_peek(ring, &tail));
}

static void test_order_across_wraps(struct kunit *test)
{
	struct kmodring *ring = test->priv;
	unsigned int pushed = 0, popped = 0;

	/* Five in, five out: every round starts at another slot. */
	while (popped < 10 * SLOTS) {
		for (int i = 0; i < 5; i++, pushed++) {
			u8 value = pushed;

			KUNIT_ASSERT_EQ(test, kmodring_push(ring, &value, 1, 0), 0);
		}
		for (int i = 0; i < 5; i++, popped++)
			expect_pop(test, popped, popped);
	}
	KUNIT_EXPECT_TRUE(test, kmodring_empty(ring));
}

static void test_full(struct kunit *test)
{
	struct kmodring *ring = test->priv;
	u8 value;

	for (value = 0; value < SLOTS; value++)
		KUNIT_ASSERT_EQ(test, kmodring_push(ring, &value, 1, 0), 0);
	/* A writer is told and nothing is counted; the kernel source leaves a gap in seq. */
	KUNIT_EXPECT_EQ(test, kmodring_push(ring, &value, 1, 0), -ENOSPC);
	KUNIT_EXPECT_EQ(test, ring->prod->dropped, 0);
	KUNIT_EXPECT_EQ(test, kmodring_push(ring, &value, 1, 1), -ENOSPC);
	KUNIT_EXPECT_EQ(test, ring->prod->dropped, 1);

	expect_pop(test, 0, 0);
	KUNIT_EXPECT_EQ(test, kmodring_push(ring, &value, 1, 1), 0);
	for (value = 1; value < SLOTS; value++)
		expect_pop(test, value, value);
	expect_pop(test, SLOTS + 1, SLOTS);
}

static void test_payload_size(struct kunit *test)
{
	struct kmodring *ring = test->priv;
	struct kmodring_record *rec;
	u8 ones[SLOT_SIZE];
	u64 tail;

	memset(ones, 0xff, sizeof(ones));
	KUNIT_EXPECT_EQ(test, kmodring_push(ring, ones, kmodring_max_payload(ring) + 1, 0),
			-EMSGSIZE);
	/* Fill every slot, then check that a short record does not show the old bytes. */
	for (int i = 0; i < SLOTS; i++)
		KUNIT_ASSERT_EQ(test, kmodring_push(ring, ones, kmodring_max_payload(ring), 0), 0);
	kmodring_flush(ring);
	KUNIT_ASSERT_EQ(test, kmodring_push(ring, ones, 3, 0), 0);
	rec = kmodring_peek(ring, &tail);
	KUNIT_ASSERT_NOT_NULL(test, rec);
	KUNIT_EXPECT_EQ(test, rec->payload[2], 0xff);
	KUNIT_EXPECT_NULL(test, memchr_inv(rec->payload + 3, 0, kmodring_max_payload(ring) - 3));
}

static void test_tail_from_user_space(struct kunit *test)
{
	static const u64 bad[] = { 4, 100, 1ULL << 63, (u64)-SLOTS, U64_MAX - SLOTS };
	struct kmodring *ring = test->priv;
	u64 tail;

	for (int i = 0; i < 3; i++)
		KUNIT_ASSERT_EQ(test, kmodring_push(ring, NULL, 0, 0), 0);
	for (int i = 0; i < ARRAY_SIZE(bad); i++) {
		ring->cons->tail = bad[i];
		KUNIT_EXPECT_NULL(test, kmodring_peek(ring, &tail));
		KUNIT_EXPECT_EQ(test, kmodring_push(ring, NULL, 0, 0), -ENOSPC);
	}
	/*
	 * A tail that was moved back by less than the ring's size looks like a slow consumer. It
	 * shows that consumer an old slot again, and never memory outside the ring.
	 */
	ring->cons->tail = U64_MAX;
	KUNIT_EXPECT_PTR_EQ(test, (void *)kmodring_peek(ring, &tail),
			    (void *)(ring->slots + (SLOTS - 1) * ring->slot_size));
	kmodring_flush(ring);
	KUNIT_EXPECT_TRUE(test, kmodring_empty(ring));
	KUNIT_EXPECT_EQ(test, kmodring_push(ring, NULL, 0, 0), 0);
}

static struct kunit_case ring_test_cases[] = {
	KUNIT_CASE(test_empty),
	KUNIT_CASE(test_order_across_wraps),
	KUNIT_CASE(test_full),
	KUNIT_CASE(test_payload_size),
	KUNIT_CASE(test_tail_from_user_space),
	{}
};

static struct kunit_suite ring_test_suite = {
	.name = "kmodring",
	.init = ring_test_init,
	.test_cases = ring_test_cases,
};

kunit_test_suite(ring_test_suite);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("KUnit tests of the kmodring ring");
