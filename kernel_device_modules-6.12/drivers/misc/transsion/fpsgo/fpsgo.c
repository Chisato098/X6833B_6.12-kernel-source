// SPDX-License-Identifier: GPL-2.0-only
/* X6833B frame timing companion for the MT6789 6.12 XGF/FSTB interfaces. */
#include <linux/module.h>
#include <linux/vmalloc.h>
#include "x6833b_fpsgo.h"
#include "frame_time.h"

#define MAX_RENDERS 32
#define MAX_DEPS 32
#define MAX_EXTRA 8
#define MAX_GAPS 8

struct stream {
	int pid;
	int tgid;
	u64 buf;
	u64 last;
};

struct renderer {
	struct stream key;
	struct frame_filter filter;
	u64 runtime;
	int deps[MAX_DEPS];
	u8 age[MAX_DEPS];
};

struct cadence {
	struct stream key;
	u32 periods[FPS_WINDOW];
	unsigned int count;
	unsigned int next;
};

/* Each table is serialized by its own provider lock. A repeated pid with
 * a different process or a long idle interval starts a fresh stream.
 */
static struct renderer renders[MAX_RENDERS];
static struct cadence rates[MAX_RENDERS];
static struct x6833b_frame_ops ops;

static bool same_stream(const struct stream *s, int pid, u64 buf)
{
	return s->pid == pid && s->buf == buf;
}

static bool discontinuity(const struct stream *s, int pid, u64 buf, int tgid, u64 now)
{
	return !same_stream(s, pid, buf) || s->tgid != tgid || now <= s->last ||
	       now - s->last > FRAME_GAP;
}

struct cursor {
	const struct fpsgo_trace_event *ring;
	int size;
	int left;
	int next;
	int gaps;
};

static struct cursor begin_events(bool timers)
{
	int n = timers ? X6833B_FSTB_EVENTS : X6833B_XGF_EVENTS;
	int head = xgf_atomic_read(timers ? 2 : 1);

	return (struct cursor) {
		.ring = timers ? ops.timers : ops.events,
		.size = n,
		.left = n,
		.next = head >= 0 && head <= n ? head : 0,
	};
}

/* Writers reserve a slot before committing its timestamp. The same slot
 * may wrap during this read. Never use its address field or a torn sample.
 */
static bool previous(struct cursor *c, u64 start, u64 end, struct fpsgo_trace_event *e)
{
	const struct fpsgo_trace_event *slot;

	while (c->left-- > 0 && c->gaps < MAX_GAPS) {
		if (!c->next)
			c->next = c->size;
		slot = &c->ring[--c->next];
		/* Pairs with the timestamp published by the tracepoint. */
		e->ts = smp_load_acquire(&slot->ts);
		if (!e->ts || e->ts < start) {
			c->gaps++;
			continue;
		}
		if (e->ts > end)
			continue;
		e->pid = READ_ONCE(slot->pid);
		e->note = READ_ONCE(slot->note);
		e->event = READ_ONCE(slot->event);
		e->cpu = READ_ONCE(slot->cpu);
		e->state = READ_ONCE(slot->state);
		/* Finish reading the payload before checking for reuse. */
		smp_rmb();
		if (READ_ONCE(slot->ts) != e->ts)
			continue;
		c->gaps = 0;
		return true;
	}
	return false;
}

struct run {
	int tid;
	int cpu;
	u64 limit;
	u64 end;
	int depth;
	u64 total;
	u64 dequeue;
	u64 enqueue;
};

struct window {
	u64 start, end, ds, de, es, ee;
};

static void account(struct run *r, const struct window *w, u64 ts)
{
	u64 start = max(ts, w->start);
	u64 end = min(r->end, r->limit);

	if (start >= end || r->depth)
		return;
	r->total += end - start;
	r->dequeue += frame_overlap(start, end, w->ds, w->de);
	r->enqueue += frame_overlap(start, end, w->es, w->ee);
}

/* Walk backwards over CPU intervals. In a switch, pid is the incoming
 * task and note the outgoing task. Clip each segment to avoid double
 * counting on migration, and subtract nested interrupts on the same CPU.
 */
static void visit(struct run *r, const struct window *w, const struct fpsgo_trace_event *e)
{
	if (e->ts > r->limit)
		return;
	if (e->event == SCHED_SWITCH) {
		if (e->note == r->tid && !r->end) {
			r->end = e->ts;
			r->cpu = e->cpu;
			r->depth = 0;
		} else if (e->pid == r->tid) {
			if (!r->end)
				r->end = r->limit;
			account(r, w, e->ts);
			r->limit = e->ts;
			r->end = 0;
			r->depth = 0;
		}
	} else if (e->note == r->tid && r->end && e->cpu == r->cpu && e->ts <= r->end) {
		if (e->event == IRQ_EXIT) {
			account(r, w, e->ts);
			r->depth++;
		} else if (e->event == IRQ_ENTRY && r->depth && !--r->depth) {
			r->end = e->ts;
		}
	}
}

