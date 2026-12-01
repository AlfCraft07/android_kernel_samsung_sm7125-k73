/* SPDX-License-Identifier: GPL-2.0-only */
/* Compat shim for QTI downstream qti-regmap-debugfs on mainline Linux 7.3 */
#ifndef _AUDIO_COMPAT_QTI_REGMAP_DEBUGFS_H
#define _AUDIO_COMPAT_QTI_REGMAP_DEBUGFS_H

#include <linux/device.h>
#include <linux/regmap.h>

static inline int devm_regmap_qti_debugfs_register(struct device *dev,
						   struct regmap *regmap)
{
	return 0;
}

#endif /* _AUDIO_COMPAT_QTI_REGMAP_DEBUGFS_H */
