/* SPDX-License-Identifier: GPL-2.0-only */
/* Compat shim for QTI downstream qcom-pinctrl.h on mainline Linux 7.3 */
#ifndef _AUDIO_COMPAT_QCOM_PINCTRL_H
#define _AUDIO_COMPAT_QCOM_PINCTRL_H

#include <linux/types.h>

static inline int msm_gpio_mpm_wake_set(unsigned int gpio, bool on)
{
	return 0;
}

#endif /* _AUDIO_COMPAT_QCOM_PINCTRL_H */
