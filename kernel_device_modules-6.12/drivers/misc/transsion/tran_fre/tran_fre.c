// SPDX-License-Identifier: GPL-2.0-only
/* X6833B frame deadline prediction for 6.12. Only FBT applies the result. */
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/sched/signal.h>
#include <linux/tracepoint.h>
#include "thermal_core.h"
#include "x6833b_performance.h"

#define APP_COUNT 7
#define RULE_COUNT 10
#define PATTERN_BITS 3
#define PATTERNS BIT(PATTERN_BITS)
#define RECLAIM_GAP (NSEC_PER_SEC / 2)
#define HISTORY_LIMIT 64

struct rule {
	char app[TASK_COMM_LEN];
	char thread[TASK_COMM_LEN];
	u32 flags;
	u32 slot;
};

struct pattern {
	u32 samples;
	u32 late;
	u64 cpu;
};

struct renderer {
	char comm[TASK_COMM_LEN];
	int pid;
	int tgid;
	int worker;
	u64 buf;
	u64 last;
	u64 samples;
	u64 late;
	u64 boosts;
	u64 missed_boosts;
	u32 fps;
	u32 history;
	u32 cycles;
	bool boosted;
	struct pattern patterns[PATTERNS];
};

/* Operations and the entire table are serialized with FBT's frame lock.
 * The only other writers are the two temperature channels below.
 */
static struct renderer apps[APP_COUNT];
static struct rule rules[RULE_COUNT];
static unsigned int rule_count;
static u32 query[4] = { 1, 1 };
static bool enabled;
static u32 rate_mask = ~0U;
static u32 test_mask;
static int threshold = 60;
static u64 limits[2][2];
static u64 last_boost, last_prediction;
static int peak_weight, peak_pid, peak_fps;

enum fre_channel { PCB, CPU };
static struct tracepoint *temperature_tp;
static struct sensor {
	int value;
	u64 stamp;
} sensors[2];
static DEFINE_SPINLOCK(temp_lock);
static bool monitor, regulate;
static u64 sample_interval = 5 * NSEC_PER_MSEC;
static int hot[] = { 45000, 85000 };
static int target_temp, hysteresis;
static int fps_low = 10, fps_high = 120;
static unsigned int percent[] = { 90, 80 };
static bool hard[2];
static bool throttled;

/* Called by the thermal core with a live zone. Do not sleep, perform I/O,
 * re-enter the zone lock, or retain the device after the tracepoint.
 */
static void temperature(void *unused, struct thermal_zone_device *tz)
{
	struct sensor *s;
	unsigned long flags;
	const char *name;
	u64 now;

	if (!READ_ONCE(monitor))
		return;
	name = thermal_zone_device_type(tz);
	if (!strcmp(name, "ap_ntc"))
		s = &sensors[PCB];
	else if (!strcmp(name, "soc_max"))
		s = &sensors[CPU];
	else
		return;
	now = ktime_get_mono_fast_ns();
	spin_lock_irqsave(&temp_lock, flags);
	if (now - s->stamp >= READ_ONCE(sample_interval)) {
		s->value = tz->temperature;
		s->stamp = now;
	}
	spin_unlock_irqrestore(&temp_lock, flags);
}

static void find_temperature(struct tracepoint *tp, void *unused)
{
	if (!strcmp(tp->name, "thermal_temperature"))
		temperature_tp = tp;
}

static void temperatures(int *pcb, int *cpu)
{
	unsigned long flags;
	u64 now = ktime_get_mono_fast_ns();

	spin_lock_irqsave(&temp_lock, flags);
	*pcb = sensors[PCB].stamp && now - sensors[PCB].stamp < 5ULL * NSEC_PER_SEC ?
		sensors[PCB].value : THERMAL_TEMP_INVALID;
	*cpu = sensors[CPU].stamp && now - sensors[CPU].stamp < 5ULL * NSEC_PER_SEC ?
		sensors[CPU].value : THERMAL_TEMP_INVALID;
	spin_unlock_irqrestore(&temp_lock, flags);
}

static int thermal_weight(int base, int boost, int fps)
{
	int pcb, cpu, zone;

	if (!monitor || !regulate || fps < fps_low || fps > fps_high)
		return boost;
	temperatures(&pcb, &cpu);
	if (pcb == THERMAL_TEMP_INVALID || cpu == THERMAL_TEMP_INVALID)
		return base;
	if (target_temp) {
		if (pcb >= target_temp)
			throttled = true;
		else if (pcb <= target_temp - hysteresis)
			throttled = false;
	}
	if (cpu >= hot[CPU])
		zone = CPU;
	else if (pcb >= hot[PCB] || throttled)
		zone = PCB;
	else
		return boost;
	return hard[zone] ? base : base + (boost - base) * percent[zone] / 100;
}

