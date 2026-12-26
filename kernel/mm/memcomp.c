// SPDX-License-Identifier: GPL-2.0
/*
 * elish / Linux 4.19 adaptation of nakixii/linux memcomp/series-v1,
 * 07038a98738485a22e70da0b58e1873a5867ec0b. Use the existing swap slot
 * lifetime and frontswap bitmap instead of a separate SWP_MEMCOMP PTE.
 * Reject incompressible pages and new writes above the pool limit so
 * the normal Android zram path can service them.
 */
#include <linux/frontswap.h>
#include <linux/highmem.h>
#include <linux/kobject.h>
#include <linux/lz4.h>
#include <linux/radix-tree.h>
#include <linux/refcount.h>
#include <linux/slab.h>
#include <linux/zsmalloc.h>

struct mc_slot {
	refcount_t refs;
	unsigned int len;
	/* A zero length means a repeated machine word. */
	unsigned long payload;
	pgoff_t index;
};

struct mc_area {
	struct radix_tree_root slots;
	spinlock_t lock;
	bool active;
};

struct mc_buffer {
	unsigned long workspace[DIV_ROUND_UP(LZ4_MEM_COMPRESS, sizeof(long))];
	char compressed[PAGE_SIZE];
};

static struct mc_area areas[MAX_SWAPFILES];
static struct mc_buffer __percpu *buffers;
static struct zs_pool *pool;
static atomic_long_t stored_pages = ATOMIC_LONG_INIT(0);
static atomic_long_t stored_bytes = ATOMIC_LONG_INIT(0);

static bool page_same_filled(const void *addr, unsigned long *element)
{
	const unsigned long *page = addr;
	const unsigned int last = PAGE_SIZE / sizeof(*page) - 1;
	unsigned long val = page[0];
	unsigned int pos;

	/*
	 * Probe the neighbour first, then the two ends: a page whose leading
	 * words happen to repeat - a partially written buffer, a zeroed
	 * leading field - would otherwise be walked all the way to its first
	 * mismatch before being rejected.  The words probed here are then
	 * known equal, so the loop skips them and the result is unchanged.
	 */
	if (val != page[1] || val != page[last] || val != page[last / 2])
		return false;

	for (pos = 2; pos < last; pos++) {
		if (val != page[pos])
			return false;
	}
	*element = val;
	return true;
}

static void mc_put(struct mc_slot *slot)
{
	if (!refcount_dec_and_test(&slot->refs))
		return;
	if (slot->len)
		zs_free(pool, slot->payload);
	kfree(slot);
}

static void mc_start(unsigned int type)
{
	struct mc_area *area = &areas[type];

	INIT_RADIX_TREE(&area->slots, GFP_NOWAIT | __GFP_NOWARN);
	spin_lock_init(&area->lock);
	area->active = true;
}

static int mc_store(unsigned int type, pgoff_t index, struct page *page)
{
	struct mc_area *area = &areas[type];
	struct mc_slot *slot;
	struct mc_buffer *buf;
	void *src, *dst;
	int ret = -ENOMEM;
	gfp_t flags = GFP_NOWAIT | __GFP_NOWARN;

	if (!area->active || PageCompound(page) ||
	    zs_get_total_pages(pool) >= totalram_pages / 8)
		return -ENOSPC;
	slot = kmalloc(sizeof(*slot), flags);
	if (!slot)
		return -ENOMEM;

	slot->index = index;
	refcount_set(&slot->refs, 1);
	buf = get_cpu_ptr(buffers);
	src = kmap_atomic(page);
	if (page_same_filled(src, &slot->payload)) {
		slot->len = 0;
		kunmap_atomic(src);
	} else {
		slot->len = LZ4_compress_default(src, buf->compressed, PAGE_SIZE,
						  PAGE_SIZE * 3 / 4, buf->workspace);
		kunmap_atomic(src);
		if (!slot->len)
			goto reject;
		slot->payload = zs_malloc(pool, slot->len, flags);
		if (!slot->payload)
			goto reject;
		dst = zs_map_object(pool, slot->payload, ZS_MM_WO);
		memcpy(dst, buf->compressed, slot->len);
		zs_unmap_object(pool, slot->payload);
	}
	put_cpu_ptr(buffers);

	spin_lock(&area->lock);
	ret = radix_tree_insert(&area->slots, index, slot);
	if (!ret) {
		atomic_long_inc(&stored_pages);
		atomic_long_add(slot->len, &stored_bytes);
	}
	spin_unlock(&area->lock);
	if (ret)
		mc_put(slot);
	return ret;
reject:
	put_cpu_ptr(buffers);
	kfree(slot);
	return ret;
}

