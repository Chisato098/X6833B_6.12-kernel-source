/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2024 Transsion Inc.
 * X6833B adaptation of the X6871 TNE queue. See x6833b/README.md.
 */
#ifndef X6833B_TNEK_H
#define X6833B_TNEK_H

#include <linux/types.h>

struct tnek_api_list_node;

void tnek_caller_api(const char *tag, u64 type, int pid, const char *data);
int tnek_get_tne_queue_len(void);
struct tnek_api_list_node *tnek_get_node_from_list(void);
void tnek_free_node(struct tnek_api_list_node *node);
int tnek_api_init(void);
void tnek_api_exit(void);

#endif
