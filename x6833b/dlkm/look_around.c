// SPDX-License-Identifier: GPL-2.0-only
/* X6833B adjacent young PTE hints, adapted to the 6.12 folio rmap walk. */
#include <linux/mm.h>
#include <linux/memcontrol.h>
#include <linux/mm_inline.h>
#include <linux/module.h>
#include <linux/rmap.h>
#include <linux/swap.h>
#include <trace/hooks/mm.h>
#include <tranlog/tranlog.h>
#include "look_window.h"

#define CLOUD_ID "1003000015"
#define CLOUD_KEY "kswapd_around"

static bool enabled = true;
static bool observe;
static DEFINE_MUTEX(config_lock);
module_param(enabled, bool, 0444);
module_param(observe, bool, 0400);

/* Optional aggregate diagnostics. No task, address or mapping is retained. */
static atomic64_t walks, hints, native;

static int show_count(char *buf, const struct kernel_param *kp)
{
	return sysfs_emit(buf, "%lld\n", atomic64_read(kp->arg));
}

static const struct kernel_param_ops count_ops = { .get = show_count };
module_param_cb(walks, &count_ops, &walks, 0400);
module_param_cb(hints, &count_ops, &hints, 0400);
module_param_cb(native, &count_ops, &native, 0400);

static void reload_config(void)
{
	char *value;

	mutex_lock(&config_lock);
	value = cloudengine_getStringByID(CLOUD_ID, CLOUD_KEY);
	if (!IS_ERR_OR_NULL(value)) {
		/* Stock .text+0x46c..0x494: only the exact word disables. */
		WRITE_ONCE(enabled, strcmp(value, "false") != 0);
		kfree(value);
	}
	mutex_unlock(&config_lock);
}

static int config_changed(struct notifier_block *nb, unsigned long event,
			  void *data)
{
	const struct tranlog_config *row = data;

	if (!row || !row->id || strcmp(row->id, CLOUD_ID))
		return NOTIFY_DONE;
	reload_config();
	cloudengine_feed_back(CLOUD_ID, 1);
	return NOTIFY_OK;
}

static struct notifier_block config_nb = { .notifier_call = config_changed };

/* rmap holds the PTE lock. Leave young/dirty clearing, reference counts,
 * mmu_notifiers and migration to the native scanner. In particular, bit 27
 * of the stock page flags has no portable meaning on a 6.12 folio.
 */
static void around(void *unused, struct page_vma_mapped_walk *walk,
		   struct folio *focus, struct vm_area_struct *vma, int *refs)
{
	unsigned long start, end, addr, i;
	unsigned int marked = 0;
	pte_t *pte;

	if (!READ_ONCE(enabled) || !walk->pte || !walk->ptl ||
	    spin_is_contended(walk->ptl) || (vma->vm_flags & (VM_SPECIAL | VM_LOCKED)) ||
	    folio_test_active(focus) || !pte_young(ptep_get(walk->pte)))
		return;
	addr = walk->address;
	start = max(addr & PMD_MASK, vma->vm_start) >> PAGE_SHIFT;
	end = (min(addr | ~PMD_MASK, vma->vm_end - 1) >> PAGE_SHIFT) + 1;
	addr >>= PAGE_SHIFT;
	if (addr < start || addr >= end)
		return;
	look_window(addr, &start, &end);
	pte = walk->pte - (addr - start);
	if (observe)
		atomic64_inc(&walks);
	rcu_read_lock();
	for (i = start; i < end; i++, pte++) {
		struct folio *neighbor;
		struct page *page;
		pte_t entry;

		if (i == addr)
			continue;
		entry = ptep_get(pte);
		if (!pte_present(entry) || !pte_young(entry) || pte_special(entry) ||
		    pte_devmap(entry) || pte_protnone(entry))
			continue;
		page = vm_normal_page(vma, i << PAGE_SHIFT, entry);
		if (!page)
			continue;
		neighbor = page_folio(page);
		if (neighbor == focus || !folio_test_lru(neighbor) ||
		    folio_test_unevictable(neighbor))
			continue;
#ifdef CONFIG_LRU_GEN
		/* lru_gen_caps isn't a GKI export. A live generation is sufficient
		 * evidence to leave this window entirely to lru_gen_look_around().
		 */
		if (folio_lru_gen(neighbor) >= 0) {
			if (observe)
				atomic64_inc(&native);
			break;
		}
#endif
		if (folio_test_large(neighbor) || folio_nid(neighbor) != folio_nid(focus) ||
		    folio_memcg_rcu(neighbor) != folio_memcg_rcu(focus) ||
		    folio_test_referenced(neighbor) || folio_test_dropbehind(neighbor))
			continue;
		/* Only the first reference. No activation or LRU locks under PTL. */
		folio_set_referenced(neighbor);
		marked++;
	}
	rcu_read_unlock();
	if (observe && marked)
		atomic64_add(marked, &hints);
}

static int __init look_init(void)
{
	int ret = register_cloudengine_notifier(&config_nb);

	if (ret)
		return ret;
	reload_config();
	ret = register_trace_android_vh_look_around(around, NULL);
	if (ret)
		unregister_cloudengine_notifier(&config_nb);
	return ret;
}

static void __exit look_exit(void)
{
	unregister_cloudengine_notifier(&config_nb);
	unregister_trace_android_vh_look_around(around, NULL);
	tracepoint_synchronize_unregister();
}

module_init(look_init);
module_exit(look_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("X6833B bounded look-around for young neighboring folios");
