// SPDX-License-Identifier: GPL-2.0
/* /dev/kmodring: a ring buffer that user space can write(), read() and map. */
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/atomic.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/hrtimer.h>
#include <linux/kthread.h>
#include <linux/log2.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/version.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>

#include "kmodring.h"

static char *alloc_mode = "pages";
module_param(alloc_mode, charp, 0444);
MODULE_PARM_DESC(alloc_mode, "Ring memory: pages (vmalloc) or dma (coherent DMA memory)");

static unsigned int slot_size = 256;
module_param(slot_size, uint, 0444);
MODULE_PARM_DESC(slot_size, "Bytes per record with its 24-byte header: a power of two, 64 to 8192");

static unsigned int slot_count = 1024;
module_param(slot_count, uint, 0444);
MODULE_PARM_DESC(slot_count, "Records in the ring: a power of two, 2 to 65536");

#define KMODRING_MAX_RATE 100000

static struct {
	struct kmodring ring;
	void *mem;
	size_t bytes;
	struct platform_device *dma_dev;	/* NULL unless alloc_mode=dma */
	dma_addr_t dma_addr;

	wait_queue_head_t wait;			/* consumers waiting for records */
	struct mutex read_lock;			/* one read() consumes at a time */

	/*
	 * Who may move the tail: -1 while the consumer page is mapped writable, otherwise the
	 * number of calls that are consuming in the kernel right now.
	 */
	atomic_t consumers;
	atomic_t mappings;			/* writable mappings, more than one after fork() */

	struct mutex source_lock;		/* protects the fields below */
	struct hrtimer timer;
	ktime_t period;
	u32 source_len;
	struct task_struct *flood;
} dev;

/* A writer's payload is copied here first: user memory cannot be read under a spinlock. */
struct kmodring_file {
	struct mutex lock;	/* protects buf when several threads share the file */
	void *buf;
};

static void kmodring_wake(void)
{
	/* Has the full barrier that orders the new head before the look at the queue. */
	if (wq_has_sleeper(&dev.wait))
		wake_up_interruptible_poll(&dev.wait, EPOLLIN | EPOLLRDNORM);
}

/* ---------------------------------- kernel record source ---------------------------------- */

/* Runs in softirq context: must not sleep. */
static enum hrtimer_restart kmodring_timer(struct hrtimer *timer)
{
	if (!kmodring_push(&dev.ring, NULL, dev.source_len, 1))
		kmodring_wake();
	hrtimer_forward_now(timer, dev.period);
	return HRTIMER_RESTART;
}

static int kmodring_flood(void *unused)
{
	while (!kthread_should_stop()) {
		struct kmodring *ring = &dev.ring;

		/* Only this thread and writers add records, so wait instead of dropping. */
		if (READ_ONCE(ring->head) - READ_ONCE(ring->cons->tail) >= ring->slot_count) {
			usleep_range(10, 20);
			continue;
		}
		if (!kmodring_push(ring, NULL, dev.source_len, 1))
			kmodring_wake();
		cond_resched();
	}
	return 0;
}

static void kmodring_source_stop(void)
{
	lockdep_assert_held(&dev.source_lock);
	hrtimer_cancel(&dev.timer);
	if (dev.flood) {
		kthread_stop(dev.flood);
		dev.flood = NULL;
	}
}

static int kmodring_source_set(const struct kmodring_source *src)
{
	struct task_struct *task;
	int ret = 0;

	if (src->reserved || src->mode > KMODRING_SOURCE_FLOOD)
		return -EINVAL;
	if (src->mode != KMODRING_SOURCE_OFF && src->len > kmodring_max_payload(&dev.ring))
		return -EMSGSIZE;
	if (src->mode == KMODRING_SOURCE_TIMER &&
	    (!src->rate_hz || src->rate_hz > KMODRING_MAX_RATE))
		return -EINVAL;

	if (mutex_lock_interruptible(&dev.source_lock))
		return -ERESTARTSYS;
	kmodring_source_stop();
	dev.source_len = src->len;
	switch (src->mode) {
	case KMODRING_SOURCE_TIMER:
		dev.period = ns_to_ktime(NSEC_PER_SEC / src->rate_hz);
		hrtimer_start(&dev.timer, dev.period, HRTIMER_MODE_REL_SOFT);
		break;
	case KMODRING_SOURCE_FLOOD:
		task = kthread_run(kmodring_flood, NULL, "kmodring_flood");
		if (IS_ERR(task))
			ret = PTR_ERR(task);
		else
			dev.flood = task;
		break;
	}
	mutex_unlock(&dev.source_lock);
	return ret;
}

/* ------------------------------------- file operations ------------------------------------- */

static int kmodring_open(struct inode *inode, struct file *filp)
{
	struct kmodring_file *file = kzalloc(sizeof(*file), GFP_KERNEL);

	if (!file)
		return -ENOMEM;
	file->buf = kmalloc(kmodring_max_payload(&dev.ring), GFP_KERNEL);
	if (!file->buf) {
		kfree(file);
		return -ENOMEM;
	}
	mutex_init(&file->lock);
	filp->private_data = file;
	return stream_open(inode, filp);
}

