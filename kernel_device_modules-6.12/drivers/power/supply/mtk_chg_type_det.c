// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2022 MediaTek Inc.
 */

#include <dt-bindings/power/mtk-charger.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <tcpci_core.h>

#include "mtk_charger.h"
#include "mtk_chg_type_det.h"
#if IS_ENABLED(CONFIG_MTK_CHARGER)
#include "charger_class.h"
#endif /* CONFIG_MTK_CHARGER */

#define MTK_CTD_DRV_VERSION	"1.0.2_MTK"

struct mci_notifier_block {
	struct notifier_block nb;
	struct mtk_ctd_info *mci;
	unsigned int port;
	u8 flag;
};

/* Separate registrations make a partial failure reversible. */
static const u8 mtk_ctd_flags[] = {
	TCP_NOTIFY_TYPE_USB, TCP_NOTIFY_TYPE_VBUS, TCP_NOTIFY_TYPE_MISC,
};

struct mtk_ctd_info {
	struct device *dev;
	/* device tree */
	u32 nr_port;
#if IS_ENABLED(CONFIG_MTK_CHARGER)
	struct charger_device **chg_dev;
	bool *chg_shared;
#endif /* CONFIG_MTK_CHARGER */
	u32 *bc12_sel;
	struct power_supply **bc12_psy;
	/* typec notify */
	struct tcpc_device **tcpc;
	struct mci_notifier_block *pd_nb;
	unsigned int registered;
	/* chg det */
	int *typec_attach;
	unsigned long chrdet;
	unsigned long detached;
	wait_queue_head_t attach_wq;
	struct mutex attach_lock;
	struct task_struct *attach_task;
};

static int mtk_ctd_online(struct mtk_ctd_info *mci, unsigned int port, int attach)
{
	union power_supply_propval val = { .intval = ONLINE(port, attach) };
	int ret;

	if (!mci->bc12_psy[port])
		return 0;
	ret = power_supply_set_property(mci->bc12_psy[port], POWER_SUPPLY_PROP_ONLINE, &val);
	if (ret < 0)
		dev_notice(mci->dev, "port%u attach %d failed: %d\n", port, attach, ret);
	return ret;
}

static int typec_attach_thread(void *data)
{
	struct mtk_ctd_info *mci = data;
	int ret = 0, i = 0, attach = 0;
	bool detached;

	dev_info(mci->dev, "%s ++\n", __func__);
wait:
	ret = wait_event_interruptible(mci->attach_wq, READ_ONCE(mci->chrdet) ||
				       kthread_should_stop());
	if (kthread_should_stop() || ret) {
		dev_notice(mci->dev, "%s exits(%d)\n", __func__, ret);
		goto out;
	}

	for (i = 0; i < mci->nr_port; i++) {
		mutex_lock(&mci->attach_lock);
		detached = test_and_clear_bit(i, &mci->detached);
		if (test_and_clear_bit(i, &mci->chrdet))
			attach = mci->typec_attach[i];
		else
			attach = ATTACH_TYPE_MAX;
		mutex_unlock(&mci->attach_lock);
		if (attach == ATTACH_TYPE_MAX)
			continue;

		dev_info(mci->dev, "%s port%d attach = %d\n", __func__,
				   i, attach);

		/* A rapid reconnect must first cancel the old adapter's negotiation. */
		if (detached && attach != ATTACH_TYPE_NONE &&
		    mtk_ctd_online(mci, i, ATTACH_TYPE_NONE))
			continue;
		mtk_ctd_online(mci, i, attach);
	}
	goto wait;
out:
	dev_info(mci->dev, "%s --\n", __func__);

	return ret;
}

static void handle_typec_pd_attach(struct mtk_ctd_info *mci, int idx,
				   int attach)
{
	mutex_lock(&mci->attach_lock);
	dev_info(mci->dev, "%s port%d attach = %d --> %d\n", __func__,
			   idx, mci->typec_attach[idx], attach);
	if (mci->typec_attach[idx] == attach)
		goto skip;
	mci->typec_attach[idx] = attach;
	if (attach == ATTACH_TYPE_NONE)
		set_bit(idx, &mci->detached);
	set_bit(idx, &mci->chrdet);
	wake_up_interruptible(&mci->attach_wq);
skip:
	mutex_unlock(&mci->attach_lock);
}

static void handle_pd_rdy_attach(struct mtk_ctd_info *mci, int idx,
				 struct tcp_notify *noti)
{
	int attach;
	s64 watt;
	bool usb_comm = false;
	struct tcpm_remote_power_cap cap;

	switch (noti->pd_state.connected) {
	case PD_CONNECT_PE_READY_SNK:
	case PD_CONNECT_PE_READY_SNK_PD30:
	case PD_CONNECT_PE_READY_SNK_APDO:
		break;
	default:
		return;
	}

