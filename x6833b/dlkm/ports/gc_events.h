/* SPDX-License-Identifier: GPL-2.0-only */
/* In-memory test events, compiled only in the diskless virt build. */
static int inject(const char *val, const struct kernel_param *kp)
{
	int value, blank;

	if (!of_machine_is_compatible("linux,dummy-virt") || kstrtoint(val, 0, &value))
		return -EINVAL;
	switch (value) {
	case 0:
	case 1:
		blank = value ? MTK_DISP_BLANK_POWERDOWN : MTK_DISP_BLANK_UNBLANK;
		mtk_disp_notifier_call_chain(MTK_DISP_EARLY_EVENT_BLANK, &blank);
		mtk_disp_notifier_call_chain(MTK_DISP_EVENT_BLANK, &blank);
		break;
	case 2:
		cleaned(MKDEV(1, 1), 0, 1);
		break;
	case 3:
		discarded(MKDEV(1, 1), 0);
		break;
	case 4:
		discarded(MKDEV(1, 2), 0);
		break;
	case 5:
		discarded(MKDEV(1, 1), -EIO);
		break;
	case 6:
		cleaned(MKDEV(1, 1), -EIO, 1);
		break;
	case 7:
		pm_event(&pm_nb, PM_SUSPEND_PREPARE, NULL);
		break;
	case 8:
		pm_event(&pm_nb, PM_POST_SUSPEND, NULL);
		break;
	case 9:
		flush_delayed_work(&maintenance);
		break;
	case 10:
		if (allowed("sfi=0x00001") || !allowed("sfi=0x00003") ||
		    allowed("foo sfi=0x0000d tail") || !allowed("sfi=0x0000b") ||
		    allowed("sfi=0x") || !allowed("nosfi=0x00001"))
			return -EINVAL;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static int state_read(char *buf, const struct kernel_param *kp)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(phase));
}

static const struct kernel_param_ops injection = {
	.set = inject,
	.get = state_read,
};
module_param_cb(event, &injection, NULL, 0600);