static bool contains(const int *ids, int n, int tid)
{
	int i;

	for (i = 0; i < n; i++)
		if (ids[i] == tid)
			return true;
	return false;
}

static void remember(struct renderer *render, int *deps, int *n, int capacity,
		     int frames, int tgid)
{
	int i, j, count = *n;
	u8 ages[MAX_DEPS] = {};

	for (i = 0; i < MAX_DEPS && count < capacity; i++) {
		int tid = render->deps[i];

		if (tid <= 0 || render->age[i] + 1 >= frames || contains(deps, count, tid))
			continue;
		if (xgf_get_process_id(tid) == tgid) {
			ages[count] = render->age[i] + 1;
			deps[count++] = tid;
		}
	}
	for (j = 0; j < MAX_DEPS; j++) {
		render->deps[j] = j < count ? deps[j] : 0;
		render->age[j] = ages[j];
	}
	*n = count;
}

static int estimate(int pid, u64 buf, int tgid, int spid, int paths, int tasks,
		    int ema2, int frames, int dividend, int subtract,
		    int *raw, int *raw_n, int raw_max, int *deps, int *dep_n, int dep_max,
		    int *magt, int magt_n, u64 *cpu, u64 *ema, u64 *deq, u64 *enq,
		    u64 ds, u64 de, u64 es, u64 ee, u64 prev, u64 now)
{
	struct window w = { prev, now, ds, de, es, ee };
	struct run tracks[MAX_EXTRA + 1] = { { .tid = pid, .limit = now } };
	struct run *path = &tracks[0], *best = path;
	struct renderer *r = renders;
	struct fpsgo_trace_event e;
	struct cursor c;
	int n = 1, num = 1, i, j, capacity;
	u64 runtime = 0, delta = 0;

	if (!dep_n || !deps || !cpu || !ema || !deq || !enq || !raw_n || dep_max < 1 ||
	    raw_max < 0 || (raw_max && !raw) || magt_n < 0 || (magt_n && !magt) ||
	    pid <= 0 || tgid <= 0 || !buf || !now || prev > now || ds > de || de > es ||
	    es > ee || tasks <= 0 || paths <= 0 || dividend < 1 || dividend > 9)
		return -EINVAL;
	*cpu = *ema = *deq = *enq = 0;
	*raw_n = *dep_n = 0;
	capacity = min3(dep_max, tasks, MAX_DEPS);
	for (i = 0; i < MAX_RENDERS; i++) {
		if (same_stream(&renders[i].key, pid, buf)) {
			r = &renders[i];
			break;
		}
		if (renders[i].key.last < r->key.last)
			r = &renders[i];
	}
	if (discontinuity(&r->key, pid, buf, tgid, now) || !prev || now - prev > FRAME_GAP)
		memset(r, 0, sizeof(*r));
	xgf_get_runtime(pid, &runtime);
	if (r->runtime && runtime >= r->runtime && prev == r->key.last)
		delta = min(runtime - r->runtime, now - prev);
	r->runtime = runtime;
	r->key = (struct stream) { pid, tgid, buf, now };
	deps[0] = pid;
	*dep_n = 1;
	if (!prev || now == prev || now - prev > FRAME_GAP)
		return -EAGAIN;

	/* Forced dependencies are parallel paths. Only the longest contributes
	 * to the frame time; concurrent worker CPU times are not additive.
	 */
	for (i = -1; i < min(magt_n, MAX_DEPS) && n < capacity && num <= MAX_EXTRA; i++) {
		int tid = i < 0 ? spid : magt[i];

		if (num >= paths || tid <= 0 || contains(deps, n, tid) ||
		    xgf_get_process_id(tid) != tgid)
			continue;
		deps[n++] = tid;
		tracks[num++] = (struct run) { .tid = tid, .limit = now };
	}
	c = begin_events(false);
	while (previous(&c, prev, now, &e)) {
		if (e.event == SCHED_WAKING) {
			if (e.pid != path->tid || path->end || e.ts > path->limit ||
			    e.note <= 0 || n >= capacity || contains(deps, n, e.note) ||
			    xgf_get_process_id(e.note) != tgid)
				continue;
			deps[n++] = e.note;
			path->tid = e.note;
			path->cpu = e.cpu;
			path->limit = e.ts;
			path->end = e.ts;
		} else {
			for (i = 0; i < num; i++)
				visit(&tracks[i], &w, &e);
		}
	}
	for (i = 0; i < num; i++) {
		account(&tracks[i], &w, prev);
		if (tracks[i].total > best->total)
			best = &tracks[i];
	}
	if (raw_max) {
		raw[0] = -100;
		for (j = 0; j < n && j + 1 < raw_max; j++)
			raw[j + 1] = deps[j];
		*raw_n = j + 1;
	}
	*dep_n = n;
	remember(r, deps, dep_n, capacity, clamp(frames, 1, XGF_DEP_FRAMES_MAX), tgid);
	*cpu = best->total ? min(best->total, now - prev) : delta;
	*deq = min(*cpu, best->dequeue);
	*enq = min(*cpu - *deq, best->enqueue);
	if (subtract)
		*cpu -= *deq + *enq;
	if (!*cpu)
		return -EAGAIN;
	*ema = min(frame_predict(&r->filter, *cpu, dividend, ema2), now - prev);
	return 0;
}

