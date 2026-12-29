/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _X6833B_TRAN_FASTCHARGE_ALGORITHM_H
#define _X6833B_TRAN_FASTCHARGE_ALGORITHM_H
#include "tran_fastcharge_voltage.h"
struct platform_device;
struct dev_pm_ops;
int tran_fc_algorithm_probe(struct platform_device *pdev, enum tran_fc_protocol protocol);
void tran_fc_algorithm_remove(struct platform_device *pdev);
void tran_fc_algorithm_shutdown(struct platform_device *pdev);
extern const struct dev_pm_ops tran_fc_algorithm_pm;
#endif
