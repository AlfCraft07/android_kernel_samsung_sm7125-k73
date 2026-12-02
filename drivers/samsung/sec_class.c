// SPDX-License-Identifier: GPL-2.0
/*
 * Samsung sysfs class (/sys/class/sec/) helper.
 * Ported to Linux 7.3 from Samsung SM-P613 kernel source.
 *
 * Copyright (C) 2014-2018 Samsung Electronics Co., Ltd.
 */

#define pr_fmt(fmt)	KBUILD_MODNAME ":%s() " fmt, __func__

#include <linux/atomic.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/module.h>
#include <linux/sec_class.h>

static struct class *sec_class;
static atomic_t sec_dev;

static int sec_class_match_device_by_name(struct device *dev, const void *data)
{
	const char *name = data;

	return sysfs_streq(name, dev_name(dev));
}

struct device *sec_dev_get_by_name(const char *name)
{
	if (IS_ERR_OR_NULL(sec_class))
		return NULL;

	return class_find_device(sec_class, NULL, name,
				 sec_class_match_device_by_name);
}
EXPORT_SYMBOL(sec_dev_get_by_name);

struct device *___sec_device_create(void *drvdata, const char *fmt)
{
	struct device *dev;

	if (IS_ERR_OR_NULL(sec_class)) {
		pr_err("sec class not initialized\n");
		return ERR_PTR(-ENODEV);
	}

	dev = device_create(sec_class, NULL, atomic_inc_return(&sec_dev),
			    drvdata, "%s", fmt);
	if (IS_ERR(dev))
		pr_err("Failed to create device %s %ld\n", fmt, PTR_ERR(dev));
	else
		pr_debug("%s : %d\n", fmt, dev->devt);

	return dev;
}
EXPORT_SYMBOL(___sec_device_create);

void sec_device_destroy(dev_t devt)
{
	if (unlikely(!devt) || IS_ERR_OR_NULL(sec_class))
		return;

	device_destroy(sec_class, devt);
}
EXPORT_SYMBOL_GPL(sec_device_destroy);

static int __init sec_class_create(void)
{
	sec_class = class_create("sec");
	if (IS_ERR(sec_class)) {
		pr_err("Failed to create class(sec) %ld\n", PTR_ERR(sec_class));
		return PTR_ERR(sec_class);
	}
	return 0;
}

arch_initcall(sec_class_create);

MODULE_DESCRIPTION("Samsung sec sysfs class");
MODULE_LICENSE("GPL");
