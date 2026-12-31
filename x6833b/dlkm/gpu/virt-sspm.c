// SPDX-License-Identifier: GPL-2.0-only
/* Diskless virt only. Check firmware messages against the synthetic DT. */
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <tinysys-scmi.h>
#include <sspm_define.h>
#include <mtk_qos_ipi.h>

#define WINDOW	0x71070000U

static struct scmi_device service;
static struct scmi_tinysys_info_st endpoint = { .sdev = &service };
static bool subscribed;
static unsigned int platform, qos, bind, gpu, errors;
module_param(platform, uint, 0444);
module_param(qos, uint, 0444);
module_param(bind, uint, 0444);
module_param(gpu, uint, 0444);
module_param(errors, uint, 0444);

struct scmi_tinysys_info_st *get_scmi_tinysys_info(void)
{
	return &endpoint;
}
EXPORT_SYMBOL(get_scmi_tinysys_info);

static int invalid(void)
{
	errors++;
	return -EINVAL;
}

int scmi_tinysys_common_set(const struct scmi_protocol_handle *ph, u32 feature_id,
			    u32 p1, u32 p2, u32 p3, u32 p4, u32 p5)
{
	if (ph != endpoint.ph || p5)
		return invalid();
	if (feature_id == 5 && p1 == PLT_INIT && p2 == WINDOW && p3 == 0x100100 && !p4) {
		platform++;
		return 0;
	}
	if (feature_id == 5 && p1 == 0xdead && platform && !(p2 | p3 | p4))
		return 0;
	if (feature_id != 1 || !subscribed)
		return invalid();
	switch (p1) {
	case QOS_IPI_QOS_ENABLE:
		if (p2 | p3 | p4)
			return invalid();
		qos++;
		return 0;
	case QOS_IPI_QOS_SHARE_INIT:
		if (!qos || !platform || p2 != WINDOW + 0x101900 || p3 != SZ_4K || p4)
			return invalid();
		bind++;
		return 0;
	case QOS_IPI_SETUP_GPU_INFO:
		if (!bind || p2 != WINDOW + 0x10d900 || p3 || p4 != SZ_4K)
			return invalid();
		gpu++;
		return 0;
	default:
		return invalid();
	}
}
EXPORT_SYMBOL(scmi_tinysys_common_set);

int scmi_tinysys_common_get(const struct scmi_protocol_handle *ph, u32 feature_id,
			    u32 p1, struct scmi_tinysys_status *rvalue)
{
	if (ph != endpoint.ph || !rvalue || feature_id != 1 || !qos || p1 != QOS_IPI_QOS_BOUND_ENABLE)
		return invalid();
	*rvalue = (struct scmi_tinysys_status){ .r1 = 0x207e8 };
	return 0;
}
EXPORT_SYMBOL(scmi_tinysys_common_get);

void scmi_tinysys_register_event_notifier(u32 feature_id, f_handler_t hand)
{
	if (feature_id != 1 || !hand)
		errors++;
	else
		subscribed = true;
}
EXPORT_SYMBOL(scmi_tinysys_register_event_notifier);

int scmi_tinysys_event_notify(u32 feature_id, u32 notify_enable)
{
	return feature_id == 1 && notify_enable == 1 && subscribed ? 0 : invalid();
}
EXPORT_SYMBOL(scmi_tinysys_event_notify);

static int __init virt_sspm_init(void)
{
	if (!of_machine_is_compatible("linux,dummy-virt") ||
	    !of_property_read_bool(of_root, "x6833b,sspm-ram"))
		return -ENODEV;
	service.dev.of_node = of_find_node_by_path("/virt-scmi");
	if (!service.dev.of_node)
		return -ENODEV;
	endpoint.ph = (struct scmi_protocol_handle *)&service;
	return 0;
}
module_init(virt_sspm_init);

static void __exit virt_sspm_exit(void)
{
	of_node_put(service.dev.of_node);
}
module_exit(virt_sspm_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("X6833B QEMU-only SSPM platform and QoS SCMI peer");
