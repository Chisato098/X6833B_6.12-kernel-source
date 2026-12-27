// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2021 MediaTek Inc.
 */

#include <linux/kernel.h>
#include <linux/mailbox_controller.h>
#include "cmdq_helper_ext.h"
#include "mdp_common.h"
#include <cmdq-util.h>
#ifdef CMDQ_MDP_MT6789_GROUPS
#include "mdp_engine_mt6789.h"
#endif

struct ContextStruct cmdq_ctx; /* cmdq driver context */
EXPORT_SYMBOL(cmdq_ctx);
#ifdef CMDQ_MDP_MT6789_GROUPS
/*
 * The ISP registers from module_init, independently of the MDP probe.
 * Keep its callbacks in the helper that both drivers depend on.
 */
static struct CmdqCBkStruct mt6789_groups[CMDQ_MAX_GROUP_COUNT];
struct CmdqCBkStruct *cmdq_group_cb = mt6789_groups;
#else
struct CmdqCBkStruct *cmdq_group_cb;
#endif
EXPORT_SYMBOL(cmdq_group_cb);
struct CmdqDebugCBkStruct cmdq_debug_cb;
EXPORT_SYMBOL(cmdq_debug_cb);
struct cmdq_client *cmdq_clients[CMDQ_MAX_THREAD_COUNT];
EXPORT_SYMBOL(cmdq_clients);
struct cmdqMDPFuncStruct mdp_funcs;
EXPORT_SYMBOL(mdp_funcs);

static struct cmdqMDPFuncStruct *cmdq_mdp_get_func_priv(void)
{
	return &mdp_funcs;
}

static bool cmdq_core_is_valid_group_priv(u32 engGroup)
{
#ifdef CMDQ_MDP_MT6789_GROUPS
	return engGroup < ARRAY_SIZE(mt6789_groups);
#else
	return cmdq_group_cb && mdp_funcs.getGroupMax &&
		engGroup < mdp_funcs.getGroupMax();
#endif
}

bool cmdq_core_should_print_msg(void)
{
	bool logLevel = (cmdq_ctx.logLevel & (1 << CMDQ_LOG_LEVEL_MSG)) ?
		(1) : (0);
	return logLevel;
}
EXPORT_SYMBOL(cmdq_core_should_print_msg);

u32 mdp_get_group_isp(void)
{
#ifdef CMDQ_MDP_MT6789_GROUPS
	return CMDQ_GROUP_ISP;
#else
	return mdp_funcs.getGroupIsp ? mdp_funcs.getGroupIsp() : U32_MAX;
#endif
}
EXPORT_SYMBOL(mdp_get_group_isp);

u32 mdp_get_group_wpe(void)
{
#ifdef CMDQ_MDP_MT6789_GROUPS
	return CMDQ_GROUP_WPE;
#else
	return mdp_funcs.getGroupWpe ? mdp_funcs.getGroupWpe() : U32_MAX;
#endif
}
EXPORT_SYMBOL(mdp_get_group_wpe);

s32 cmdqCoreRegisterCB(u32 engGroup,
	CmdqClockOnCB clockOn, CmdqDumpInfoCB dumpInfo,
	CmdqResetEngCB resetEng, CmdqClockOffCB clockOff)
{
	struct CmdqCBkStruct *callback;

	if (!cmdq_core_is_valid_group_priv(engGroup))
		return -EFAULT;

	CMDQ_MSG("Register %d group engines' callback\n", engGroup);
	CMDQ_MSG("clockOn:%ps dumpInfo:%ps resetEng:%ps clockOff:%ps\n",
		clockOn, dumpInfo, resetEng, clockOff);

	callback = &cmdq_group_cb[engGroup];
	callback->clockOn = clockOn;
	callback->dumpInfo = dumpInfo;
	callback->resetEng = resetEng;
	callback->clockOff = clockOff;

	return 0;
}
EXPORT_SYMBOL(cmdqCoreRegisterCB);

s32 cmdqCoreRegisterDebugRegDumpCB(
	CmdqDebugRegDumpBeginCB beginCB, CmdqDebugRegDumpEndCB endCB)
{
	CMDQ_VERBOSE("Register reg dump: begin:%p end:%p\n",
		beginCB, endCB);
	cmdq_debug_cb.beginDebugRegDump = beginCB;
	cmdq_debug_cb.endDebugRegDump = endCB;
	return 0;
}
EXPORT_SYMBOL(cmdqCoreRegisterDebugRegDumpCB);

s32 cmdq_core_save_first_dump(const char *format, ...)
{
	va_list args;
	u8 hwid = 0;

	va_start(args, format);
	cmdq_util_error_save_lst(format, args, hwid);
	va_end(args);
	return 0;
}
EXPORT_SYMBOL(cmdq_core_save_first_dump);

const char *cmdq_core_query_first_err_mod(void)
{
	u8 i;

	for (i = 0; i < ARRAY_SIZE(cmdq_clients); i++)
		if (cmdq_clients[i])
			return cmdq_util_get_first_err_mod(
				cmdq_clients[i]->chan);
	return NULL;
}
EXPORT_SYMBOL(cmdq_core_query_first_err_mod);

void mdp_set_resource_callback(enum cmdq_event res_event,
	CmdqResourceAvailableCB res_available,
	CmdqResourceReleaseCB res_release)
{
	if (cmdq_mdp_get_func_priv()->cmdqMdpSetResourceCallback)
		cmdq_mdp_get_func_priv()->cmdqMdpSetResourceCallback(res_event,
				res_available, res_release);
}
EXPORT_SYMBOL(mdp_set_resource_callback);

MODULE_LICENSE("GPL");
