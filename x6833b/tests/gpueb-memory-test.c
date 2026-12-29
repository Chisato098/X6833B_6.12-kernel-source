// SPDX-License-Identifier: GPL-2.0-only
/* Actual OF parser/getters; only allocation/mapping are fault-injected into RAM. */
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

static void __iomem *ram_map(phys_addr_t base, size_t size);
static void *ram_calloc(size_t n, size_t size, gfp_t flags);
static char *ram_strdup(const char *s, gfp_t flags);
static void ram_free(const void *ptr);

#undef EXPORT_SYMBOL_GPL
#define EXPORT_SYMBOL_GPL(symbol)
#undef RESERVEDMEM_OF_DECLARE
#define RESERVEDMEM_OF_DECLARE(name, compat, fn)
#pragma push_macro("ioremap_wc")
#pragma push_macro("kcalloc")
#undef ioremap_wc
#undef kcalloc
#define ioremap_wc ram_map
#define kcalloc ram_calloc
#define kstrdup ram_strdup
#define kfree ram_free
#include "gpueb_reserved_mem.c"
#undef ioremap_wc
#undef kcalloc
#undef kstrdup
#undef kfree
#pragma pop_macro("kcalloc")
#pragma pop_macro("ioremap_wc")

static unsigned int cases, failures, maps, allocations, live, fail_alloc_at;
static bool fail_map;
static void *mapped, *owned[32];
module_param(cases, uint, 0444);
module_param(failures, uint, 0444);

#define CHECK(expr) do { \
	cases++; \
	if (!(expr)) { \
		failures++; \
		pr_err("GPUEB-MEMORY FAIL line=%d expr=%s\n", __LINE__, #expr); \
	} \
} while (0)

static void *record_allocation(void *ptr)
{
	unsigned int i;

	if (!ptr)
		return NULL;
	for (i = 0; i < ARRAY_SIZE(owned); i++) {
		if (!owned[i]) {
			owned[i] = ptr;
			live++;
			return ptr;
		}
	}
	CHECK(false);
	kfree(ptr);
	return NULL;
}

static void *ram_calloc(size_t n, size_t size, gfp_t flags)
{
	allocations++;
	return fail_alloc_at == allocations ? NULL : record_allocation(kcalloc(n, size, flags));
}

static char *ram_strdup(const char *s, gfp_t flags)
{
	allocations++;
	return fail_alloc_at == allocations ? NULL : record_allocation(kstrdup(s, flags));
}

static void ram_free(const void *ptr)
{
	unsigned int i;

	if (!ptr)
		return;
	for (i = 0; i < ARRAY_SIZE(owned); i++) {
		if (owned[i] == ptr) {
			owned[i] = NULL;
			live--;
			kfree(ptr);
			return;
		}
	}
	CHECK(false);
}

static void __iomem *ram_map(phys_addr_t base, size_t size)
{
	maps++;
	CHECK(base >= GPUEB_MEM_WINDOW_START && base < GPUEB_MEM_WINDOW_END);
	CHECK(size && size <= GPUEB_MEM_WINDOW_END - base);
	if (fail_map || size > 4096)
		return NULL;
	CHECK(!mapped);
	mapped = kzalloc(size, GFP_KERNEL);
	return (void __iomem *)mapped;
}

/* Fixture-only reset, with NO clients, IRQs, logger or published driver active. */
static void clear_fixture(void)
{
	unsigned int i, count = gpueb_mem_num;

	smp_store_release(&gpueb_mem_num, 0);
	for (i = 0; i < count; i++) {
		ram_free(gpueb_reserve_mblock_ary_name[i]);
		gpueb_reserve_mblock_ary_name[i] = NULL;
	}
	ram_free(gpueb_reserve_mblock_ary);
	gpueb_reserve_mblock_ary = NULL;
	gpueb_mem_base_phys = gpueb_mem_base_virt = gpueb_mem_size = 0;
	kfree(mapped);
	mapped = NULL;
	CHECK(!live);
}

