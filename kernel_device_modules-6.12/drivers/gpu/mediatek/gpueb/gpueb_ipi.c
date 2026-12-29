// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2019 MediaTek Inc.
 */

/**
 * @file    gpueb_ipi_init.c
 * @brief   IPI init flow for gpueb
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/interrupt.h>
#include <linux/proc_fs.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/uaccess.h>
#include <linux/random.h>
#include <linux/seq_file.h>
#include <linux/pm_runtime.h>
#include <linux/vmalloc.h>
#include <mboot_params.h>

#include "gpueb_ipi.h"
#include "gpueb_helper.h"
#include "ghpm_wrapper.h"

// MTK common IPI/MBOX
#include <linux/soc/mediatek/mtk_tinysys_ipi.h>
#include <linux/soc/mediatek/mtk-mbox.h>

struct mtk_mbox_device   gpueb_mboxdev;
struct mtk_ipi_device    gpueb_ipidev;
struct mtk_mbox_info     *gpueb_mbox_info;
struct mtk_mbox_pin_send *gpueb_mbox_pin_send;
struct mtk_mbox_pin_recv *gpueb_mbox_pin_recv;
const char *gpueb_mbox_pin_send_name[20];
const char *gpueb_mbox_pin_recv_name[20];
unsigned int g_mbox_size = 0;
unsigned int g_slot_size = 0;
unsigned int g_ts_mbox;
static void __iomem *g_gpueb_mbox_ipi;
static DEFINE_MUTEX(gpueb_ipi_table_lock);
static bool gpueb_ipi_tables_ready;

/* These bounds come from the common mailbox ABI, not a firmware layout:
 * four-bit mailbox IDs, twenty-bit slot offsets, 32-bit doorbells, 4-byte slots.
 * The GPUEB name arrays impose the smaller twenty-channel limit.
 */
#define GPUEB_MBOX_MAX 16U
#define GPUEB_MBOX_MAX_SLOTS (1U << 20)

struct gpueb_ipi_dt_pin {
	u32 id, mbox, size, recv_opt, cb_opt;
	const char *name;
};

#if IPI_TEST
struct test_msg {
	int msg;
	int padding[3];
} msg_tx[32], msg_rx[32];
#endif

