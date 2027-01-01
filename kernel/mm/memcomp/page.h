/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MM_MEMCOMP_PAGE_H
#define _MM_MEMCOMP_PAGE_H

#include <linux/gfp.h>
#include <linux/huge_mm.h>
#include <linux/highmem.h>
#include <linux/pagemap.h>
#include <linux/rmap.h>
#include <linux/userfaultfd_k.h>
#include <linux/swapops.h>
#include <linux/xxhash.h>
#include <asm/cacheflush.h>

/*
 * The MemComp folio always denotes a compound head or a base page.
 * All metadata remains in the native 4.19 struct page.
 */
struct folio {
	struct page page;
};

static inline struct folio *page_folio(struct page *page)
{
	return (struct folio *)compound_head(page);
}

static inline struct page *folio_page(struct folio *folio, unsigned int index)
{
	return nth_page(&folio->page, index);
}

static inline unsigned int folio_nr_pages(struct folio *folio)
{
	return 1U << compound_order(&folio->page);
}

static inline struct folio *folio_alloc(gfp_t gfp, unsigned int order)
{
	struct page *page = alloc_pages(gfp | (order ? __GFP_COMP : 0), order);

	return page ? page_folio(page) : NULL;
}

static inline struct folio *
vma_alloc_folio(gfp_t gfp, unsigned int order, struct vm_area_struct *vma,
		unsigned long address, bool hugepage)
{
	struct page *page;

	if (order)
		gfp |= __GFP_COMP;
	page = alloc_pages_vma(gfp, order, vma, address, numa_node_id(), hugepage);
	return page ? page_folio(page) : NULL;
}

static inline struct folio *
vma_alloc_zeroed_movable_folio(struct vm_area_struct *vma, unsigned long address)
{
	struct page *page = alloc_zeroed_user_highpage_movable(vma, address);

	return page ? page_folio(page) : NULL;
}

static inline int folio_lock_or_retry(struct folio *folio, struct vm_fault *vmf)
{
	return lock_page_or_retry(&folio->page, vmf->vma->vm_mm, vmf->flags);
}

static inline swp_entry_t memcomp_folio_swap(struct folio *folio)
{
	return (swp_entry_t) { .val = page_private(&folio->page) };
}

static inline void memcomp_folio_set_swap(struct folio *folio, swp_entry_t entry)
{
	set_page_private(&folio->page, entry.val);
}

static inline void memcomp_folio_clear_swap(struct folio *folio)
{
	set_page_private(&folio->page, 0);
}

/* Tokens occupy 32 bits. The high offset bit marks an incompressible page. */
#define MEMCOMP_INCOMPRESSIBLE BIT_ULL(32)

static inline bool memcomp_folio_marked(struct folio *folio)
{
	swp_entry_t entry = memcomp_folio_swap(folio);

	return is_memcomp_entry(entry) &&
		(swp_offset(entry) & MEMCOMP_INCOMPRESSIBLE);
}

static inline bool folio_test_incompressible(struct folio *folio)
{
	return PageAnon(&folio->page) && !PageSwapCache(&folio->page) &&
		memcomp_folio_marked(folio);
}

static inline void folio_set_incompressible(struct folio *folio, u32 hash)
{
	VM_WARN_ON_ONCE(!PageAnon(&folio->page) || PageSwapCache(&folio->page));
	memcomp_folio_set_swap(folio,
			       make_memcomp_entry(MEMCOMP_INCOMPRESSIBLE | hash));
}

static inline u32 folio_incompressible_hash(struct folio *folio)
{
	return (u32)swp_offset(memcomp_folio_swap(folio));
}

static inline void folio_clear_incompressible(struct folio *folio)
{
	memcomp_folio_clear_swap(folio);
}

static inline u32 memcomp_folio_hash(struct folio *folio)
{
	return xxh64(page_address(&folio->page),
		     (size_t)folio_nr_pages(folio) * PAGE_SIZE, 0);
}

static inline bool folio_memcomp_reserved(struct folio *folio)
{
	return !PageSwapCache(&folio->page) &&
		is_memcomp_entry(memcomp_folio_swap(folio)) &&
		!memcomp_folio_marked(folio);
}

/*
 * This kernel's get_user_pages() pins with normal page references.
 * The producer's expected-count check and final reference freeze reject
 * those pins. There is no independently encoded FOLL_PIN count.
 */
static inline bool memcomp_folio_referenced(struct folio *folio,
					     unsigned int expected)
{
	return page_ref_count(&folio->page) != expected;
}

/* This arm64 configuration has a direct mapping and no HIGHMEM. */
static inline void *memcomp_folio_address(struct folio *folio, size_t offset)
{
	return page_address(&folio->page) + offset;
}

static inline bool memcomp_pages_identical(struct page *left, struct page *right)
{
	return !memcmp(page_address(left), page_address(right), PAGE_SIZE);
}

static inline void flush_dcache_folio(struct folio *folio)
{
	unsigned int i;

	for (i = 0; i < folio_nr_pages(folio); i++)
		flush_dcache_page(folio_page(folio, i));
}

#define folio_test_anon(folio)		PageAnon(&(folio)->page)
#define folio_test_dirty(folio)		PageDirty(&(folio)->page)
#define folio_test_ksm(folio)		PageKsm(&(folio)->page)
#define folio_test_large(folio)		PageCompound(&(folio)->page)
#define folio_test_locked(folio)	PageLocked(&(folio)->page)
#define folio_test_lru(folio)		PageLRU(&(folio)->page)
#define folio_test_mlocked(folio)	PageMlocked(&(folio)->page)
#define folio_test_swapbacked(folio)	PageSwapBacked(&(folio)->page)
#define folio_test_swapcache(folio)	PageSwapCache(&(folio)->page)
#define folio_test_uptodate(folio)	PageUptodate(&(folio)->page)
#define folio_test_workingset(folio)	PageWorkingset(&(folio)->page)
#define folio_test_writeback(folio)	PageWriteback(&(folio)->page)

#define __folio_mark_uptodate(folio)	__SetPageUptodate(&(folio)->page)
#define __folio_set_locked(folio)	__SetPageLocked(&(folio)->page)
#define __folio_set_swapbacked(folio)	__SetPageSwapBacked(&(folio)->page)
#define folio_set_reclaim(folio)		SetPageReclaim(&(folio)->page)

#define folio_get(folio)		get_page(&(folio)->page)
#define folio_put(folio)		put_page(&(folio)->page)
#define folio_lock(folio)		lock_page(&(folio)->page)
#define folio_unlock(folio)		unlock_page(&(folio)->page)
#define folio_wait_writeback(folio)	wait_on_page_writeback(&(folio)->page)
#define folio_mapped(folio)		page_mapped(&(folio)->page)
#define folio_mapping(folio)		page_mapping(&(folio)->page)
#define folio_nid(folio)			page_to_nid(&(folio)->page)
#define folio_pgoff(folio)		(folio)->page.index
#define folio_get_anon_vma(folio)	page_get_anon_vma(&(folio)->page)
#define folio_ref_add(folio, nr)		page_ref_add(&(folio)->page, nr)
#define folio_ref_count(folio)		page_ref_count(&(folio)->page)
#define folio_ref_freeze(folio, nr)	page_ref_freeze(&(folio)->page, nr)

#endif /* _MM_MEMCOMP_PAGE_H */
