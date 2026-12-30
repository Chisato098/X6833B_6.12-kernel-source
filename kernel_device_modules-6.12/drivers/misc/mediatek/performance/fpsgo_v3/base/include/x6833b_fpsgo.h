/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_FPSGO_H
#define _X6833B_FPSGO_H

#include "xgf.h"

/* The public 6.12 provider has one common estimator for XGF and XGFF. */
extern int (*xgf_est_runtime_fp)(int pid, u64 buf, int tgid, int spid,
		int paths, int tasks, int ema2, int frames, int dividend, int subtract,
		int *raw, int *raw_n, int raw_max, int *deps, int *dep_n, int dep_max,
		int *magt, int magt_n, u64 *cpu, u64 *ema, u64 *deq, u64 *enq,
		u64 ds, u64 de, u64 es, u64 ee, u64 prev, u64 now);
extern void (*xgf_delete_render_info_fp)(int pid, u64 buf);
extern int (*fstb_get_target_fps_fp)(int pid, u64 buf, int tgid, int ceiling,
		int paths, int tasks, int *margin, int *tid, int *ctrl,
		u64 now, int eara, int detect);
extern void (*fstb_check_render_info_status_fp)(int clear, int *pids, u64 *bufs, int count);
extern int (*fstb_get_logic_head_trace_event_fp)(int pid, u64 buf, int tgid,
		u64 now, u64 prev, u64 older, u64 dequeue, u64 *head, int *has_head);

struct x6833b_frame_ops {
	typeof(xgf_est_runtime_fp) estimate;
	typeof(xgf_delete_render_info_fp) remove;
	typeof(fstb_get_target_fps_fp) target;
	typeof(fstb_check_render_info_status_fp) recycle;
	typeof(fstb_get_logic_head_trace_event_fp) logical_head;
	struct fpsgo_trace_event *events;
	struct fpsgo_trace_event *timers;
};

#define X6833B_XGF_EVENTS 16384
#define X6833B_FSTB_EVENTS 4096

int x6833b_frame_register(const struct x6833b_frame_ops *ops);
void x6833b_frame_unregister(const struct x6833b_frame_ops *ops);
int x6833b_fstb_bind(const struct x6833b_frame_ops *ops);
int xgf_atomic_read(int op);
int xgf_get_process_id(int pid);
void xgf_get_runtime(int tid, u64 *runtime);
void fpsgo_ktf2xgf_test_collect_trace_event(int buffer, int cpu, int event, int data,
					   int note, int state, u64 ts, u64 addr);

#endif