static int gpueb_ipi_table_init(struct platform_device *pdev)
{
	static const char *const scalar_names[] = {
		"mbox-count", "mbox-size", "slot-size", "ts-mbox",
	};
	const char *send_names[ARRAY_SIZE(gpueb_mbox_pin_send_name)] = { 0 };
	const char *recv_names[ARRAY_SIZE(gpueb_mbox_pin_recv_name)] = { 0 };
	struct gpueb_ipi_dt_pin send[ARRAY_SIZE(send_names)] = { 0 };
	struct gpueb_ipi_dt_pin recv[ARRAY_SIZE(recv_names)] = { 0 };
	struct mtk_mbox_device draft = { .name = GPUEB_MBOXDEV_NAME };
	struct device_node *node;
	u32 scalars[ARRAY_SIZE(scalar_names)], used[GPUEB_MBOX_MAX] = { 0 };
	u32 row[5], seen;
	unsigned int direction, i, j, words, count;
	int send_elems, recv_elems, ret = -EINVAL;

	if (!pdev || !pdev->dev.of_node)
		return -EINVAL;
	node = pdev->dev.of_node;
	mutex_lock(&gpueb_ipi_table_lock);
	if (gpueb_ipi_tables_ready) {
		ret = -EBUSY;
		goto out;
	}
	for (i = 0; i < ARRAY_SIZE(scalar_names); i++) {
		if (of_property_count_u32_elems(node, scalar_names[i]) != 1 ||
		    of_property_read_u32(node, scalar_names[i], &scalars[i]))
			goto out;
	}
	if (!scalars[0] || scalars[0] > GPUEB_MBOX_MAX ||
	    !scalars[1] || scalars[1] > GPUEB_MBOX_MAX_SLOTS ||
	    scalars[2] != MBOX_SLOT_SIZE || scalars[3] >= scalars[0])
		goto out;
	send_elems = of_property_count_u32_elems(node, "send-table");
	recv_elems = of_property_count_u32_elems(node, "recv-table");
	if (send_elems <= 0 || send_elems % 3 || recv_elems <= 0 || recv_elems % 5 ||
	    send_elems / 3 > ARRAY_SIZE(send) || recv_elems / 5 > ARRAY_SIZE(recv) ||
	    send_elems / 3 != recv_elems / 5)
		goto out;
	count = send_elems / 3;
	if (of_property_count_strings(node, "send-name-table") != count ||
	    of_property_count_strings(node, "recv-name-table") != count)
		goto out;

	/* Validate full-width cells before bitfield assignments, allocations, or
	 * mailbox probes. Offsets preserve DT row order: send rows, then receive.
	 * The IPI core indexes its channel array directly with each chan_id.
	 */
	for (direction = 0; direction < 2; direction++) {
		struct gpueb_ipi_dt_pin *pins = direction ? recv : send;
		const char *table = direction ? "recv-table" : "send-table";
		const char *names = direction ? "recv-name-table" : "send-name-table";

		seen = 0;
		words = direction ? 5 : 3;
		for (i = 0; i < count; i++) {
			for (j = 0; j < words; j++) {
				if (of_property_read_u32_index(node, table, i * words + j, &row[j]))
					goto out;
			}
			if (row[0] >= count || (seen & BIT(row[0])) || row[1] >= scalars[0] ||
			    !row[2] || row[2] > scalars[1] - used[row[1]] ||
			    (direction && (row[3] > MBOX_RECV_ACK || row[4] > MBOX_CB_IN_PROCESS)))
				goto out;
			if (of_property_read_string_index(node, names, i, &pins[i].name) ||
			    !pins[i].name[0])
				goto out;
			for (j = 0; j < i; j++) {
				if (!strcmp(pins[i].name, pins[j].name))
					goto out;
			}
			pins[i].id = row[0];
			pins[i].mbox = row[1];
			pins[i].size = row[2];
			pins[i].recv_opt = direction ? row[3] : 0;
			pins[i].cb_opt = direction ? row[4] : 0;
			seen |= BIT(row[0]);
			used[row[1]] += row[2];
		}
	}

	ret = -ENOMEM;
	draft.info_table = kcalloc(scalars[0], sizeof(*draft.info_table), GFP_KERNEL);
	if (!draft.info_table)
		goto free_draft;
	draft.pin_send_table = kcalloc(count, sizeof(*draft.pin_send_table), GFP_KERNEL);
	if (!draft.pin_send_table)
		goto free_draft;
	draft.pin_recv_table = kcalloc(count, sizeof(*draft.pin_recv_table), GFP_KERNEL);
	if (!draft.pin_recv_table)
		goto free_draft;
	draft.count = scalars[0];
	draft.send_count = draft.recv_count = count;
	for (i = 0; i < draft.count; i++) {
		draft.info_table[i].id = i;
		draft.info_table[i].slot = scalars[1];
		draft.info_table[i].irq_num = -1;
		draft.info_table[i].opt = MBOX_OPT_SMEM;
	}
	memset(used, 0, sizeof(used));
	for (i = 0; i < count; i++) {
		struct mtk_mbox_pin_send *pin = &draft.pin_send_table[i];

		send_names[i] = kstrdup(send[i].name, GFP_KERNEL);
		if (!send_names[i])
			goto free_draft;
		pin->chan_id = pin->pin_index = send[i].id;
		pin->mbox = send[i].mbox;
		pin->msg_size = send[i].size;
		pin->offset = used[send[i].mbox];
		used[send[i].mbox] += send[i].size;
	}
	for (i = 0; i < count; i++) {
		struct mtk_mbox_pin_recv *pin = &draft.pin_recv_table[i];

		recv_names[i] = kstrdup(recv[i].name, GFP_KERNEL);
		if (!recv_names[i])
			goto free_draft;
		pin->chan_id = pin->pin_index = recv[i].id;
		pin->mbox = recv[i].mbox;
		pin->msg_size = recv[i].size;
		pin->recv_opt = recv[i].recv_opt;
		pin->cb_ctx_opt = recv[i].cb_opt;
		pin->offset = used[recv[i].mbox];
		used[recv[i].mbox] += recv[i].size;
	}
	gpueb_mboxdev = draft;
	gpueb_mbox_info = draft.info_table;
	gpueb_mbox_pin_send = draft.pin_send_table;
	gpueb_mbox_pin_recv = draft.pin_recv_table;
	memcpy(gpueb_mbox_pin_send_name, send_names, sizeof(send_names));
	memcpy(gpueb_mbox_pin_recv_name, recv_names, sizeof(recv_names));
	g_mbox_size = scalars[1];
	g_slot_size = scalars[2];
	g_ts_mbox = scalars[3];
	smp_store_release(&gpueb_ipi_tables_ready, true);
	ret = 0;
	goto out;

free_draft:
	for (i = 0; i < ARRAY_SIZE(send_names); i++) {
		kfree(send_names[i]);
		kfree(recv_names[i]);
	}
	kfree(draft.pin_recv_table);
	kfree(draft.pin_send_table);
	kfree(draft.info_table);
out:
	mutex_unlock(&gpueb_ipi_table_lock);
	return ret;
}

