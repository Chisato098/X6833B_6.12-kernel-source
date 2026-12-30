// SPDX-License-Identifier: GPL-2.0
//
// Copyright (c) 2018 MediaTek Inc.

#include "audio_task_manager.h"

#include <linux/string.h>

#include <linux/kthread.h>
#include <linux/wait.h>
#include <linux/spinlock.h>

#include <linux/io.h>
#include <linux/mutex.h>

#include "audio_log.h"
#include "audio_assert.h"

#include <audio_ipi_dma.h>

#include "audio_ipi_queue.h"
#include "audio_messenger_ipi.h"


int audio_task_register_callback(
	const uint8_t task_scene,
	recv_message_t  recv_message)
{
	if (task_scene >= TASK_SCENE_SIZE || !recv_message)
		return -EINVAL;
	if (!create_ipi_queue_handler(task_scene))
		return -ENOMEM;
	return audio_reg_recv_message(task_scene, recv_message);
}
EXPORT_SYMBOL_GPL(audio_task_register_callback);


void audio_task_manager_deinit(void)
{
	uint8_t i = 0;

	for (i = 0; i < TASK_SCENE_SIZE; i++) {
		struct ipi_queue_handler_t *handler = find_ipi_queue_handler(i);

		if (!handler)
			continue;
		disable_ipi_queue_handler(handler);
		flush_ipi_queue_handler(handler);
		destroy_ipi_queue_handler(handler);
	}
}

