/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _SEC_INPUT_H_
#define _SEC_INPUT_H_

#include <linux/device.h>
#include <linux/input.h>
#include <linux/version.h>

#define SECLOG		"[sec_input]"

#define input_dbg(mode, dev, fmt, ...)	dev_dbg(dev, SECLOG " " fmt, ##__VA_ARGS__)
#define input_info(mode, dev, fmt, ...)	dev_info(dev, SECLOG " " fmt, ##__VA_ARGS__)
#define input_err(mode, dev, fmt, ...)	dev_err(dev, SECLOG " " fmt, ##__VA_ARGS__)
#define input_raw_info(mode, dev, fmt, ...)	dev_info(dev, SECLOG " " fmt, ##__VA_ARGS__)
#define input_log_fix()			do {} while (0)

#ifndef KEY_WAKEUP_UNLOCK
#define KEY_WAKEUP_UNLOCK	253
#endif

#ifndef SW_PEN_INSERT
#define SW_PEN_INSERT		0x0f
#endif

#endif /* _SEC_INPUT_H_ */