void gpueb_plat_ipi_timeout_cb(int ipi_id)
{
	gpueb_log_d(GPUEB_TAG, "Error: possible error IPI %d", ipi_id);

	ipi_monitor_dump(&gpueb_ipidev);
	//mtk_emidbg_dump();
	//BUG_ON(1);

	return;
}

int gpueb_ipi_init(struct platform_device *pdev)
{
	int i = 0;
	int ret;
	struct device *gpueb_dev;
	struct resource *res = NULL;

	if (!pdev)
		return -EINVAL;
	gpueb_dev = &pdev->dev;
	ret = gpueb_ipi_table_init(pdev);
	if (ret)
		return ret;

	// Create mbox dev
	gpueb_log_d(GPUEB_TAG, "mbox probe start");
	for (i = 0; i < gpueb_mboxdev.count; i++) {
		gpueb_mbox_info[i].mbdev = &gpueb_mboxdev;
		ret = mtk_mbox_probe(pdev, gpueb_mbox_info[i].mbdev, i);
		if (ret < 0 || gpueb_mboxdev.info_table[i].irq_num < 0) {
			gpueb_log_d(GPUEB_TAG, "mbox%d probe fail, ret = %d", i, ret);
			continue;
		}
	}

	gpueb_ipidev.name = "gpueb_ipidev";
	gpueb_ipidev.id = IPI_DEV_GPUEB;
	gpueb_ipidev.mbdev = &gpueb_mboxdev;
	gpueb_ipidev.timeout_handler = gpueb_plat_ipi_timeout_cb;

	/* initialize mbox (share memory) */
	for (i = 1; i < gpueb_mboxdev.count; i++) {
		ret = mtk_smem_init(pdev, gpueb_mbox_info[i].mbdev, i,
			gpueb_mbox_info[i].mbdev->info_table[i].base,
			gpueb_mbox_info[i].mbdev->info_table[i].set_irq_reg,
			gpueb_mbox_info[i].mbdev->info_table[i].clr_irq_reg,
			gpueb_mbox_info[i].mbdev->info_table[i].send_status_reg,
			gpueb_mbox_info[i].mbdev->info_table[i].recv_status_reg);
		if (ret) {
			gpueb_log_d(GPUEB_TAG, "mbox%d smem init fali, ret = %d", i, ret);
			return ret;
		}
	}

	/*
	 * IPI device register
	 *
	 * It must be noted that the number of GPUEB's
	 * send pin and receive pin are the same.
	 * If you need specific design on it, you must adjust
	 * the registered ipi num to the big one.
	 */
	ret = mtk_ipi_device_register(
			&gpueb_ipidev,
			pdev,
			&gpueb_mboxdev,
			gpueb_mboxdev.send_count);
	if (ret != IPI_ACTION_DONE) {
		gpueb_log_d(GPUEB_TAG, "ipi devcie register fail!");
		return ret;
	}
	gpueb_log_d(GPUEB_TAG, "mbox probe done");

#if IPI_TEST
	ret = gpueb_ipi_test_init();
	if (ret) {
		gpueb_log_i(GPUEB_TAG, "fail to init ipi register (%d)", ret);
		WARN_ON(1);
		return ret;
	}
#endif

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "mbox0_send");
	if (unlikely(!res)) {
		gpueb_log_i(GPUEB_TAG, "fail to get resource MBOX0_SEND");
		return -1;
	}
	g_gpueb_mbox_ipi = devm_ioremap(gpueb_dev, res->start, resource_size(res));
	if (unlikely(!g_gpueb_mbox_ipi)) {
		gpueb_log_i(GPUEB_TAG, "fail to ioremap MBOX0_SEND: 0x%llx", res->start);
		return -1;
	}

	return 0;
}

