// SPDX-License-Identifier: GPL-2.0-only
/* Loaded only on diskless virt. Drive the actual exported FPSGO callbacks. */
#include <linux/module.h>
#include <linux/of.h>
#include "x6833b_fpsgo.h"

static int checks;
static bool detached;
module_param(detached, bool, 0400);

#define VERIFY(cond) do { \
	if (!(cond)) { \
		pr_err("FPS-FAIL:%d\n", __LINE__); \
		return -EINVAL; \
	} \
	checks++; \
} while (0)

static void event(int kind, int in, int out, u64 ts)
{
	fpsgo_ktf2xgf_test_collect_trace_event(XGF_BUFFER, 1, kind, in, out, 0, ts, 0);
}

struct sample {
	int raw[8], raw_n;
	int deps[8], n;
	u64 cpu, ema, deq, enq;
};

static int frame(struct sample *s, int pid, int capacity, int subtract, int ema2,
		 u64 prev, u64 now)
{
	return xgf_est_runtime_fp(pid, 7, current->tgid, 0, 50, 100, ema2, 10, 5, subtract,
				  s->raw, &s->raw_n, capacity, s->deps, &s->n, capacity,
				  NULL, 0, &s->cpu, &s->ema, &s->deq, &s->enq,
				  prev + 1, prev + 3, prev + 7, prev + 9, prev, now);
}

