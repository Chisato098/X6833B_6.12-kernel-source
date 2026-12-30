/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2018 MediaTek Inc.
 */

#ifndef AUDIO_TASK_MANAGER_H
#define AUDIO_TASK_MANAGER_H

#include <linux/types.h>
#include <linux/notifier.h>

#include <audio_task.h>
#include <audio_messenger_ipi.h>


/*
 * =============================================================================
 *                     public function
 * =============================================================================
 */

void audio_task_manager_deinit(void);
int audio_task_register_callback(
	const uint8_t task_scene,
	recv_message_t recv_message);
int audio_task_unregister_callback(u8 scene, recv_message_t callback);
int audio_scp_register_client(struct notifier_block *nb);
int audio_scp_unregister_client(struct notifier_block *nb);

#endif /* end of AUDIO_TASK_MANAGER_H */

