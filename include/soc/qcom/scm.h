#ifndef __SOC_QCOM_SCM_H
#define __SOC_QCOM_SCM_H

#include <linux/types.h>

#define MAX_SCM_ARGS 10
#define MAX_SCM_RETS 3

struct scm_desc {
	u32 arginfo;
	u64 args[MAX_SCM_ARGS];
	u64 ret[MAX_SCM_RETS];
};

int scm_call2(u32 fn_id, struct scm_desc *desc);

#endif