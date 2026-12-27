/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MM_MEMCOMP_ZERO_LOAD_H
#define _MM_MEMCOMP_ZERO_LOAD_H

#include <linux/highmem.h>

/* Include after zero.h and memcomp_pte_map_lock(), in memcomp.c. */
#ifdef CONFIG_MEMCOMP_KUNIT_TEST
/* Current-task failure injection only; successful data always uses real MM. */
static struct {
	struct task_struct *task;
	bool fail_alloc;
	bool fail_charge;
} mc16_zero_fault_probe;
#endif

static inline vm_fault_t mc16_load_zero(struct vm_fault *vmf, bool *locked)
{
	struct vm_area_struct *vma = vmf->vma;
	struct folio *folio;
	struct mem_cgroup *memcg;
	vm_fault_t ret;
	pte_t pte;

	if (locked)
		*locked = false;
	ret = anon_vma_prepare(vma) ? VM_FAULT_OOM : 0;
	if (ret)
		return ret;
#ifdef CONFIG_MEMCOMP_KUNIT_TEST
	if (READ_ONCE(mc16_zero_fault_probe.task) == current &&
	    mc16_zero_fault_probe.fail_alloc)
		return VM_FAULT_OOM;
#endif
	folio = vma_alloc_zeroed_movable_folio(vma, vmf->address);
	if (!folio)
		return VM_FAULT_OOM;
#ifdef CONFIG_MEMCOMP_KUNIT_TEST
	if (READ_ONCE(mc16_zero_fault_probe.task) == current &&
	    mc16_zero_fault_probe.fail_charge) {
		folio_put(folio);
		return VM_FAULT_OOM;
	}
#endif
	if (mem_cgroup_try_charge(&folio->page, vma->vm_mm, GFP_HIGHUSER_MOVABLE,
				  &memcg, false)) {
		folio_put(folio);
		return VM_FAULT_OOM;
	}
	__folio_set_locked(folio);
	__folio_set_swapbacked(folio);
	memcomp_folio_clear_swap(folio);
	__folio_mark_uptodate(folio);
	if (!memcomp_pte_map_lock(vma->vm_mm, vmf->pmd, vmf->address,
				  &vmf->pte, &vmf->ptl))
		goto out_free;
	if (!pte_same(READ_ONCE(*(vmf->pte)), vmf->orig_pte)) {
		memcomp_pte_unmap_unlock(vmf->pte, vmf->ptl);
		vmf->pte = NULL;
		goto out_free;
	}

	pte = mk_pte(&folio->page, vma->vm_page_prot);
	if (pte_swp_soft_dirty(vmf->orig_pte))
		pte = pte_mksoft_dirty(pte);
	if (vma->vm_flags & VM_WRITE) {
		pte = pte_mkwrite(pte);
		if (vmf->flags & FAULT_FLAG_WRITE)
			pte = pte_mkdirty(pte);
	}
	page_add_new_anon_rmap(&folio->page, vma, vmf->address, false);
	mem_cgroup_commit_charge(&folio->page, memcg, false, false);
	lru_cache_add_active_or_unevictable(&folio->page, vma);
	set_pte_at(vma->vm_mm, vmf->address, vmf->pte, pte);
	add_mm_counter(vma->vm_mm, MM_SWAPENTS, -1);
	add_mm_counter(vma->vm_mm, MM_ANONPAGES, 1);
	mc16_zero_pte_put(1);
	arch_do_swap_page(vma->vm_mm, vma, vmf->address, pte, vmf->orig_pte);

	update_mmu_cache(vma, vmf->address, vmf->pte);
	folio_unlock(folio);
	memcomp_pte_unmap_unlock(vmf->pte, vmf->ptl);
	vmf->pte = NULL;
	return VM_FAULT_NOPAGE;

out_free:
	mem_cgroup_cancel_charge(&folio->page, memcg, false);
	folio_unlock(folio);
	folio_put(folio);
	return 0;
}
#endif /* _MM_MEMCOMP_ZERO_LOAD_H */