#if IPI_TEST
int gpueb_ipi_test_init(void)
{
	int ret = 0;
	int ipi = 0;
	unsigned int ipi_count = gpueb_mboxdev.send_count;

	/* Register IPI channel */
	for (ipi = 0; ipi < ipi_count; ipi++) {
		ret = mtk_ipi_register(&gpueb_ipidev,
				ipi,
				NULL,
				NULL,
				(void *)&msg_rx[ipi]);
		if (ret != IPI_ACTION_DONE) {
			gpueb_log_d(GPUEB_TAG, "ipi:#%d register fail! ret = %d",
					ipi, ret);
			if (ret == IPI_DUPLEX) {
				/* ipi already registered, unregister it and register again */
				gpueb_log_d(GPUEB_TAG, "ipi:#%d register: IPI_DUPLEX",
					ipi);
				ret = mtk_ipi_unregister(&gpueb_ipidev, ipi);
				if (ret != IPI_ACTION_DONE) {
					gpueb_log_d(GPUEB_TAG, "ipi:#%d unregister fail! ret = %d",
						ipi, ret);
					break;
				}
				ret = mtk_ipi_register(&gpueb_ipidev, ipi, NULL, NULL,
					(void *)&msg_rx[ipi]);
				if (ret != IPI_ACTION_DONE) {
					gpueb_log_d(GPUEB_TAG, "ipi:#%d register fail again! ret = %d",
						ipi, ret);
					break;
				}
			} else {
				break;
			}
		}
	}
	return ret;
}

int gpueb_ipi_send_compl_test(int ipi, int msg)
{
	int ret = 0;

	/* Test mtk_ipi_send_compl */
	msg_tx[ipi].msg = msg;
	gpueb_log_d(GPUEB_TAG, "ipi:#%d mtk_ipi_send_compl data: %d",
			ipi, msg_tx[ipi].msg);
	ret = mtk_ipi_send_compl(
		&gpueb_ipidev, // GPUEB's IPI device
		ipi, // Send channel
		0, // 0: wait, 1: polling
		(void *)&msg_tx[ipi], // Send data
		1, // 1 slot message = 1 * 4 = 4 bytes
		IPI_TIMEOUT_MS); // Timeout value in milisecond

	if (ret != IPI_ACTION_DONE) {
		gpueb_log_i(GPUEB_TAG, "IPI fail ret=%d", ret);
		return ret;
	}
	gpueb_log_d(GPUEB_TAG, "ipi:#%d ack data: %d",
			ipi, msg_rx[ipi].msg);

	return msg_rx[ipi].msg;
}

int gpueb_get_send_pin_count(void)
{
	return gpueb_mboxdev.send_count;
}
#endif

unsigned int gpueb_get_ts_mbox(void)
{
	return g_ts_mbox;
}

int gpueb_get_send_PIN_offset_by_name(char *send_PIN_name)
{
	int i;

	if (!send_PIN_name)
		return -EINVAL;
	if (!smp_load_acquire(&gpueb_ipi_tables_ready))
		return -ENODEV;
	for (i = 0; i < gpueb_mboxdev.send_count; i++) {
		if (!strcmp(gpueb_mbox_pin_send_name[i], send_PIN_name))
			return gpueb_mbox_pin_send[i].offset;
	}
	return -ENOENT;
}

int gpueb_get_send_PIN_ID_by_name(char *send_PIN_name)
{
	int i;

	if (!send_PIN_name)
		return -EINVAL;
	if (!smp_load_acquire(&gpueb_ipi_tables_ready))
		return -ENODEV;
	for (i = 0; i < gpueb_mboxdev.send_count; i++) {
		if (!strcmp(gpueb_mbox_pin_send_name[i], send_PIN_name))
			return gpueb_mbox_pin_send[i].chan_id;
	}
	return -ENOENT;
}
EXPORT_SYMBOL_GPL(gpueb_get_send_PIN_ID_by_name);

int gpueb_get_recv_PIN_ID_by_name(char *recv_PIN_name)
{
	int i;

	if (!recv_PIN_name)
		return -EINVAL;
	if (!smp_load_acquire(&gpueb_ipi_tables_ready))
		return -ENODEV;
	for (i = 0; i < gpueb_mboxdev.recv_count; i++) {
		if (!strcmp(gpueb_mbox_pin_recv_name[i], recv_PIN_name))
			return gpueb_mbox_pin_recv[i].chan_id;
	}
	return -ENOENT;
}
EXPORT_SYMBOL_GPL(gpueb_get_recv_PIN_ID_by_name);

