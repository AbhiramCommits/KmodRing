/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * User interface of /dev/kmodring.
 *
 * The mapping starts with two pages of positions, followed by the slots:
 *
 *   page 0     struct kmodring_consumer   writable, written by the consumer
 *   page 1     struct kmodring_producer   read-only, written by the kernel
 *   page 2..   slot_count slots of slot_size bytes, read-only
 *
 * A consumer maps page 0 with one mmap() and the rest with another one. Page size and slot
 * numbers come from KMODRING_IOC_INFO.
 */
#ifndef _UAPI_KMODRING_H
#define _UAPI_KMODRING_H

#include <linux/ioctl.h>
#include <linux/types.h>

struct kmodring_consumer {
	__aligned_u64 tail;	/* records consumed so far */
};

struct kmodring_producer {
	__aligned_u64 head;	/* records published so far */
	__aligned_u64 dropped;	/* records of the kernel source that found the ring full */
};

struct kmodring_record {
	__aligned_u64 seq;	/* counts dropped records too, so a gap shows a drop */
	__aligned_u64 time_ns;	/* CLOCK_MONOTONIC when published */
	__u32 len;		/* payload bytes */
	__u32 source;		/* 0: write(), 1: kernel */
	__u8 payload[];
};

struct kmodring_info {
	__u32 page_size;
	__u32 slot_size;
	__u32 slot_count;
	__u32 max_payload;
};

enum kmodring_source_mode {
	KMODRING_SOURCE_OFF,
	KMODRING_SOURCE_TIMER,	/* rate_hz records per second from an hrtimer */
	KMODRING_SOURCE_FLOOD,	/* a kernel thread that keeps the ring full */
};

struct kmodring_source {
	__u32 mode;
	__u32 rate_hz;		/* TIMER only: 1 to 100000 */
	__u32 len;		/* payload bytes per record */
	__u32 reserved;		/* must be 0 */
};

#define KMODRING_IOC_INFO	_IOR('k', 1, struct kmodring_info)
#define KMODRING_IOC_SOURCE	_IOW('k', 2, struct kmodring_source)
#define KMODRING_IOC_FLUSH	_IO('k', 3)	/* discard everything that is in the ring */

#endif /* _UAPI_KMODRING_H */