	usb_comm = tcpm_inquire_usb_comm(mci->tcpc[idx]);
	memset(&cap, 0, sizeof(cap));
	if (tcpm_get_remote_power_cap(mci->tcpc[idx], &cap) || !cap.nr ||
	    cap.max_mv[0] <= 0 || cap.ma[0] <= 0)
		return;
	watt = (s64)cap.max_mv[0] * cap.ma[0];
	dev_info(mci->dev, "%s %dmV %dmA %llduW\n", __func__,
		 cap.max_mv[0], cap.ma[0], watt);

	if (usb_comm)
		attach = ATTACH_TYPE_PD_SDP;
	else
		attach = watt >= FAST_CHG_WATT ? ATTACH_TYPE_PD_DCP :
						 ATTACH_TYPE_PD_NONSTD;
	handle_typec_pd_attach(mci, idx, attach);
}

static void handle_audio_attach(struct mtk_ctd_info *mci, int idx,
				struct tcp_notify *noti)
{
	if (tcpm_inquire_typec_attach_state(mci->tcpc[idx]) !=
					    TYPEC_ATTACHED_AUDIO)
		return;

	handle_typec_pd_attach(mci, idx,
			       noti->vbus_state.mv ? ATTACH_TYPE_PD_NONSTD :
						     ATTACH_TYPE_NONE);
}

static int pd_tcp_notifier_call(struct notifier_block *nb,
				unsigned long event, void *data)
{
	struct mci_notifier_block *pd_nb =
		container_of(nb, struct mci_notifier_block, nb);
	struct mtk_ctd_info *mci = pd_nb->mci;
	int idx = pd_nb->port;
	struct tcp_notify *noti = data;
	uint8_t old_state = TYPEC_UNATTACHED, new_state = TYPEC_UNATTACHED;

	switch (event) {
	case TCP_NOTIFY_SINK_VBUS:
		handle_audio_attach(mci, idx, noti);
		break;
	case TCP_NOTIFY_PD_STATE:
		handle_pd_rdy_attach(mci, idx, noti);
		break;
	case TCP_NOTIFY_TYPEC_STATE:
		old_state = noti->typec_state.old_state;
		new_state = noti->typec_state.new_state;

		if (old_state == TYPEC_UNATTACHED &&
		    (new_state == TYPEC_ATTACHED_SNK ||
		     new_state == TYPEC_ATTACHED_NORP_SRC ||
		     new_state == TYPEC_ATTACHED_CUSTOM_SRC ||
		     new_state == TYPEC_ATTACHED_DBGACC_SNK)) {
			dev_info(mci->dev,
				 "%s Charger plug in, polarity = %d\n",
				 __func__, noti->typec_state.polarity);
			handle_typec_pd_attach(mci, idx, ATTACH_TYPE_TYPEC);
		} else if ((old_state == TYPEC_ATTACHED_SNK ||
			    old_state == TYPEC_ATTACHED_NORP_SRC ||
			    old_state == TYPEC_ATTACHED_CUSTOM_SRC ||
			    old_state == TYPEC_ATTACHED_DBGACC_SNK ||
			    old_state == TYPEC_ATTACHED_AUDIO) &&
			    new_state == TYPEC_UNATTACHED) {
			dev_info(mci->dev, "%s Charger plug out\n", __func__);
			handle_typec_pd_attach(mci, idx, ATTACH_TYPE_NONE);
		}
		break;
	case TCP_NOTIFY_PR_SWAP:
		if (noti->swap_state.new_role == PD_ROLE_SOURCE)
			handle_typec_pd_attach(mci, idx, ATTACH_TYPE_NONE);
		break;
	case TCP_NOTIFY_EXT_DISCHARGE:
		dev_info(mci->dev, "%s ext discharge = %d\n",
				    __func__, noti->en_state.en);
#if IS_ENABLED(CONFIG_MTK_CHARGER)
		if (!mci->chg_shared[idx])
			charger_dev_enable_discharge(mci->chg_dev[idx],
						     noti->en_state.en);
#endif /* CONFIG_MTK_CHARGER */
		break;
	default:
		break;
	};

	return NOTIFY_OK;
}

