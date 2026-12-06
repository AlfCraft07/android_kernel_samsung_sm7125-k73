/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_HALL_IC_H
#define _LINUX_HALL_IC_H

#include <linux/types.h>

#if IS_ENABLED(CONFIG_HALL_IC)
bool hall_ic_is_cover_closed(void);
#else
static inline bool hall_ic_is_cover_closed(void)
{
	return false;
}
#endif

#endif /* _LINUX_HALL_IC_H */
