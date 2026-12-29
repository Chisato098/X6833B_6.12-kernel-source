/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_TRAN_AUTO_TEST_H
#define _X6833B_TRAN_AUTO_TEST_H
#include <linux/types.h>

/* These are the supplied factory table's field indices, NOT PSY/TCPC enums. */
enum tran_factory_field {
	TRAN_TEST_FIX_TYPE = 47, TRAN_TEST_STOP = 48, TRAN_TEST_QUICK_BACK = 49,
	TRAN_TEST_IRQ = 50, TRAN_TEST_RUN_PATH = 51, TRAN_TEST_FIELDS = 52,
};
struct tran_factory_state { int fixed_type, run_path; bool stop, quick_back, pd_attached; };
extern int tran_fix_chg_type, tran_stop_charging, tran_quick_chg_back;
int tran_auto_test_set_property(unsigned int field, int value);
int tran_factory_read(struct tran_factory_state *state);
#endif