static void mtk_ctd_driver_remove_helper(struct mtk_ctd_info *mci)
{
	unsigned int i;

	while (mci->registered) {
		struct mci_notifier_block *nb = &mci->pd_nb[--mci->registered];

		unregister_tcp_dev_notifier(mci->tcpc[nb->port], &nb->nb, nb->flag);
	}
	if (!IS_ERR_OR_NULL(mci->attach_task))
		kthread_stop(mci->attach_task);
	for (i = 0; i < mci->nr_port; i++) {
		if (!IS_ERR_OR_NULL(mci->attach_task) &&
		    (mci->typec_attach[i] || test_bit(i, &mci->detached)))
			mtk_ctd_online(mci, i, ATTACH_TYPE_NONE);
		if (mci->tcpc[i])
			put_device(&mci->tcpc[i]->dev);
		if (!IS_ERR_OR_NULL(mci->bc12_psy[i]))
			power_supply_put(mci->bc12_psy[i]);
#if IS_ENABLED(CONFIG_MTK_CHARGER)
		if (mci->chg_dev[i])
			put_device(&mci->chg_dev[i]->dev);
#endif
	}
	mutex_destroy(&mci->attach_lock);
}

static int mtk_ctd_link(struct mtk_ctd_info *mci, struct device *supplier)
{
	int ret = -EPROBE_DEFER;

	if (!supplier || supplier == mci->dev)
		return -EINVAL;
	/* Both classes publish children before the parent finishes probing. */
	if (!device_trylock(supplier))
		return -EPROBE_DEFER;
	if (device_is_bound(supplier) &&
	    device_link_add(mci->dev, supplier, DL_FLAG_AUTOREMOVE_CONSUMER))
		ret = 0;
	device_unlock(supplier);
	return ret;
}

static int mtk_ctd_get_port(struct mtk_ctd_info *mci, unsigned int i)
{
	struct device_node *np = mci->dev->of_node;
	struct power_supply *psy;
	char name[32];
	int ret;
#if IS_ENABLED(CONFIG_MTK_CHARGER)
	const char *str = "primary_chg";
	unsigned int j;

	snprintf(name, sizeof(name), "chg-name-port%u", i);
	if (of_property_present(np, name) && of_property_read_string(np, name, &str))
		return -EINVAL;
	mci->chg_dev[i] = get_charger_by_name(str);
	if (!mci->chg_dev[i])
		return -EPROBE_DEFER;
	ret = mtk_ctd_link(mci, mci->chg_dev[i]->dev.parent);
	if (ret)
		return ret;
	for (j = 0; j < i; j++) {
		if (mci->chg_dev[j] == mci->chg_dev[i]) {
			mci->chg_shared[j] = true;
			mci->chg_shared[i] = true;
		}
	}
#endif

	snprintf(name, sizeof(name), "bc12-sel-port%u", i);
	if (of_property_present(np, name)) {
		ret = of_property_read_u32(np, name, &mci->bc12_sel[i]);
	} else if (!i && of_property_present(np, "bc12_sel")) {
		ret = of_property_read_u32(np, "bc12_sel", &mci->bc12_sel[i]);
	} else {
		mci->bc12_sel[i] = MTK_CTD_BY_SUBPMIC;
		ret = 0;
	}
	if (ret || mci->bc12_sel[i] > MTK_CTD_BY_SUBPMIC_PWR_RDY)
		return -EINVAL;
	if (mci->bc12_sel[i] != MTK_CTD_BY_SUBPMIC_PWR_RDY) {
		/* V908 has one bc12 phandle. A named port takes precedence on 6.12. */
		snprintf(name, sizeof(name), "bc12-psy-port%u", i);
		if (of_property_present(np, name))
			psy = power_supply_get_by_phandle(np, name);
		else if (of_property_present(np, "bc12"))
			psy = power_supply_get_by_phandle(np, "bc12");
		else
			psy = power_supply_get_by_name("primary_chg");
		if (IS_ERR_OR_NULL(psy))
			return psy ? PTR_ERR(psy) : -EPROBE_DEFER;
		mci->bc12_psy[i] = psy;
		ret = mtk_ctd_link(mci, psy->dev.parent);
		if (ret)
			return ret;
	}
	snprintf(name, sizeof(name), "type_c_port%u", i);
	mci->tcpc[i] = tcpc_dev_get_by_name(name);
	if (!mci->tcpc[i])
		return -EPROBE_DEFER;
	return mtk_ctd_link(mci, mci->tcpc[i]->dev.parent);
}

#define MCI_DEVM_KCALLOC(member)					\
	(mci->member = devm_kcalloc(mci->dev, mci->nr_port,		\
				    sizeof(*mci->member), GFP_KERNEL))	\

