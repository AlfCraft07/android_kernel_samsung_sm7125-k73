/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _AUDIO_COMPAT_SECURE_BUFFER_H
#define _AUDIO_COMPAT_SECURE_BUFFER_H

#include <dt-bindings/firmware/qcom,scm.h>
#include <linux/firmware/qcom/qcom_scm.h>

#ifndef VMID_HLOS
#define VMID_HLOS		QCOM_SCM_VMID_HLOS
#endif
#ifndef VMID_MSS_MSA
#define VMID_MSS_MSA		QCOM_SCM_VMID_MSS_MSA
#endif
#ifndef VMID_LPASS
#define VMID_LPASS		QCOM_SCM_VMID_LPASS
#endif
#ifndef VMID_ADSP_HEAP
#define VMID_ADSP_HEAP		QCOM_SCM_VMID_ADSP_HEAP
#endif
#ifndef PERM_READ
#define PERM_READ		QCOM_SCM_PERM_READ
#endif
#ifndef PERM_WRITE
#define PERM_WRITE		QCOM_SCM_PERM_WRITE
#endif
#ifndef PERM_EXEC
#define PERM_EXEC		QCOM_SCM_PERM_EXEC
#endif

#endif /* _AUDIO_COMPAT_SECURE_BUFFER_H */
