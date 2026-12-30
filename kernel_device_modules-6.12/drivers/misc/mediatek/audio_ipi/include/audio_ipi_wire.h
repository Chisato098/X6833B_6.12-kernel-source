/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MTK_AUDIO_IPI_WIRE_H
#define MTK_AUDIO_IPI_WIRE_H

#include <linux/build_bug.h>
#include <audio_task.h>

/*
 * The X6833B HAL and the audio firmware use the same 33 scene numbers.
 * The 6.12 AFE and DSP clients include eleven extra scenes before RV and
 * the controllers. Keep the in-kernel IDs unchanged, including callbacks.
 */
#ifdef MTK_AUDIO_IPI_X6833B
#define AUDIO_IPI_WIRE_SCENES 33
#define AUDIO_IPI_RV_SCENE 26
static_assert(TASK_SCENE_BLECALLUL == 25);
static_assert(TASK_SCENE_RV_SPK_PROCESS == 37);
static_assert(TASK_SCENE_AUDIO_CONTROLLER_HIFI3_A == 38);
static_assert(TASK_SCENE_AUDIO_CONTROLLER_RV == 43);
static_assert(TASK_SCENE_SIZE == 44);

static inline u8 audio_scene_from_wire(u8 id)
{
	if (id >= AUDIO_IPI_WIRE_SCENES)
		return TASK_SCENE_INVALID;
	if (id < AUDIO_IPI_RV_SCENE)
		return id;
	return id - AUDIO_IPI_RV_SCENE + TASK_SCENE_RV_SPK_PROCESS;
}

static inline u8 audio_scene_to_wire(u8 id)
{
	if (id < AUDIO_IPI_RV_SCENE)
		return id;
	if (id < TASK_SCENE_RV_SPK_PROCESS || id >= TASK_SCENE_SIZE)
		return AUDIO_IPI_WIRE_SCENES + 1;
	return id - TASK_SCENE_RV_SPK_PROCESS + AUDIO_IPI_RV_SCENE;
}
#else
#define AUDIO_IPI_WIRE_SCENES TASK_SCENE_SIZE
static inline u8 audio_scene_from_wire(u8 id) { return id; }
static inline u8 audio_scene_to_wire(u8 id) { return id; }
#endif
#endif