static int mtk_ctd_probe(struct platform_device *pdev)
{
	struct mtk_ctd_info *mci = NULL;
	unsigned int i, j;
	int ret;
	struct device_node *np = pdev->dev.of_node;

	dev_dbg(&pdev->dev, "%s ++\n", __func__);

	mci = devm_kzalloc(&pdev->dev, sizeof(*mci), GFP_KERNEL);
	if (!mci)
		return -ENOMEM;

	mci->dev = &pdev->dev;
	mci->nr_port = 1;
	/* ONLINE() has four bits for the port index. */
	if (of_property_present(np, "nr-port") &&
	    (of_property_read_u32(np, "nr-port", &mci->nr_port) ||
	     !mci->nr_port || mci->nr_port > 16))
		return -EINVAL;
#if IS_ENABLED(CONFIG_MTK_CHARGER)
	MCI_DEVM_KCALLOC(chg_dev);
	MCI_DEVM_KCALLOC(chg_shared);
	if (!mci->chg_dev || !mci->chg_shared)
		return -ENOMEM;
#endif /* CONFIG_MTK_CHARGER */
	MCI_DEVM_KCALLOC(bc12_sel);
	MCI_DEVM_KCALLOC(bc12_psy);
	MCI_DEVM_KCALLOC(tcpc);
	mci->pd_nb = devm_kcalloc(mci->dev, mci->nr_port * ARRAY_SIZE(mtk_ctd_flags),
				  sizeof(*mci->pd_nb), GFP_KERNEL);
	MCI_DEVM_KCALLOC(typec_attach);
	if (!mci->bc12_sel || !mci->bc12_psy ||
	    !mci->tcpc || !mci->pd_nb || !mci->typec_attach)
		return -ENOMEM;
	init_waitqueue_head(&mci->attach_wq);
	mutex_init(&mci->attach_lock);
	platform_set_drvdata(pdev, mci);

	/* Resolve all suppliers before publishing the first callback. */
	for (i = 0; i < mci->nr_port; i++) {
		ret = mtk_ctd_get_port(mci, i);
		if (ret)
			goto out;
	}
	for (i = 0; i < mci->nr_port; i++) {
		for (j = 0; j < ARRAY_SIZE(mtk_ctd_flags); j++) {
			struct mci_notifier_block *nb = &mci->pd_nb[mci->registered];

			nb->nb.notifier_call = pd_tcp_notifier_call;
			nb->mci = mci;
			nb->port = i;
			nb->flag = mtk_ctd_flags[j];
			ret = register_tcp_dev_notifier(mci->tcpc[i], &nb->nb, nb->flag);
			if (ret)
				goto out;
			mci->registered++;
		}
		switch (tcpm_inquire_typec_attach_state(mci->tcpc[i])) {
		case TYPEC_ATTACHED_SNK:
		case TYPEC_ATTACHED_NORP_SRC:
		case TYPEC_ATTACHED_CUSTOM_SRC:
		case TYPEC_ATTACHED_DBGACC_SNK:
			handle_typec_pd_attach(mci, i, ATTACH_TYPE_TYPEC);
			break;
		default:
			break;
		}
	}

	mci->attach_task = kthread_run(typec_attach_thread, mci,
				       "attach_thread");
	if (IS_ERR(mci->attach_task)) {
		ret = PTR_ERR(mci->attach_task);
		dev_notice(mci->dev, "Failed to run attach kthread(%d)\n", ret);
		goto out;
	}
	dev_info(mci->dev, "%s successfully\n", __func__);

	return 0;
out:
	mtk_ctd_driver_remove_helper(mci);
	return dev_err_probe(&pdev->dev, ret, "cannot initialize port %u\n", i);
}

static void mtk_ctd_remove(struct platform_device *pdev)
{
	struct mtk_ctd_info *mci = platform_get_drvdata(pdev);

	dev_dbg(mci->dev, "%s\n", __func__);
	mtk_ctd_driver_remove_helper(mci);
}

static const struct of_device_id __maybe_unused mtk_ctd_of_id[] = {
	{ .compatible = "mediatek,mtk_ctd", },
	{}
};
MODULE_DEVICE_TABLE(of, mtk_ctd_of_id);

static struct platform_driver mtk_ctd_driver = {
	.driver = {
		.name = "mtk_ctd",
		.owner = THIS_MODULE,
		.of_match_table = of_match_ptr(mtk_ctd_of_id),
	},
	.probe = mtk_ctd_probe,
	.remove = mtk_ctd_remove,
};

static int __init mtk_ctd_init(void)
{
	return platform_driver_register(&mtk_ctd_driver);
}

late_initcall_sync(mtk_ctd_init);


static void __exit mtk_ctd_exit(void)
{
	platform_driver_unregister(&mtk_ctd_driver);
}
module_exit(mtk_ctd_exit);

MODULE_AUTHOR("Gene Chen <gene_chen@richtek.com>");
MODULE_DESCRIPTION("MTK CHARGER TYPE DETECT Driver");
MODULE_LICENSE("GPL");
MODULE_VERSION(MTK_CTD_DRV_VERSION);