void *get_gpueb_ipidev(void)
{
	return &gpueb_ipidev;
}
EXPORT_SYMBOL_GPL(get_gpueb_ipidev);

int get_gpueb_slot_size(void)
{
	return g_slot_size;
}
EXPORT_SYMBOL_GPL(get_gpueb_slot_size);

unsigned int gpueb_get_mbox1_irq(void)
{
	unsigned int val = 0;

	if (g_gpueb_mbox_ipi) {
		/* g_gpueb_mbox_ipi (0x13C62000) */
		/* GPUEB to APMCU IRQ[1] SW INT Status (0x13C62088) */
		val = readl(g_gpueb_mbox_ipi + 0x88);
	} else
		gpueb_log_i(GPUEB_TAG, "null g_gpueb_mbox_ipi");

	return val;
}
EXPORT_SYMBOL_GPL(gpueb_get_mbox1_irq);

void gpueb_clr_mbox1_irq(unsigned int val)
{
	if (g_gpueb_mbox_ipi) {
		/* g_gpueb_mbox_ipi (0x13C62000) */
		/* GPUEB to APMCU IRQ[1] SW INT Clear (0x13C62084) */
		writel(val, (g_gpueb_mbox_ipi + 0x84));
	} else
		gpueb_log_i(GPUEB_TAG, "null g_gpueb_mbox_ipi");
}
EXPORT_SYMBOL_GPL(gpueb_clr_mbox1_irq);

int mtk_ipi_send_compl_to_gpueb(int ipi_id, int opt, void *data, int len, unsigned long timeout)
{
	struct mtk_ipi_chan_table *channel;
	int ret, off_ret;

	gpueb_log_d(GHPM_TAG, "ENTRY, ipi_id=%d", ipi_id);

	/* The common IPI core indexes table[ipi_id] before checking the pin. Do
	 * not power up or enter it with an invalid request. This does not replace
	 * the parent's still-required registration/unbind lifetime exclusion.
	 */
	if (!smp_load_acquire(&gpueb_ipi_tables_ready) ||
	    !READ_ONCE(gpueb_ipidev.ipi_inited) || !gpueb_ipidev.table)
		return -ENODEV;
	if (ipi_id < 0 || ipi_id >= gpueb_mboxdev.send_count || !data || len < 0 ||
	    (opt != IPI_SEND_WAIT && opt != IPI_SEND_POLLING))
		return -EINVAL;
	channel = &gpueb_ipidev.table[ipi_id];
	if (!channel->pin_send || !channel->pin_recv)
		return IPI_UNAVAILABLE;
	if (!channel->pin_recv->pin_buf)
		return IPI_NO_MSGBUF;
	if (len > channel->pin_send->msg_size)
		return IPI_NO_MEMORY;
	/* Preserve len == 0 (the common core sends the configured full message).
	 * WAIT would BUG in the common core if invoked in atomic context.
	 */
	if (opt == IPI_SEND_WAIT && (in_atomic() || irqs_disabled()))
		return -EWOULDBLOCK;

	/* On mfg0 and gpueb */
	ret = gpueb_ctrl(GHPM_ON, MFG1_OFF, SUSPEND_POWER_ON);
	if (ret) {
		gpueb_log_e(GHPM_TAG, "gpueb on fail, return value=%d\n", ret);
		return ret;
	}

	gpueb_log_d(GHPM_TAG, "gpueb ctrl on finish and ready to mtk_ipi_send_compl");

	ret = mtk_ipi_send_compl(get_gpueb_ipidev(), ipi_id, opt, data, len, timeout);
	if (unlikely(ret != IPI_ACTION_DONE))
		gpueb_log_e(GHPM_TAG, "[ABORT] fail to send IPI: ipi_id=%d ret=%d", ipi_id, ret);

	/* Balance a successful acquire even when send/ACK fails. Do not replace
	 * the original send error with cleanup success (or a second failure).
	 */
	off_ret = gpueb_ctrl(GHPM_OFF, MFG1_OFF, SUSPEND_POWER_OFF);
	if (off_ret)
		gpueb_log_e(GHPM_TAG, "gpueb off fail, return value=%d\n", off_ret);

	gpueb_log_d(GHPM_TAG, "Exit, ipi_id=%d\n", ipi_id);

	return ret ? ret : off_ret;
}
EXPORT_SYMBOL(mtk_ipi_send_compl_to_gpueb);
