// SPDX-License-Identifier: GPL-2.0-only
/* Actual GPUEB parser and lookup code. No mailbox, IRQ, power or firmware I/O. */
#include <linux/io.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/soc/mediatek/mtk_tinysys_ipi.h>
#include "ghpm_wrapper.h"
#include "gpueb_ipi.h"

static unsigned int cases, failures, allocations, live, fail_alloc_at, hardware_calls;
static void *owned[64];
static bool scripted_call;
static int on_result, send_result, off_result, wanted_len, wanted_opt;
static unsigned int call_steps;
static char call_order[4];
static u32 call_payload[8];
module_param(cases, uint, 0444);
module_param(failures, uint, 0444);

#define CHECK(expr) do { \
	cases++; \
	if (!(expr)) { \
		failures++; \
		pr_err("GPUEB-IPI-TABLE FAIL line=%d expr=%s\n", __LINE__, #expr); \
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
	if (fail_alloc_at == allocations)
		return NULL;
	if (n > 20 || size > 4096) {
		CHECK(false);
		return NULL;
	}
	return record_allocation(kcalloc(n, size, flags));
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

/* Parser tests must never reach suppliers. The separate wrapper test scripts
 * send/power results in RAM only, without claiming common-core/firmware evidence.
 * Mailbox/registration/MMIO suppliers always refuse every invocation.
 */
static int refused_probe(struct platform_device *pdev, struct mtk_mbox_device *mbdev,
			 unsigned int id)
{
	hardware_calls++;
	return -EOPNOTSUPP;
}

static int refused_smem(struct platform_device *pdev, struct mtk_mbox_device *mbdev,
		unsigned int id, void __iomem *base, void __iomem *set, void __iomem *clear,
		void __iomem *send, void __iomem *recv)
{
	hardware_calls++;
	return -EOPNOTSUPP;
}

static int refused_register(struct mtk_ipi_device *ipidev, struct platform_device *pdev,
			    struct mtk_mbox_device *mbdev, unsigned int count)
{
	hardware_calls++;
	return -EOPNOTSUPP;
}

static int refused_send(struct mtk_ipi_device *ipidev, int id, int opt,
			void *data, int len, unsigned long timeout)
{
	if (scripted_call) {
		CHECK(ipidev == get_gpueb_ipidev());
		CHECK(id == 0 && opt == wanted_opt && len == wanted_len);
		CHECK(data == call_payload && timeout == 123);
		CHECK(call_steps < sizeof(call_order));
		if (call_steps < sizeof(call_order))
			call_order[call_steps++] = 'S';
		return send_result;
	}
	hardware_calls++;
	return -EOPNOTSUPP;
}

static int refused_power(enum ghpm_state power, enum mfg0_off_state off,
			 enum gpueb_low_power_event event)
{
	if (scripted_call) {
		CHECK(off == MFG1_OFF);
		CHECK((power == GHPM_ON && event == SUSPEND_POWER_ON) ||
		      (power == GHPM_OFF && event == SUSPEND_POWER_OFF));
		CHECK(call_steps < sizeof(call_order));
		if (call_steps < sizeof(call_order))
			call_order[call_steps++] = power == GHPM_ON ? 'O' : 'F';
		return power == GHPM_ON ? on_result : off_result;
	}
	hardware_calls++;
	return -EOPNOTSUPP;
}

static void refused_monitor(struct mtk_ipi_device *ipidev)
{
	hardware_calls++;
}

static void __iomem *refused_map(struct device *dev, resource_size_t offset,
			       resource_size_t size)
{
	hardware_calls++;
	return NULL;
}

#undef EXPORT_SYMBOL
#undef EXPORT_SYMBOL_GPL
#define EXPORT_SYMBOL(name)
#define EXPORT_SYMBOL_GPL(name)
#pragma push_macro("kcalloc")
#undef kcalloc
#define kcalloc ram_calloc
#define kstrdup ram_strdup
#define kfree ram_free
#define mtk_mbox_probe refused_probe
#define mtk_smem_init refused_smem
#define mtk_ipi_device_register refused_register
#define mtk_ipi_send_compl refused_send
#define gpueb_ctrl refused_power
#define ipi_monitor_dump refused_monitor
#define devm_ioremap refused_map
#include "gpueb_ipi.c"
#undef devm_ioremap
#undef ipi_monitor_dump
#undef gpueb_ctrl
#undef mtk_ipi_send_compl
#undef mtk_ipi_device_register
#undef mtk_smem_init
#undef mtk_mbox_probe
#undef kfree
#undef kstrdup
#undef kcalloc
#pragma pop_macro("kcalloc")

/* Fixture-only release, no IPI core/raw-pointer clients/IRQs were registered. */
static void clear_fixture(void)
{
	unsigned int i;

	smp_store_release(&gpueb_ipi_tables_ready, false);
	for (i = 0; i < ARRAY_SIZE(gpueb_mbox_pin_send_name); i++) {
		ram_free(gpueb_mbox_pin_send_name[i]);
		ram_free(gpueb_mbox_pin_recv_name[i]);
		gpueb_mbox_pin_send_name[i] = gpueb_mbox_pin_recv_name[i] = NULL;
	}
	ram_free(gpueb_mboxdev.info_table);
	ram_free(gpueb_mboxdev.pin_send_table);
	ram_free(gpueb_mboxdev.pin_recv_table);
	memset(&gpueb_mboxdev, 0, sizeof(gpueb_mboxdev));
	gpueb_mbox_info = NULL;
	gpueb_mbox_pin_send = NULL;
	gpueb_mbox_pin_recv = NULL;
	g_mbox_size = g_slot_size = g_ts_mbox = 0;
	CHECK(!live);
}

static void unpublished(void)
{
	unsigned int i;

	CHECK(!gpueb_ipi_tables_ready);
	CHECK(!gpueb_mboxdev.info_table && !gpueb_mboxdev.count);
	CHECK(!gpueb_mboxdev.pin_send_table && !gpueb_mboxdev.send_count);
	CHECK(!gpueb_mboxdev.pin_recv_table && !gpueb_mboxdev.recv_count);
	CHECK(!gpueb_mbox_info && !gpueb_mbox_pin_send && !gpueb_mbox_pin_recv);
	CHECK(!g_mbox_size && !g_slot_size && !g_ts_mbox);
	CHECK(!live);
	CHECK(gpueb_get_send_PIN_ID_by_name("missing") == -ENODEV);
	CHECK(gpueb_get_recv_PIN_ID_by_name("missing") == -ENODEV);
	CHECK(gpueb_get_send_PIN_offset_by_name("missing") == -ENODEV);
	for (i = 0; i < ARRAY_SIZE(gpueb_mbox_pin_send_name); i++) {
		CHECK(!gpueb_mbox_pin_send_name[i]);
		CHECK(!gpueb_mbox_pin_recv_name[i]);
	}
}

static void published(struct device_node *node)
{
	u32 used[16] = { 0 }, row[5], mboxes, size, ts;
	unsigned int i, j, direction, words, count = gpueb_mboxdev.send_count;
	const char *name;

	CHECK(!of_property_read_u32(node, "mbox-count", &mboxes));
	CHECK(!of_property_read_u32(node, "mbox-size", &size));
	CHECK(!of_property_read_u32(node, "ts-mbox", &ts));
	CHECK(gpueb_ipi_tables_ready && gpueb_mboxdev.count == mboxes);
	CHECK(gpueb_mbox_info == gpueb_mboxdev.info_table);
	CHECK(gpueb_mbox_pin_send == gpueb_mboxdev.pin_send_table);
	CHECK(gpueb_mbox_pin_recv == gpueb_mboxdev.pin_recv_table);
	CHECK(gpueb_get_ts_mbox() == ts && get_gpueb_slot_size() == 4);
	CHECK(g_mbox_size == size && count == gpueb_mboxdev.recv_count);
	CHECK(live == 3 + 2 * count);
	for (i = 0; i < mboxes; i++) {
		CHECK(gpueb_mbox_info[i].id == i);
		CHECK(gpueb_mbox_info[i].slot == size);
		CHECK(gpueb_mbox_info[i].irq_num == -1 && !gpueb_mbox_info[i].enable);
	}
	for (direction = 0; direction < 2; direction++) {
		const char *table = direction ? "recv-table" : "send-table";
		const char *names = direction ? "recv-name-table" : "send-name-table";

		words = direction ? 5 : 3;
		for (i = 0; i < count; i++) {
			for (j = 0; j < words; j++)
				CHECK(!of_property_read_u32_index(node, table, i * words + j, &row[j]));
			CHECK(!of_property_read_string_index(node, names, i, &name));
			if (direction) {
				struct mtk_mbox_pin_recv *pin = &gpueb_mbox_pin_recv[i];

				CHECK(pin->chan_id == row[0] && pin->pin_index == row[0]);
				CHECK(pin->mbox == row[1] && pin->msg_size == row[2]);
				CHECK(pin->offset == used[row[1]]);
				CHECK(pin->recv_opt == row[3] && pin->cb_ctx_opt == row[4]);
				CHECK(gpueb_mbox_pin_recv_name[i] != name);
				CHECK(!strcmp(gpueb_mbox_pin_recv_name[i], name));
				CHECK(gpueb_get_recv_PIN_ID_by_name((char *)name) == row[0]);
			} else {
				struct mtk_mbox_pin_send *pin = &gpueb_mbox_pin_send[i];

				CHECK(pin->chan_id == row[0] && pin->pin_index == row[0]);
				CHECK(pin->mbox == row[1] && pin->msg_size == row[2]);
				CHECK(pin->offset == used[row[1]]);
				CHECK(gpueb_mbox_pin_send_name[i] != name);
				CHECK(!strcmp(gpueb_mbox_pin_send_name[i], name));
				CHECK(gpueb_get_send_PIN_ID_by_name((char *)name) == row[0]);
				CHECK(gpueb_get_send_PIN_offset_by_name((char *)name) == used[row[1]]);
			}
			used[row[1]] += row[2];
		}
	}
	CHECK(gpueb_get_send_PIN_ID_by_name("missing") == -ENOENT);
	CHECK(gpueb_get_recv_PIN_ID_by_name("missing") == -ENOENT);
	CHECK(gpueb_get_send_PIN_offset_by_name("missing") == -ENOENT);
}

struct parser_thread {
	struct platform_device *pdev;
	struct completion *start;
	struct completion done;
	int result;
};

static int parse_thread(void *data)
{
	struct parser_thread *thread = data;

	wait_for_completion(thread->start);
	thread->result = gpueb_ipi_table_init(thread->pdev);
	complete(&thread->done);
	/* Keep task_struct and module text alive until the owner joins us. */
	while (!kthread_should_stop()) {
		set_current_state(TASK_INTERRUPTIBLE);
		if (!kthread_should_stop())
			schedule();
	}
	__set_current_state(TASK_RUNNING);
	return 0;
}

static void parallel_init(struct platform_device *pdev)
{
	DECLARE_COMPLETION_ONSTACK(start);
	struct parser_thread args[2];
	struct task_struct *threads[2];
	unsigned int i, made = 0;

	for (i = 0; i < 2; i++) {
		args[i].pdev = pdev;
		args[i].start = &start;
		init_completion(&args[i].done);
		threads[i] = kthread_run(parse_thread, &args[i], "gpueb-table-test");
		CHECK(!IS_ERR(threads[i]));
		if (IS_ERR(threads[i]))
			break;
		made++;
	}
	complete_all(&start);
	for (i = 0; i < made; i++) {
		wait_for_completion(&args[i].done);
		kthread_stop(threads[i]);
	}
	if (made == 2)
		CHECK((args[0].result == 0 && args[1].result == -EBUSY) ||
		      (args[1].result == 0 && args[0].result == -EBUSY));
	if (gpueb_ipi_tables_ready)
		published(pdev->dev.of_node);
	clear_fixture();
}

static void start_call(int on, int send, int off, int opt, int len)
{
	on_result = on;
	send_result = send;
	off_result = off;
	wanted_opt = opt;
	wanted_len = len;
	call_steps = 0;
	memset(call_order, 0, sizeof(call_order));
}

static int send_call(int id, int opt, void *data, int len)
{
	return mtk_ipi_send_compl_to_gpueb(id, opt, data, len, 123);
}

static void wrapper_tests(void)
{
	static struct mtk_ipi_chan_table channels[20];
	static const int on_status[] = { 0, -EIO, GHPM_ERR, GHPM_PWR_STATE_ERR };
	static const int send_status[] = { 0, IPI_DEV_ILLEGAL, IPI_DUPLEX, IPI_UNAVAILABLE,
		IPI_NO_MSGBUF, IPI_NO_MEMORY, IPI_PIN_BUSY, IPI_COMPL_TIMEOUT,
		IPI_PRE_CB_FAIL, IPI_POST_CB_FAIL, IPI_FAKE_SIGNAL, IPI_RPMSG_ERR, 1, INT_MAX, INT_MIN };
	static const int off_status[] = { 0, -EREMOTEIO, GHPM_ERR };
	struct mtk_mbox_pin_send *send;
	struct mtk_mbox_pin_recv *recv;
	unsigned long flags;
	unsigned int i, j, k, opt;
	int ret;

	/* Only model the common core's published channel associations. No RPMSG
	 * devices, IRQs or real power/firmware are registered by this fixture.
	 */
	memset(channels, 0, sizeof(channels));
	for (i = 0; i < gpueb_mboxdev.send_count; i++)
		channels[gpueb_mbox_pin_send[i].chan_id].pin_send = &gpueb_mbox_pin_send[i];
	for (i = 0; i < gpueb_mboxdev.recv_count; i++) {
		channels[gpueb_mbox_pin_recv[i].chan_id].pin_recv = &gpueb_mbox_pin_recv[i];
		gpueb_mbox_pin_recv[i].pin_buf = call_payload;
	}
	scripted_call = true;
	start_call(0, 0, 0, IPI_SEND_WAIT, 1);
	CHECK(send_call(0, IPI_SEND_WAIT, call_payload, 1) == -ENODEV);
	gpueb_ipidev.ipi_inited = 1;
	CHECK(send_call(0, IPI_SEND_WAIT, call_payload, 1) == -ENODEV);
	gpueb_ipidev.table = channels;
	smp_store_release(&gpueb_ipi_tables_ready, false);
	CHECK(send_call(0, IPI_SEND_WAIT, call_payload, 1) == -ENODEV);
	smp_store_release(&gpueb_ipi_tables_ready, true);
	CHECK(send_call(-1, IPI_SEND_WAIT, call_payload, 1) == -EINVAL);
	CHECK(send_call(INT_MIN, IPI_SEND_WAIT, call_payload, 1) == -EINVAL);
	for (i = gpueb_mboxdev.send_count; i <= 255; i++)
		CHECK(send_call(i, IPI_SEND_WAIT, call_payload, 1) == -EINVAL);
	CHECK(send_call(INT_MAX, IPI_SEND_WAIT, call_payload, 1) == -EINVAL);
	CHECK(send_call(0, -1, call_payload, 1) == -EINVAL);
	CHECK(send_call(0, 2, call_payload, 1) == -EINVAL);
	CHECK(send_call(0, IPI_SEND_WAIT, NULL, 1) == -EINVAL);
	CHECK(send_call(0, IPI_SEND_WAIT, call_payload, -1) == -EINVAL);
	CHECK(send_call(0, IPI_SEND_WAIT, call_payload, INT_MIN) == -EINVAL);
	CHECK(send_call(0, IPI_SEND_WAIT, call_payload, INT_MAX) == IPI_NO_MEMORY);
	send = channels[0].pin_send;
	recv = channels[0].pin_recv;
	CHECK(send_call(0, IPI_SEND_WAIT, call_payload, send->msg_size + 1) == IPI_NO_MEMORY);
	channels[0].pin_send = NULL;
	CHECK(send_call(0, IPI_SEND_WAIT, call_payload, 1) == IPI_UNAVAILABLE);
	channels[0].pin_send = send;
	channels[0].pin_recv = NULL;
	CHECK(send_call(0, IPI_SEND_WAIT, call_payload, 1) == IPI_UNAVAILABLE);
	channels[0].pin_recv = recv;
	recv->pin_buf = NULL;
	CHECK(send_call(0, IPI_SEND_WAIT, call_payload, 1) == IPI_NO_MSGBUF);
	recv->pin_buf = call_payload;
	preempt_disable();
	ret = send_call(0, IPI_SEND_WAIT, call_payload, 1);
	preempt_enable();
	CHECK(ret == -EWOULDBLOCK);
	local_irq_save(flags);
	ret = send_call(0, IPI_SEND_WAIT, call_payload, 1);
	local_irq_restore(flags);
	CHECK(ret == -EWOULDBLOCK);
	CHECK(!call_steps);

	for (opt = IPI_SEND_WAIT; opt <= IPI_SEND_POLLING; opt++) {
		for (i = 0; i < ARRAY_SIZE(on_status); i++) {
			for (j = 0; j < ARRAY_SIZE(send_status); j++) {
				for (k = 0; k < ARRAY_SIZE(off_status); k++) {
					start_call(on_status[i], send_status[j], off_status[k], opt, 1);
					ret = send_call(0, opt, call_payload, 1);
					CHECK(ret == (on_status[i] ? on_status[i] :
					      send_status[j] ? send_status[j] : off_status[k]));
					CHECK(call_steps == (on_status[i] ? 1 : 3));
					CHECK(!memcmp(call_order, on_status[i] ? "O" : "OSF", call_steps));
				}
			}
		}
	}
	start_call(0, 0, 0, IPI_SEND_POLLING, 0);
	local_irq_save(flags);
	ret = send_call(0, IPI_SEND_POLLING, call_payload, 0);
	local_irq_restore(flags);
	CHECK(!ret && call_steps == 3 && !memcmp(call_order, "OSF", 3));
	start_call(0, 0, 0, IPI_SEND_WAIT, send->msg_size);
	CHECK(!send_call(0, IPI_SEND_WAIT, call_payload, send->msg_size));
	CHECK(call_steps == 3 && !memcmp(call_order, "OSF", 3));
	scripted_call = false;
	gpueb_ipidev.ipi_inited = 0;
	gpueb_ipidev.table = NULL;
	for (i = 0; i < gpueb_mboxdev.recv_count; i++)
		gpueb_mbox_pin_recv[i].pin_buf = NULL;
}

static int __init gpueb_ipi_table_test_init(void)
{
	struct device_node *marker, *node;
	struct platform_device *pdev;
	const char *model;
	u32 expected;
	unsigned int nodes = 0, before;
	int ret;

	marker = of_find_node_by_path("/gpueb-ipi-table-fixture");
	if (!marker)
		return -ENODEV;
	if (of_property_read_string(of_root, "model", &model) || strcmp(model, "linux,dummy-virt")) {
		of_node_put(marker);
		return -ENODEV;
	}
	pdev = platform_device_alloc("gpueb-ipi-table-ram-only", -1);
	if (!pdev) {
		of_node_put(marker);
		return -ENOMEM;
	}
	CHECK(gpueb_ipi_table_init(NULL) == -EINVAL);
	CHECK(gpueb_ipi_init(NULL) == -EINVAL);
	CHECK(gpueb_ipi_table_init(pdev) == -EINVAL);
	CHECK(gpueb_get_send_PIN_ID_by_name(NULL) == -EINVAL);
	CHECK(gpueb_get_recv_PIN_ID_by_name(NULL) == -EINVAL);
	CHECK(gpueb_get_send_PIN_offset_by_name(NULL) == -EINVAL);
	unpublished();
	for_each_child_of_node(marker, node) {
		nodes++;
		allocations = fail_alloc_at = 0;
		of_property_read_u32(node, "test,fail-allocation", &fail_alloc_at);
		if (of_property_read_u32(node, "test,expected-error", &expected)) {
			CHECK(false);
			continue;
		}
		pdev->dev.of_node = node;
		ret = gpueb_ipi_table_init(pdev);
		if (ret != (int)expected)
			pr_err("GPUEB-IPI-TABLE case=%pOF ret=%d expected=%d\n", node, ret, (int)expected);
		CHECK(ret == (int)expected);
		if (!ret) {
			published(node);
			before = allocations;
			CHECK(gpueb_ipi_table_init(pdev) == -EBUSY);
			CHECK(gpueb_ipi_init(pdev) == -EBUSY);
			CHECK(allocations == before);
		} else {
			unpublished();
			if (fail_alloc_at)
				CHECK(allocations == fail_alloc_at);
			else
				CHECK(!allocations);
			allocations = 0;
			CHECK(gpueb_ipi_init(pdev) == (int)expected);
			unpublished();
		}
		CHECK(!hardware_calls);
		if (!ret && of_property_read_bool(node, "test,wrapper"))
			wrapper_tests();
		clear_fixture();
		if (!ret && of_property_read_bool(node, "test,parallel")) {
			allocations = 0;
			parallel_init(pdev);
		}
	}
	pdev->dev.of_node = NULL;
	platform_device_put(pdev);
	of_node_put(marker);
	CHECK(nodes >= 50);
	CHECK(!hardware_calls);
	pr_info("GPUEB-IPI-TABLE done nodes=%u cases=%u failures=%u\n", nodes, cases, failures);
	return failures ? -EINVAL : 0;
}

static void __exit gpueb_ipi_table_test_exit(void)
{
}

module_init(gpueb_ipi_table_test_init);
module_exit(gpueb_ipi_table_test_exit);
MODULE_LICENSE("GPL");