static bool identify(int pid, int tgid, char *name)
{
	struct task_struct *task;
	bool match;

	rcu_read_lock();
	task = find_task_by_vpid(pid);
	match = task && task_tgid_vnr(task) == tgid;
	if (match)
		__get_task_comm(name, TASK_COMM_LEN, task);
	rcu_read_unlock();
	return match;
}

static struct renderer *select_render(const struct x6833b_frame *f, const char *comm)
{
	struct renderer *r = apps;
	int i;

	for (i = 0; i < APP_COUNT; i++) {
		if (apps[i].pid == f->pid && apps[i].buf == f->buf) {
			r = &apps[i];
			if (r->tgid == f->tgid && !strcmp(r->comm, comm) &&
			    f->ts > r->last && f->ts - r->last <= RECLAIM_GAP &&
			    r->fps == f->fps)
				return r;
			break;
		}
		if (apps[i].last < r->last)
			r = &apps[i];
	}
	memset(r, 0, sizeof(*r));
	r->pid = f->pid;
	r->tgid = f->tgid;
	r->buf = f->buf;
	r->fps = f->fps;
	strscpy(r->comm, comm, sizeof(r->comm));
	return r;
}

static u32 select_rule(const struct x6833b_frame *f, const char *comm, const char *thread)
{
	char worker[TASK_COMM_LEN] = {};
	int i;

	if (!rule_count)
		return 1;
	if (f->worker > 0)
		identify(f->worker, f->tgid, worker);
	for (i = 0; i < rule_count; i++) {
		struct rule *r = &rules[i];

		if (strcmp(comm, r->app) || (strcmp(thread, r->thread) && strcmp(worker, r->thread)))
			continue;
		if (r->slot && !(r->slot & rate_mask))
			continue;
		return r->flags;
	}
	return 0;
}

static void decay(struct renderer *r)
{
	int i;

	for (i = 0; i < PATTERNS; i++) {
		struct pattern *p = &r->patterns[i];

		p->samples >>= 1;
		p->late >>= 1;
		p->cpu = p->samples ? p->cpu >> 1 : 0;
	}
	r->cycles++;
}

/* Learn the probability and CPU cost of the next miss after each of the
 * eight three-frame histories. One isolated stall cannot start a boost.
 */
static int predict(const struct x6833b_frame *f, int weight)
{
	char comm[TASK_COMM_LEN], thread[TASK_COMM_LEN];
	struct renderer *r;
	struct pattern *p;
	u64 cpu, target, mean;
	u32 flags;
	int result = weight, extra;
	bool late;

	if (!enabled || !rate_mask || f->pid <= 0 || f->tgid <= 0 || !f->buf || !f->ts ||
	    f->fps <= 0 || f->fps > 240 || !f->cpu || f->cpu > RECLAIM_GAP ||
	    !f->period || f->period > RECLAIM_GAP || f->budget < NSEC_PER_MSEC ||
	    !identify(f->tgid, f->tgid, comm) || !identify(f->pid, f->tgid, thread))
		return weight;
	flags = select_rule(f, comm, thread);
	if (!flags)
		return weight;
	r = select_render(f, comm);
	target = f->budget;
	cpu = min(f->period, f->cpu);
	late = f->period > target + target / 10 && cpu * 4 >= target * 3;
	if (limits[0][0] && cpu >= limits[0][0])
		late = true;
	if (limits[0][1] && f->period >= limits[0][1])
		late = true;
	r->samples++;
	r->late += late;
	r->missed_boosts += r->boosted && late;
	r->last = f->ts;
	r->worker = f->worker;
	p = &r->patterns[r->history];
	if (p->samples >= HISTORY_LIMIT)
		decay(r);
	p->samples++;
	p->late += late;
	p->cpu += cpu;
	r->history = ((r->history << 1) | late) & (PATTERNS - 1);
	p = &r->patterns[r->history];
	last_prediction = f->ts;
	if (p->samples >= 4 && p->late * 100 >= threshold * p->samples) {
		mean = div_u64(p->cpu, p->samples);
		extra = clamp((int)div64_u64(mean * 100, target) - 80, 5, 20);
		if ((flags & 2) && f->worker > 0 && f->load >= 80)
			extra += 5;
		if (limits[1][0] && mean < limits[1][0])
			extra = 0;
		if (limits[1][1] && f->period < limits[1][1])
			extra = 0;
		result = thermal_weight(weight, min(100, weight + extra), f->fps);
	}
	r->boosted = result > weight;
	if (r->boosted) {
		r->boosts++;
		last_boost = f->ts;
	}
	if (result > peak_weight) {
		peak_weight = result;
		peak_pid = f->pid;
		peak_fps = f->fps;
	}
	return result;
}