static void remove_render(int pid, u64 buf)
{
	int i;

	for (i = 0; i < MAX_RENDERS; i++)
		if (same_stream(&renders[i].key, pid, buf))
			memset(&renders[i], 0, sizeof(renders[i]));
}

static int target(int pid, u64 buf, int tgid, int ceiling, int paths, int tasks,
		  int *margin, int *tid, int *ctrl, u64 now, int eara, int detect)
{
	struct cadence *r = rates;
	u64 gap;
	int i, fps;

	if (!margin || !tid || !ctrl || pid <= 0 || tgid <= 0 || !buf || !now ||
	    ceiling < 1 || ceiling > 240)
		return -EINVAL;
	*tid = *ctrl = 0;
	for (i = 0; i < MAX_RENDERS; i++) {
		if (same_stream(&rates[i].key, pid, buf)) {
			r = &rates[i];
			break;
		}
		if (rates[i].key.last < r->key.last)
			r = &rates[i];
	}
	if (same_stream(&r->key, pid, buf) && r->key.tgid == tgid && now == r->key.last)
		goto predict;
	if (discontinuity(&r->key, pid, buf, tgid, now)) {
		memset(r, 0, sizeof(*r));
		r->key = (struct stream) { pid, tgid, buf, now };
		return 0;
	}
	gap = now - r->key.last;
	if (gap < NSEC_PER_MSEC)
		return 0;
	r->key.last = now;
	r->periods[r->next++] = gap;
	r->next %= FPS_WINDOW;
	if (r->count < FPS_WINDOW)
		r->count++;
predict:
	fps = frame_cadence(r->periods, r->count, ceiling);
	if (!fps || eara || detect)
		return 0;
	*tid = pid;
	*ctrl = 1;
	*margin = clamp(*margin, 0, ceiling - fps);
	return fps;
}

static void recycle(int clear, int *pids, u64 *bufs, int n)
{
	int i, j;

	if (clear) {
		memset(rates, 0, sizeof(rates));
		return;
	}
	if (!pids || !bufs)
		return;
	for (i = 0; i < MAX_RENDERS; i++)
		for (j = 0; j < n; j++)
			if (same_stream(&rates[i].key, pids[j], bufs[j]))
				memset(&rates[i], 0, sizeof(rates[i]));
}

static int logical_head(int pid, u64 buf, int tgid, u64 now, u64 prev, u64 older,
			u64 dequeue, u64 *head, int *has_head)
{
	struct fpsgo_trace_event e;
	struct cursor c;

	if (!head || !has_head || pid <= 0 || !buf || tgid <= 0)
		return 0;
	*head = *has_head = 0;
	if (prev >= dequeue || dequeue > now || older > prev || now - prev > FRAME_GAP)
		return 0;
	c = begin_events(true);
	while (previous(&c, prev, dequeue, &e)) {
		if (e.event == SCHED_WAKING && e.pid == pid) {
			*head = e.ts;
			*has_head = 1;
			return 1;
		}
	}
	return 0;
}

static struct x6833b_frame_ops ops = {
	.estimate = estimate,
	.remove = remove_render,
	.target = target,
	.recycle = recycle,
	.logical_head = logical_head,
};

static void free_events(void)
{
	vfree(ops.timers);
	vfree(ops.events);
}

static int __init fpsgo_init(void)
{
	int ret = -ENOMEM;

	ops.events = vzalloc(array_size(X6833B_XGF_EVENTS, sizeof(*ops.events)));
	ops.timers = vzalloc(array_size(X6833B_FSTB_EVENTS, sizeof(*ops.timers)));
	if (ops.events && ops.timers)
		ret = x6833b_frame_register(&ops);
	if (ret)
		free_events();
	return ret;
}
module_init(fpsgo_init);

static void __exit fpsgo_exit(void)
{
	x6833b_frame_unregister(&ops);
	free_events();
}
module_exit(fpsgo_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("X6833B frame runtime and cadence estimation for MT6789 FPSGO v3");
