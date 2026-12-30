/* SPDX-License-Identifier: GPL-2.0-only */
/* Included after switch_render_fps_range() in fstb.c. */
static const struct x6833b_setting fstb_settings[] = {
	{ PNP_MARGIN, &margin_mode, 2, true },
	{ PNP_DBNC_A, &margin_mode_dbnc_a, 1000, true },
	{ PNP_DBNC_B, &margin_mode_dbnc_b, 1000, true },
	{ PNP_ERROR, &fps_reset_tolerence, 100, true },
	{ PNP_QUANTILE, &QUANTILE, 100, true },
	{ PNP_SELF, &fstb_self_ctrl_fps_enable, 1 },
};

static int parse_rate(char *word, struct fps_level *level)
{
	char *high;

	if (!word)
		return -EINVAL;
	high = strsep(&word, "-");
	if (!word || kstrtoint(high, 10, &level->start) || kstrtoint(word, 10, &level->end) ||
	    level->end < 1 || level->start > CFG_MAX_FPS_LIMIT || level->end > level->start)
		return -EINVAL;
	return 0;
}

static int set_rates(enum x6833b_key key, const char *in, size_t len)
{
	struct fps_level levels[MAX_NR_RENDER_FPS_LEVELS] = {};
	char line[257], *p, *name = NULL, *word;
	int i, n, pid = 0;

	if (!in || !len || len >= sizeof(line))
		return -EINVAL;
	memcpy(line, in, len);
	line[len] = '\0';
	p = strim(line);
	if (key == PNP_LIST) {
		name = strsep(&p, " ");
		if (!name || !*name || strlen(name) >= TASK_COMM_LEN)
			return -EINVAL;
		if (!kstrtoint(name, 10, &pid)) {
			if (pid <= 0)
				return -EINVAL;
			name = NULL;
		}
	}
	word = strsep(&p, " ");
	if (!word || kstrtoint(word, 10, &n) || n < 0 || n > MAX_NR_RENDER_FPS_LEVELS ||
	    (key == PNP_SOFT && n > 1))
		return -EINVAL;
	for (i = 0; i < n; i++)
		if (parse_rate(strsep(&p, " "), &levels[i]))
			return -EINVAL;
	if (p)
		return -EINVAL;
	if (key == PNP_LIST)
		return switch_render_fps_range(name, pid, n, levels);
	mutex_lock(&fstb_lock);
	soft_range = levels[0];
	mutex_unlock(&fstb_lock);
	return 0;
}

ssize_t x6833b_fstb_setting(enum x6833b_key key, const char *in, size_t len, char *out)
{
	ssize_t ret;
	int value;

	if (!out && (key == PNP_SOFT || key == PNP_LIST)) {
		ret = set_rates(key, in, len);
		return ret < 0 ? ret : (ssize_t)len;
	}
	mutex_lock(&fstb_lock);
	switch (key) {
	case PNP_LIST:
		/* The legacy file returns this sentinel. The live list is also
		 * available under /sys/kernel/fpsgo/fstb/fstb_fps_list.
		 */
		ret = sysfs_emit(out, "default 0\n");
		break;
	case PNP_SOFT:
		ret = sysfs_emit(out, "1 %d-%d", soft_range.start ?: 120, soft_range.end ?: 10);
		break;
	case PNP_COMM:
		if (out) {
			ret = sysfs_emit(out, "%s\n", fixed_name);
		} else if (!in || !len || len >= sizeof(fixed_name) || strpbrk(in, " \t\n")) {
			ret = -EINVAL;
		} else {
			strscpy(fixed_name, in, sizeof(fixed_name));
			ret = len;
		}
		break;
	case PNP_FIX:
		if (out) {
			ret = sysfs_emit(out, "%d\n", fixed_rate);
		} else if (!in || kstrtoint(in, 10, &value) ||
			   (value && (value < 10 || value > CFG_MAX_FPS_LIMIT))) {
			ret = -EINVAL;
		} else {
			fixed_rate = value;
			ret = len;
		}
		break;
	default:
		ret = x6833b_scalar(fstb_settings, ARRAY_SIZE(fstb_settings), key, in, len, out);
	}
	mutex_unlock(&fstb_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(x6833b_fstb_setting);

#ifdef X6833B_PERF_TEST
int x6833b_test_target(const char *comm, int pid, int rate, int ceiling)
{
	struct FSTB_FRAME_INFO *frame;
	int original, result, margin = 3;

	frame = kzalloc(sizeof(*frame), GFP_KERNEL);
	if (!frame)
		return -ENOMEM;
	strscpy(frame->proc_name, comm, sizeof(frame->proc_name));
	frame->pid = pid;
	mutex_lock(&fstb_lock);
	original = dfps_ceiling;
	dfps_ceiling = ceiling;
	result = fstb_arbitrate_target_fps(rate, &margin, frame);
	dfps_ceiling = original;
	mutex_unlock(&fstb_lock);
	kfree(frame);
	return result;
}
EXPORT_SYMBOL_GPL(x6833b_test_target);
#endif