static void getters(struct device_node *node)
{
	const char *names, *table, *name;
	u32 sizes[GPUEB_MEM_MAX_BLOCKS] = { 0 }, id, size;
	unsigned int i, count = gpueb_mem_num;
	u64 base, off = 0;

	CHECK(!of_property_read_u64(node, "gpueb_mem_addr", &base));
	table = of_find_property(node, "gpueb_mem_table", NULL) ? "gpueb_mem_table" : "gpueb-mem-table";
	names = !strcmp(table, "gpueb_mem_table") ? "gpueb_mem_name_table" : "gpueb-mem-name-table";
	for (i = 0; i < count; i++) {
		CHECK(!of_property_read_u32_index(node, table, i * 2, &id));
		CHECK(!of_property_read_u32_index(node, table, i * 2 + 1, &size));
		if (id < ARRAY_SIZE(sizes))
			sizes[id] = size;
	}
	for (i = 0; i < count; i++) {
		CHECK(!of_property_read_string_index(node, names, i, &name));
		CHECK(gpueb_get_reserve_mem_phys(i) == base + off);
		CHECK(gpueb_get_reserve_mem_size(i) == sizes[i]);
		CHECK(gpueb_get_reserve_mem_virt(i) == (unsigned long)mapped + off);
		CHECK(gpueb_get_reserve_mem_phys_by_name((char *)name) == base + off);
		CHECK(gpueb_get_reserve_mem_size_by_name((char *)name) == sizes[i]);
		CHECK(gpueb_get_reserve_mem_virt_by_name((char *)name) == (unsigned long)mapped + off);
		off += sizes[i];
	}
	for (i = count; i <= 255; i++) {
		CHECK(!gpueb_get_reserve_mem_phys(i));
		CHECK(!gpueb_get_reserve_mem_virt(i));
		CHECK(!gpueb_get_reserve_mem_size(i));
	}
	CHECK(!gpueb_get_reserve_mem_phys(U32_MAX));
	CHECK(!gpueb_get_reserve_mem_virt(U32_MAX));
	CHECK(!gpueb_get_reserve_mem_size(U32_MAX));
	CHECK(!gpueb_get_reserve_mem_phys_by_name(NULL));
	CHECK(!gpueb_get_reserve_mem_virt_by_name(NULL));
	CHECK(!gpueb_get_reserve_mem_size_by_name(NULL));
	CHECK(!gpueb_get_reserve_mem_phys_by_name("absent"));
	CHECK(!gpueb_get_reserve_mem_virt_by_name("absent"));
	CHECK(!gpueb_get_reserve_mem_size_by_name("absent"));
}

static int __init gpueb_memory_test_init(void)
{
	struct device_node *marker, *node;
	struct platform_device *pdev;
	const char *model;
	u32 expected, wanted_maps;
	unsigned int before, nodes = 0;
	int ret;

	(void)gpueb_reserve_mem_of_init;
	marker = of_find_node_by_path("/gpueb-memory-fixture");
	if (!marker)
		return -ENODEV;
	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt")) {
		of_node_put(marker);
		return -ENODEV;
	}
	pdev = platform_device_alloc("gpueb-memory-ram-only", -1);
	if (!pdev) {
		of_node_put(marker);
		return -ENOMEM;
	}
	CHECK(gpueb_reserved_mem_init(NULL) == -EINVAL);
	CHECK(gpueb_reserved_mem_init(pdev) == -EINVAL);
	for_each_child_of_node(marker, node) {
		nodes++;
		maps = allocations = fail_alloc_at = 0;
		fail_map = of_property_read_bool(node, "test,fail-map");
		of_property_read_u32(node, "test,fail-allocation", &fail_alloc_at);
		if (of_property_read_u32(node, "test,expected-error", &expected) ||
		    of_property_read_u32(node, "test,expected-maps", &wanted_maps)) {
			CHECK(false);
			continue;
		}
		pdev->dev.of_node = node;
		ret = gpueb_reserved_mem_init(pdev);
		CHECK(ret == (int)expected);
		CHECK(maps == wanted_maps);
		if (!ret) {
			CHECK(gpueb_mem_num && gpueb_reserve_mblock_ary && mapped);
			getters(node);
			before = maps;
			CHECK(gpueb_reserved_mem_init(pdev) == -EBUSY);
			CHECK(maps == before);
		} else {
			CHECK(!gpueb_mem_num && !gpueb_reserve_mblock_ary && !mapped && !live);
			CHECK(!gpueb_mem_base_phys && !gpueb_mem_base_virt && !gpueb_mem_size);
			CHECK(!gpueb_get_reserve_mem_phys(0));
			CHECK(!gpueb_get_reserve_mem_virt_by_name(NULL));
		}
		clear_fixture();
	}
	pdev->dev.of_node = NULL;
	platform_device_put(pdev);
	of_node_put(marker);
	CHECK(nodes >= 15);
	pr_info("GPUEB-MEMORY cases=%u failures=%u nodes=%u\n", cases, failures, nodes);
	return failures ? -EINVAL : 0;
}

static void __exit gpueb_memory_test_exit(void) { }
module_init(gpueb_memory_test_init);
module_exit(gpueb_memory_test_exit);
MODULE_LICENSE("GPL");