static int kmodring_release(struct inode *inode, struct file *filp)
{
	struct kmodring_file *file = filp->private_data;

	kfree(file->buf);
	kfree(file);
	return 0;
}

/* Returns as many whole slots as are there and fit in the buffer. */
static ssize_t kmodring_read(struct file *filp, char __user *buf, size_t len, loff_t *off)
{
	struct kmodring *ring = &dev.ring;
	struct kmodring_record *rec;
	size_t done = 0;
	ssize_t ret;
	u64 tail;

	if (len < ring->slot_size)
		return -EINVAL;

	for (;;) {
		if (!atomic_inc_unless_negative(&dev.consumers))
			return -EBUSY;	/* a process consumes through its mapping */
		ret = mutex_lock_interruptible(&dev.read_lock);
		if (ret) {
			atomic_dec(&dev.consumers);
			return -ERESTARTSYS;
		}
		while (len - done >= ring->slot_size && (rec = kmodring_peek(ring, &tail))) {
			if (copy_to_user(buf + done, rec, ring->slot_size)) {
				ret = -EFAULT;	/* the record stays in the ring */
				break;
			}
			kmodring_consume(ring, tail);
			done += ring->slot_size;
		}
		mutex_unlock(&dev.read_lock);
		atomic_dec(&dev.consumers);

		if (done)
			return done;
		if (ret)
			return ret;
		if (filp->f_flags & O_NONBLOCK)
			return -EAGAIN;
		if (wait_event_interruptible(dev.wait, !kmodring_empty(ring)))
			return -ERESTARTSYS;
	}
}

/* Adds one record. Never waits for space: -EAGAIN if the ring is full. */
static ssize_t kmodring_write(struct file *filp, const char __user *buf, size_t len, loff_t *off)
{
	struct kmodring_file *file = filp->private_data;
	int ret;

	if (len > kmodring_max_payload(&dev.ring))
		return -EMSGSIZE;
	if (mutex_lock_interruptible(&file->lock))
		return -ERESTARTSYS;
	ret = copy_from_user(file->buf, buf, len) ? -EFAULT : 0;
	if (!ret)
		ret = kmodring_push(&dev.ring, file->buf, len, 0);
	mutex_unlock(&file->lock);
	if (ret)
		return ret == -ENOSPC ? -EAGAIN : ret;
	kmodring_wake();
	return len;
}

static __poll_t kmodring_poll(struct file *filp, struct poll_table_struct *wait)
{
	poll_wait(filp, &dev.wait, wait);
	/* Pairs with wq_has_sleeper(): either we see the record or the producer sees us. */
	smp_mb();
	return kmodring_empty(&dev.ring) ? 0 : EPOLLIN | EPOLLRDNORM;
}

static long kmodring_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	void __user *user = (void __user *)arg;

	switch (cmd) {
	case KMODRING_IOC_INFO: {
		struct kmodring_info info = {
			.page_size = PAGE_SIZE,
			.slot_size = dev.ring.slot_size,
			.slot_count = dev.ring.slot_count,
			.max_payload = kmodring_max_payload(&dev.ring),
		};

		return copy_to_user(user, &info, sizeof(info)) ? -EFAULT : 0;
	}
	case KMODRING_IOC_SOURCE: {
		struct kmodring_source src;

		if (copy_from_user(&src, user, sizeof(src)))
			return -EFAULT;
		return kmodring_source_set(&src);
	}
	case KMODRING_IOC_FLUSH:
		if (!atomic_inc_unless_negative(&dev.consumers))
			return -EBUSY;
		mutex_lock(&dev.read_lock);
		kmodring_flush(&dev.ring);
		mutex_unlock(&dev.read_lock);
		atomic_dec(&dev.consumers);
		return 0;
	default:
		return -ENOTTY;
	}
}

/* The writable mapping was copied by fork() or mremap(). */
static void kmodring_vma_open(struct vm_area_struct *vma)
{
	atomic_inc(&dev.mappings);
}

static void kmodring_vma_close(struct vm_area_struct *vma)
{
	if (!atomic_dec_and_test(&dev.mappings))
		return;
	/* Nobody can write the page any more. Repair the tail if it was left out of range. */
	if (dev.ring.slot_count < READ_ONCE(dev.ring.head) - READ_ONCE(dev.ring.cons->tail))
		kmodring_flush(&dev.ring);
	atomic_set_release(&dev.consumers, 0);
}

static const struct vm_operations_struct kmodring_consumer_vm_ops = {
	.open = kmodring_vma_open,
	.close = kmodring_vma_close,
};