static int parse_four(const char *line, u32 *fields)
{
	char text[128], *cursor = text, *item;
	int i;

	if (strscpy(text, line, sizeof(text)) < 0)
		return -E2BIG;
	for (i = 0; i < 4; i++) {
		item = strsep(&cursor, ",");
		if (!item || kstrtouint(item, 10, &fields[i]))
			return -EINVAL;
	}
	return cursor ? -EINVAL : 0;
}

static int set_rule(const char *line)
{
	char text[257], *cursor = text, *app, *thread, *mask;
	struct rule rule = {};
	u32 slot;
	int i;

	if (strscpy(text, line, sizeof(text)) < 0)
		return -E2BIG;
	app = strsep(&cursor, ",");
	thread = strsep(&cursor, ",");
	mask = strsep(&cursor, ",");
	if (!cursor || strlen(app) < 4 || strlen(thread) < 4 ||
	    !strcmp(app, "null") || !strcmp(thread, "null") ||
	    kstrtouint(mask, 10, &rule.flags) || !(rule.flags & 0xf) ||
	    kstrtouint(cursor, 10, &slot) || slot > RULE_COUNT)
		return -EINVAL;
	/* Android task comm fields contain at most 15 visible bytes. */
	strscpy(rule.app, app, sizeof(rule.app));
	strscpy(rule.thread, thread, sizeof(rule.thread));
	rule.slot = slot ? BIT(slot - 1) : 0;
	for (i = 0; i < rule_count; i++)
		if (!strcmp(rules[i].app, rule.app) && !strcmp(rules[i].thread, rule.thread))
			break;
	if (i == RULE_COUNT)
		return -ENOSPC;
	rules[i] = rule;
	if (i == rule_count)
		rule_count++;
	return 0;
}

