/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _TRAN_SCHED_H
#define _TRAN_SCHED_H

#define TRAN_SCHED_KEYS 4
#define TRAN_SCHED_COMM 16

/* Stock fair.ko exports an 80-byte array: four (comm[16], pid) records.
 * This is not an overlay of a 5.10 task_struct.
 */
struct tran_sched_key {
	char comm[TRAN_SCHED_COMM];
	int pid;
};

#ifdef __KERNEL__
struct task_struct;
extern struct tran_sched_key key_task_list[TRAN_SCHED_KEYS];
extern int global_scene, global_uid;
int is_cold_launch_key_task(struct task_struct *p);
int is_animation_scene(void);
int is_animation_key_task(struct task_struct *p);
int select_key_tasks_ux_cpu(struct task_struct *p);
void tran_animation_key_task(struct task_struct *p);
void tran_select_task_rq_fair(void *unused, struct task_struct *p, int prev_cpu,
			      int sd_flag, int wake_flags, int *new_cpu);
#endif
#endif
