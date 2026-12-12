#ifndef __SOC_QCOM_SCM_H
#define __SOC_QCOM_SCM_H

#include <linux/types.h>
#include <soc/qcom/qseecom_scm.h>

#ifndef MAX_SCM_ARGS
#define MAX_SCM_ARGS 10
#endif
#ifndef MAX_SCM_RETS
#define MAX_SCM_RETS 3
#endif

struct scm_desc {
	u32 arginfo;
	u64 args[MAX_SCM_ARGS];
	u64 ret[MAX_SCM_RETS];
};

static inline int scm_call2(u32 fn_id, struct scm_desc *desc)
{
	struct qseecom_scm_desc qdesc = {
		.arginfo = desc->arginfo,
	};
	int ret, i;

	for (i = 0; i < MAX_SCM_ARGS; i++)
		qdesc.args[i] = desc->args[i];

	ret = qcom_scm_qseecom_call_legacy(fn_id, &qdesc, false);

	for (i = 0; i < MAX_SCM_RETS; i++)
		desc->ret[i] = qdesc.ret[i];

	return ret;
}

#endif