static int exercise(int pid)
{
	struct sample s = {};
	int has, ctrl, tid, margin, ret, i, j, rate;
	const int hz[] = { 120, 90, 60, 45, 30 };
	u64 head, buf = 7, time = NSEC_PER_SEC;

	VERIFY(frame(&s, pid, 0, 0, 0, 100, 110) == -EINVAL);
	VERIFY(frame(&s, pid, 8, 0, 0, 120, 110) == -EINVAL);
	VERIFY(frame(&s, pid, 8, 0, 0, 0, 100) == -EAGAIN);
	VERIFY(!s.cpu && !s.ema && s.n == 1 && s.deps[0] == pid);
	event(SCHED_SWITCH, pid, 0, 101);
	event(IRQ_ENTRY, 0, pid, 104);
	event(IRQ_ENTRY, 0, pid, 105);
	event(IRQ_EXIT, 0, pid, 106);
	event(IRQ_EXIT, 0, pid, 107);
	event(SCHED_SWITCH, 0, pid, 109);
	VERIFY(!frame(&s, pid, 8, 0, 0, 100, 110));
	VERIFY(s.cpu == 5 && s.ema == 5 && s.deq == 2 && s.enq == 2);
	VERIFY(s.n == 1 && s.deps[0] == pid && s.raw_n == 2 &&
	       s.raw[0] == -100 && s.raw[1] == pid);
	event(SCHED_SWITCH, pid, 0, 111);
	event(SCHED_SWITCH, 0, pid, 114);
	event(SCHED_SWITCH, pid, 0, 115);
	event(SCHED_SWITCH, 0, pid, 119);
	VERIFY(!frame(&s, pid, 8, 0, 0, 110, 120));
	VERIFY(s.cpu == 7 && s.ema == 6 && s.deq == 2 && s.enq == 2);
	event(SCHED_SWITCH, pid, 0, 121);
	event(SCHED_SWITCH, 0, pid, 129);
	VERIFY(!frame(&s, pid, 1, 1, 1, 120, 130));
	VERIFY(s.cpu == 4 && s.ema == 5 && s.deq == 2 && s.enq == 2);
	VERIFY(s.n == 1 && s.raw_n == 1);
	xgf_delete_render_info_fp(pid, buf);
	event(SCHED_SWITCH, 0, pid, 134);
	VERIFY(!frame(&s, pid, 8, 0, 1, 130, 140));
	VERIFY(s.cpu == 4 && s.ema == 4);
	/* Same-process worker wakes the rendering thread. */
	event(SCHED_SWITCH, pid, 0, 141);
	event(SCHED_WAKING, pid + 50000, pid, 144);
	event(SCHED_SWITCH, 0, pid, 145);
	event(SCHED_SWITCH, pid + 50000, 0, 146);
	event(SCHED_SWITCH, 0, pid + 50000, 149);
	VERIFY(!frame(&s, pid + 50000, 8, 0, 0, 140, 150));
	VERIFY(s.cpu == 6 && s.n == 2 && s.deps[1] == pid);
	for (i = 0; i < X6833B_XGF_EVENTS + 33; i++)
		event(SCHED_WAKING, 0, 0, 151);
	event(SCHED_SWITCH, pid, 0, 154);
	VERIFY(!frame(&s, pid, 8, 0, 0, 152, 162));
	VERIFY(s.cpu == 8 && s.ema == 6);
	VERIFY(frame(&s, pid, 8, 0, 0, 162, NSEC_PER_SEC) == -EAGAIN && !s.cpu);
	VERIFY(!fstb_get_logic_head_trace_event_fp(pid, buf, pid, 200, 180, 160,
						  195, &head, &has));
	VERIFY(!head && !has);
	fpsgo_ktf2xgf_test_collect_trace_event(FSTB_BUFFER, 1, SCHED_WAKING,
					       pid, 0, 0, 191, 0);
	VERIFY(fstb_get_logic_head_trace_event_fp(pid, buf, pid, 200, 180, 160,
						 195, &head, &has) == 1);
	VERIFY(head == 191 && has == 1);
	for (i = 0; i < ARRAY_SIZE(hz); i++) {
		rate = hz[i];
		for (j = 0; j < 10; j++) {
			time += (j == 8 ? 2 : 1) * NSEC_PER_SEC / rate;
			margin = 5;
			ret = fstb_get_target_fps_fp(pid, buf, pid, 120, 50, 100, &margin,
						     &tid, &ctrl, time, 0, 0);
			if (!i && j < 3)
				VERIFY(!ret && !tid && !ctrl);
			if (j >= 5) {
				VERIFY(ret == rate && tid == pid && ctrl == 1);
				VERIFY(margin == min(5, 120 - rate));
			}
		}
		VERIFY(fstb_get_target_fps_fp(pid, buf, pid, 60, 50, 100, &margin,
					      &tid, &ctrl, time, 0, 0) == min(rate, 60));
		VERIFY(!fstb_get_target_fps_fp(pid, buf, pid, 60, 50, 100, &margin,
					       &tid, &ctrl, time, 1, 0));
		VERIFY(!fstb_get_target_fps_fp(pid, buf, pid, 60, 50, 100, &margin,
					       &tid, &ctrl, time, 0, 1));
	}
	fstb_check_render_info_status_fp(0, &pid, &buf, 1);
	VERIFY(!fstb_get_target_fps_fp(pid, buf, pid, 120, 50, 100, &margin,
				       &tid, &ctrl, time, 0, 0));
	fstb_check_render_info_status_fp(1, NULL, NULL, 0);
	return 0;
}

static int __init fps_check(void)
{
	int ret;

	if (!of_machine_is_compatible("linux,dummy-virt"))
		return -ENODEV;
	VERIFY(!!xgf_est_runtime_fp != detached);
	VERIFY(!!xgf_delete_render_info_fp != detached);
	VERIFY(!!fstb_get_target_fps_fp != detached);
	VERIFY(!!fstb_check_render_info_status_fp != detached);
	VERIFY(!!fstb_get_logic_head_trace_event_fp != detached);
	VERIFY(x6833b_frame_register(NULL) == -EINVAL);
	if (!detached) {
		ret = exercise(current->pid);
		if (ret)
			return ret;
	}
	pr_notice("FPS-CHECK:%s %d\n", detached ? "absent" : "live", checks);
	return 0;
}
module_init(fps_check);

static void __exit fps_done(void)
{
}
module_exit(fps_done);
MODULE_LICENSE("GPL");