static int mc_load(unsigned int type, pgoff_t index, struct page *page)
{
	struct mc_area *area = &areas[type];
	struct mc_slot *slot;
	void *src, *dst;
	int ret = 0;

	spin_lock(&area->lock);
	slot = radix_tree_lookup(&area->slots, index);
	if (slot)
		refcount_inc(&slot->refs);
	spin_unlock(&area->lock);
	/* The frontswap bitmap says the block device has no current copy. */
	if (!slot)
		return -EIO;
	if (!slot->len) {
		dst = kmap_atomic(page);
		memset_l(dst, slot->payload, PAGE_SIZE / sizeof(unsigned long));
		kunmap_atomic(dst);
	} else {
		src = zs_map_object(pool, slot->payload, ZS_MM_RO);
		dst = kmap_atomic(page);
		if (LZ4_decompress_safe(src, dst, slot->len, PAGE_SIZE) != PAGE_SIZE)
			ret = -EIO;
		kunmap_atomic(dst);
		zs_unmap_object(pool, slot->payload);
	}
	mc_put(slot);
	return ret;
}

static void mc_drop(unsigned int type, pgoff_t index)
{
	struct mc_area *area = &areas[type];
	struct mc_slot *slot;

	spin_lock(&area->lock);
	slot = radix_tree_delete(&area->slots, index);
	spin_unlock(&area->lock);
	if (slot) {
		atomic_long_dec(&stored_pages);
		atomic_long_sub(slot->len, &stored_bytes);
		mc_put(slot);
	}
}

static void mc_stop(unsigned int type)
{
	struct mc_area *area = &areas[type];
	struct mc_slot *slot;

	/* swapoff has removed this area from allocation and drained readers. */
	area->active = false;
	while (radix_tree_gang_lookup(&area->slots, (void **)&slot, 0, 1))
		mc_drop(type, slot->index);
}

static struct frontswap_ops mc_ops = {
	.init = mc_start,
	.store = mc_store,
	.load = mc_load,
	.invalidate_page = mc_drop,
	.invalidate_area = mc_stop,
};

static ssize_t stat_show(struct kobject *kobj, struct kobj_attribute *attr,
			 char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%lu %ld %lu\n",
			 atomic_long_read(&stored_pages) * PAGE_SIZE,
			 atomic_long_read(&stored_bytes),
			 zs_get_total_pages(pool) * PAGE_SIZE);
}

static ssize_t compressor_show(struct kobject *kobj, struct kobj_attribute *attr,
			       char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "lz4\n");
}

static struct kobj_attribute stat_attr = __ATTR_RO(stat);
static struct kobj_attribute compressor_attr = __ATTR_RO(compressor);
static struct attribute *mc_attrs[] = {
	&stat_attr.attr, &compressor_attr.attr, NULL,
};
static const struct attribute_group mc_group = {
	.name = "memcomp",
	.attrs = mc_attrs,
};

static int __init memcomp_init(void)
{
	int ret;

	buffers = alloc_percpu(struct mc_buffer);
	if (!buffers)
		return -ENOMEM;
	pool = zs_create_pool("memcomp");
	if (!pool) {
		free_percpu(buffers);
		return -ENOMEM;
	}
	ret = sysfs_create_group(mm_kobj, &mc_group);
	if (ret) {
		zs_destroy_pool(pool);
		free_percpu(buffers);
		return ret;
	}
	frontswap_register_ops(&mc_ops);
	return 0;
}
late_initcall(memcomp_init);