static int kmodring_mmap(struct file *filp, struct vm_area_struct *vma)
{
	bool consumer = vma->vm_flags & VM_WRITE;
	int ret;

	if (consumer) {
		/* Only the consumer page may be written, and only by a single, shared mapping. */
		if (vma->vm_pgoff || vma->vm_end - vma->vm_start != PAGE_SIZE ||
		    !(vma->vm_flags & VM_SHARED))
			return -EPERM;
		if (atomic_cmpxchg(&dev.consumers, 0, -1))
			return -EBUSY;
		atomic_set(&dev.mappings, 1);
	} else {
		vm_flags_clear(vma, VM_MAYWRITE);	/* no mprotect() to writable later */
	}
	vm_flags_set(vma, VM_DONTEXPAND | VM_DONTDUMP);

	if (dev.dma_dev)
		ret = dma_mmap_coherent(&dev.dma_dev->dev, vma, dev.mem, dev.dma_addr, dev.bytes);
	else
		ret = remap_vmalloc_range(vma, dev.mem, vma->vm_pgoff);

	if (consumer) {
		if (ret)
			atomic_set_release(&dev.consumers, 0);
		else
			vma->vm_ops = &kmodring_consumer_vm_ops;
	}
	return ret;
}

static const struct file_operations kmodring_fops = {
	.owner = THIS_MODULE,	/* no unload while a file or a mapping is open */
	.open = kmodring_open,
	.release = kmodring_release,
	.read = kmodring_read,
	.write = kmodring_write,
	.poll = kmodring_poll,
	.mmap = kmodring_mmap,
	.unlocked_ioctl = kmodring_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

/* -------------------------------- /sys/class/misc/kmodring -------------------------------- */

static ssize_t produced_show(struct device *d, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%llu\n", READ_ONCE(dev.ring.head));
}
static DEVICE_ATTR_RO(produced);

static ssize_t dropped_show(struct device *d, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%llu\n", READ_ONCE(dev.ring.dropped));
}
static DEVICE_ATTR_RO(dropped);

static struct attribute *kmodring_attrs[] = {
	&dev_attr_produced.attr,
	&dev_attr_dropped.attr,
	NULL,
};
ATTRIBUTE_GROUPS(kmodring);

static struct miscdevice kmodring_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "kmodring",
	.fops = &kmodring_fops,
	.mode = 0600,
	.groups = kmodring_groups,
};

/* ---------------------------------------- load, unload ---------------------------------------- */

static int kmodring_alloc(void)
{
	int ret;

	if (!strcmp(alloc_mode, "pages")) {
		dev.mem = vmalloc_user(dev.bytes);
		return dev.mem ? 0 : -ENOMEM;
	}
	if (strcmp(alloc_mode, "dma"))
		return -EINVAL;

	dev.dma_dev = platform_device_register_simple("kmodring", PLATFORM_DEVID_NONE, NULL, 0);
	if (IS_ERR(dev.dma_dev))
		return PTR_ERR(dev.dma_dev);
	ret = dma_set_mask_and_coherent(&dev.dma_dev->dev, DMA_BIT_MASK(64));
	if (!ret) {
		/* The core clears coherent memory. */
		dev.mem = dma_alloc_coherent(&dev.dma_dev->dev, dev.bytes, &dev.dma_addr,
					     GFP_KERNEL);
		ret = dev.mem ? 0 : -ENOMEM;
	}
	if (ret)
		platform_device_unregister(dev.dma_dev);
	return ret;
}

static void kmodring_free(void)
{
	if (dev.dma_dev) {
		dma_free_coherent(&dev.dma_dev->dev, dev.bytes, dev.mem, dev.dma_addr);
		platform_device_unregister(dev.dma_dev);
	} else {
		vfree(dev.mem);
	}
}

static int __init kmodring_init(void)
{
	int ret;

	if (!is_power_of_2(slot_size) || slot_size < 64 || slot_size > 8192 ||
	    !is_power_of_2(slot_count) || slot_count < 2 || slot_count > 65536)
		return -EINVAL;

	dev.bytes = kmodring_bytes(slot_size, slot_count);
	ret = kmodring_alloc();
	if (ret)
		return ret;
	kmodring_ring_init(&dev.ring, dev.mem, slot_size, slot_count);
	init_waitqueue_head(&dev.wait);
	mutex_init(&dev.read_lock);
	mutex_init(&dev.source_lock);
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)
	hrtimer_setup(&dev.timer, kmodring_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL_SOFT);
#else
	hrtimer_init(&dev.timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL_SOFT);
	dev.timer.function = kmodring_timer;
#endif

	ret = misc_register(&kmodring_misc);
	if (ret)
		kmodring_free();
	return ret;
}

static void __exit kmodring_exit(void)
{
	misc_deregister(&kmodring_misc);
	mutex_lock(&dev.source_lock);
	kmodring_source_stop();
	mutex_unlock(&dev.source_lock);
	kmodring_free();
}

module_init(kmodring_init);
module_exit(kmodring_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("AbhiramCommits");
MODULE_DESCRIPTION("Ring buffer device with read(), write() and mmap()");