static int thermal_config(u32 key, u32 a, u32 b)
{
	switch (key) {
	case 0:
		if (a > 1 || b > 1)
			return -EINVAL;
		if (a && !temperature_tp)
			return -EOPNOTSUPP;
		WRITE_ONCE(monitor, !!a);
		regulate = !!b;
		throttled = false;
		peak_weight = peak_pid = peak_fps = 0;
		break;
	case 7:
		if (a < NSEC_PER_MSEC || a > 10 * NSEC_PER_MSEC)
			return -EINVAL;
		WRITE_ONCE(sample_interval, a);
		break;
	case 2:
		if (a > 150000 || b > 150000)
			return -EINVAL;
		hot[PCB] = a;
		hot[CPU] = b;
		break;
	case 3:
		if (a > 150000 || b > a)
			return -EINVAL;
		target_temp = a;
		hysteresis = b;
		throttled = false;
		break;
	case 4:
		if (a > b || b > 240)
			return -EINVAL;
		fps_low = a;
		fps_high = b;
		break;
	case 5:
		if (a > 100 || b > 100)
			return -EINVAL;
		percent[PCB] = a;
		percent[CPU] = b;
		break;
	case 6:
		if (a > 1 || b > 1)
			return -EINVAL;
		hard[PCB] = a;
		hard[CPU] = b;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static int command(const char *line)
{
	u32 cmd[4], op, a, b;
	int i, ret = parse_four(line, cmd);

	if (ret)
		return ret;
	op = cmd[1];
	a = cmd[2];
	b = cmd[3];
	switch (cmd[0]) {
	case 1:
		if (op != 1 || a > APP_COUNT)
			return -EINVAL;
		for (i = 0; i < APP_COUNT; i++)
			if ((!a || a == i + 1) && apps[i].samples)
				decay(&apps[i]);
		break;
	case 2:
		if (op == 1)
			rate_mask = a;
		else if (op == 2)
			test_mask = a;
		else if (op == 3 && a && a <= 100)
			threshold = a;
		else
			return -EINVAL;
		break;
	case 3:
		if (!op || op > 2 || !a || a > 2 || b < NSEC_PER_MSEC || b > 99 * NSEC_PER_MSEC)
			return -EINVAL;
		limits[op - 1][a - 1] = b;
		break;
	case 4:
		return thermal_config(op, a, b);
	default:
		return -EINVAL;
	}
	return 0;
}

static ssize_t show_config(char *out)
{
	int cpu, pcb;

	temperatures(&pcb, &cpu);
	return sysfs_emit(out, "version:x6833b-6.12\nfre feature:%s\nfre driver:done\n"
		"rate_mask:0x%x\ntest_mask:0x%x\ntout_percent:%d\n"
		"m1:max=%llu,total=%llu\nm2:max=%llu,total=%llu\nthm feature:%d:%d\n"
		"pcbtemp:%d cputemp:%d th1:%d th2:%d\nttemp:%d ttemp_th:%d\n"
		"tfps limit:min:%d max:%d percent:[0]%d [1]%d limt_hard:[0]%d [1]%d\n"
		"max_aa:%d pid:%d tfps:%d\ntick period:%llu\n",
		enabled ? "enabled" : "disabled", rate_mask, test_mask, threshold,
		limits[0][0], limits[0][1], limits[1][0], limits[1][1], monitor, regulate,
		pcb, cpu, hot[0], hot[1], target_temp, hysteresis, fps_low, fps_high,
		percent[0], percent[1], hard[0], hard[1], peak_weight, peak_pid, peak_fps,
		sample_interval);
}

static ssize_t show_status(char *out)
{
	struct renderer *r;
	int i, n;

	if (query[1] == 1) {
		n = sysfs_emit(out, "fre_gcb:\ncb_status:0x%x\nreference:1\nlimited_cap:%d\n"
			       "mlearn_predict_en:0x%x\nmlearn_predict_ready:0x%x\n"
			       "boost_in_progress:0x0\nprev_boost_ts:%llu\nprev_predict_ts:%llu\n"
			       "predict_in_progress:0x0\nreclaim_in_progress:0x0\n",
			       enabled, peak_weight, enabled, !!last_prediction,
			       last_boost, last_prediction);
		for (i = 0; i < APP_COUNT; i++)
			n += sysfs_emit_at(out, n, "app_cb:%d cb_status:0x%x reference:%d\n",
					   i + 1, !!apps[i].pid, !!apps[i].pid);
		return n;
	}
	r = &apps[query[2] - 1];
	return sysfs_emit(out, "app_cb:%d\ncb_status:0x%x\nreference:%d\nmain_comm:%s\n"
		"main_pid:%d\nworker:%d\nsample_cnt:%llu\ntimeout_cnt[0]:%llu\n"
		"ml_sample:%020llu,ml_tout:%020llu\nml_boost:%020llu,ml_boost_tout:%020llu\n"
		"ml_cycle:%u\n", query[2], !!r->pid, !!r->pid, r->comm, r->tgid, r->worker,
		r->samples, r->late, r->samples, r->late, r->boosts, r->missed_boosts, r->cycles);
}

static ssize_t control(enum x6833b_key key, const char *in, size_t len, char *out)
{
	u32 request[4];
	int i, n = 0, ret = 0;
	bool on;

	if (!out && (!in || !len))
		return -EINVAL;
	switch (key) {
	case PNP_FORECAST:
		if (out)
			return sysfs_emit(out, "%d\n", enabled);
		if (strcmp(in, "0") && strcmp(in, "1"))
			return -EINVAL;
		on = *in == '1';
		if (!on) {
			memset(apps, 0, sizeof(apps));
			rule_count = 0;
			last_prediction = last_boost = 0;
			peak_weight = peak_pid = peak_fps = 0;
		}
		enabled = on;
		break;
	case PNP_TASKS:
		if (!out) {
			ret = enabled ? set_rule(in) : -EAGAIN;
			break;
		}
		if (!rule_count)
			return sysfs_emit(out, "null,null\n");
		for (i = 0; i < rule_count; i++)
			n += sysfs_emit_at(out, n, "%s,%s,%x,%x,%x,%x\n", rules[i].app,
					   rules[i].thread, rules[i].flags, rules[i].slot,
					   rules[i].slot & rate_mask, test_mask);
		return n;
	case PNP_COMMAND:
		if (out)
			return show_config(out);
		ret = command(in);
		break;
	case PNP_STATUS:
		if (out)
			return show_status(out);
		if (parse_four(in, request) || request[0] != 1 ||
		    (request[1] != 1 && request[1] != 2) ||
		    (request[1] == 2 && (!request[2] || request[2] > APP_COUNT)))
			return -EINVAL;
		memcpy(query, request, sizeof(request));
		break;
	default:
		return -EINVAL;
	}
	return ret < 0 ? ret : (ssize_t)len;
}

static const struct x6833b_forecast ops = {
	.control = control,
	.predict = predict,
};

static void release_sensor(void)
{
	if (temperature_tp) {
		tracepoint_probe_unregister(temperature_tp, temperature, NULL);
		tracepoint_synchronize_unregister();
	}
}

static int __init fre_init(void)
{
	int ret;

	/* The temperature tracepoint passes a private, BSP-specific type. */
	BUILD_BUG_ON(offsetof(struct thermal_zone_device, temperature) != 1088);
	for_each_kernel_tracepoint(find_temperature, NULL);
	if (temperature_tp) {
		ret = tracepoint_probe_register(temperature_tp, temperature, NULL);
		if (ret)
			return ret;
	}
	ret = x6833b_forecast_register(&ops);
	if (ret)
		release_sensor();
	return ret;
}
module_init(fre_init);

static void __exit fre_exit(void)
{
	x6833b_forecast_unregister(&ops);
	release_sensor();
}
module_exit(fre_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("X6833B per-renderer deadline forecasting for MT6789");
