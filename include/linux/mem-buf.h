/* SPDX-License-Identifier: GPL-2.0-only */
/*
 *  Copyright (c) 2020-2021, The Linux Foundation. All rights reserved.
 *  Copyright (c) 2022-2023, Qualcomm Innovation Center, Inc. All rights reserved.
 */

#ifndef _MEM_BUF_H
#define _MEM_BUF_H

#include <linux/dma-buf.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/types.h>

typedef int (*mem_buf_dma_buf_destructor)(void *arg);

static inline int mem_buf_current_vmid(void)
{
	return QCOM_SCM_VMID_HLOS;
}

static inline int mem_buf_dma_buf_get_vmperm(struct dma_buf *dmabuf,
					     const int **vmids,
					     const int **perms,
					     int *nr_acl_entries)
{
	static const int hlos_vmid = QCOM_SCM_VMID_HLOS;
	static const int hlos_perm = QCOM_SCM_PERM_RWX;

	if (!dmabuf || !vmids || !perms || !nr_acl_entries)
		return -EINVAL;

	*vmids = &hlos_vmid;
	*perms = &hlos_perm;
	*nr_acl_entries = 1;
	return 0;
}

static inline bool mem_buf_dma_buf_exclusive_owner(struct dma_buf *dmabuf)
{
	return false;
}

static inline int mem_buf_dma_buf_copy_vmperm(struct dma_buf *dmabuf, int **vmids, int **perms,
		int *nr_acl_entries)
{
	return -EINVAL;
}

static inline int mem_buf_dma_buf_set_destructor(struct dma_buf *dmabuf,
		mem_buf_dma_buf_destructor destructor, void *arg)
{
	return 0;
}

#endif
