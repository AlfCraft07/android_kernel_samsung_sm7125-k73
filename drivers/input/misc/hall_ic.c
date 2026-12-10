// SPDX-License-Identifier: GPL-2.0-only
/*
 * Samsung Hall IC driver for magnetic flip covers and S Pen detection
 *
 * Modeled after Samsung Galaxy Tab S6 Lite (2024) drivers/input/misc/hall/hall_ic.c
 * and updated for Linux 7.3 gpiod / devm / PM APIs.
 */

#include <linux/atomic.h>
#include <linux/device.h>
#include <linux/gpio/consumer.h>
#include <linux/hall_ic.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/kobject.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/pm_wakeup.h>
#include <linux/sec_class.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>

/*
 * Linux 5.10+ switch code mapping matching Android /system/usr/idc/hall.idc
 * and /system/usr/idc/hall_wacom.idc:
 *   switch.codes = 0x0a:0x1f,0x0b:0x1b,0x0c:0x1e,0x0f:0x13,0x10:0x15
 */
#define HALL_SW_FOLDER		0x00
#define HALL_SW_CERTIFYHALL	0x0b	/* DT 0x1b -> IDC 0x1b */
#define HALL_SW_WACOM_HALL	0x0c	/* DT 0x1e -> IDC 0x1e */
#define HALL_SW_FLIP		0x10	/* DT 0x15 -> IDC 0x15 */

#define HALL_DT_SW_FOLDER	0x00
#define HALL_DT_SW_FLIP		0x15
#define HALL_DT_SW_CERTIFYHALL	0x1b
#define HALL_DT_SW_WACOM_HALL	0x1e

#define HALL_DEFAULT_DEBOUNCE_MS	50
#define HALL_WAKEUP_EXTRA_MS		200

struct hall_ic_drvdata;

struct hall_ic_data {
	struct hall_ic_drvdata *ddata;
	struct delayed_work dwork;
	struct wakeup_source *ws;
	struct input_dev *input;
	struct gpio_desc *gpiod;
	struct list_head list;
	const char *name;
	unsigned int event;
	int irq;
	int state;
	unsigned int hall_count;
};

struct hall_ic_drvdata {
	struct device *dev;
	struct device *sec_dev;
	struct mutex lock;
	struct list_head halls;
	unsigned int nhalls;
	unsigned int debounce_ms;
	bool probe_done;
};

static atomic_t hall_cover_closed = ATOMIC_INIT(0);

bool hall_ic_is_cover_closed(void)
{
	return atomic_read(&hall_cover_closed) != 0;
}
EXPORT_SYMBOL_GPL(hall_ic_is_cover_closed);

static int hall_ic_read_state(struct hall_ic_data *hall)
{
	int val = gpiod_get_value_cansleep(hall->gpiod);

	if (val < 0) {
		dev_err(hall->ddata->dev, "failed to read gpio for %s: %d\n",
			hall->name, val);
		return hall->state;
	}

	return !!val;
}

static void hall_ic_update_cover_state(struct hall_ic_data *hall, int state)
{
	if (hall->event == HALL_SW_FLIP)
		atomic_set(&hall_cover_closed, !!state);
}

static ssize_t hall_ic_show_detect(struct device *dev, unsigned int event,
				   char *buf)
{
	struct hall_ic_drvdata *ddata = dev_get_drvdata(dev);
	struct hall_ic_data *hall;
	int state = 0;
	bool found = false;

	mutex_lock(&ddata->lock);
	list_for_each_entry(hall, &ddata->halls, list) {
		if (hall->event != event)
			continue;
		state = hall_ic_read_state(hall);
		hall->state = state;
		hall_ic_update_cover_state(hall, state);
		found = true;
		break;
	}
	mutex_unlock(&ddata->lock);

	if (!found)
		return sysfs_emit(buf, "OPEN\n");

	return sysfs_emit(buf, "%s\n", state ? "CLOSE" : "OPEN");
}

static ssize_t hall_detect_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	return hall_ic_show_detect(dev, HALL_SW_FLIP, buf);
}
static DEVICE_ATTR_RO(hall_detect);

static ssize_t certify_hall_detect_show(struct device *dev,
					struct device_attribute *attr,
					char *buf)
{
	return hall_ic_show_detect(dev, HALL_SW_CERTIFYHALL, buf);
}
static DEVICE_ATTR_RO(certify_hall_detect);

static ssize_t hall_wacom_detect_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	return hall_ic_show_detect(dev, HALL_SW_WACOM_HALL, buf);
}
static DEVICE_ATTR_RO(hall_wacom_detect);

static ssize_t hall_number_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct hall_ic_drvdata *ddata = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", ddata->nhalls);
}
static DEVICE_ATTR_RO(hall_number);

static ssize_t debounce_show(struct device *dev,
			     struct device_attribute *attr, char *buf)
{
	struct hall_ic_drvdata *ddata = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", ddata->debounce_ms);
}
static DEVICE_ATTR_RO(debounce);

static void hall_ic_work(struct work_struct *work)
{
	struct hall_ic_data *hall = container_of(work, struct hall_ic_data,
						 dwork.work);
	struct hall_ic_drvdata *ddata = hall->ddata;
	char hall_uevent[32];
	char *envp[2] = { hall_uevent, NULL };
	int state;

	mutex_lock(&ddata->lock);
	state = hall_ic_read_state(hall);
	hall->state = state;
	hall_ic_update_cover_state(hall, state);

	dev_info(ddata->dev, "%s %s (%d)\n", hall->name,
		 state ? "close" : "open", state);

	if (hall->input) {
		input_report_switch(hall->input, hall->event, state);
		input_sync(hall->input);
	}

	if (ddata->sec_dev) {
		snprintf(hall_uevent, sizeof(hall_uevent), "%s=%s",
			 hall->name, state ? "close" : "open");
		kobject_uevent_env(&ddata->sec_dev->kobj, KOBJ_CHANGE, envp);
	}

	hall->hall_count++;
	mutex_unlock(&ddata->lock);
}

static irqreturn_t hall_ic_irq_handler(int irq, void *dev_id)
{
	struct hall_ic_data *hall = dev_id;
	struct hall_ic_drvdata *ddata = hall->ddata;

	__pm_wakeup_event(hall->ws, ddata->debounce_ms + HALL_WAKEUP_EXTRA_MS);
	mod_delayed_work(system_dfl_wq, &hall->dwork,
			 msecs_to_jiffies(ddata->debounce_ms));

	return IRQ_HANDLED;
}

static int hall_ic_open(struct input_dev *input)
{
	struct hall_ic_data *hall = input_get_drvdata(input);

	if (!hall->ddata->probe_done)
		return 0;

	mod_delayed_work(system_dfl_wq, &hall->dwork, msecs_to_jiffies(100));
	return 0;
}

static int hall_ic_map_event(u32 dt_event, unsigned int *mapped)
{
	switch (dt_event) {
	case HALL_DT_SW_FLIP:
	case HALL_SW_FLIP:
		*mapped = HALL_SW_FLIP;
		return 0;
	case HALL_DT_SW_CERTIFYHALL:
	case HALL_SW_CERTIFYHALL:
		*mapped = HALL_SW_CERTIFYHALL;
		return 0;
	case HALL_DT_SW_WACOM_HALL:
	case HALL_SW_WACOM_HALL:
		*mapped = HALL_SW_WACOM_HALL;
		return 0;
	case HALL_DT_SW_FOLDER:
		*mapped = HALL_SW_FOLDER;
		return 0;
	default:
		return -EINVAL;
	}
}

static int hall_ic_register_input(struct hall_ic_data *hall)
{
	struct input_dev *input;
	int ret;

	input = devm_input_allocate_device(hall->ddata->dev);
	if (!input)
		return -ENOMEM;

	input->name = hall->name;
	input->phys = hall->name;
	input->dev.parent = hall->ddata->dev;
	input->open = hall_ic_open;
	input_set_capability(input, EV_SW, hall->event);
	input_set_drvdata(input, hall);

	hall->state = hall_ic_read_state(hall);
	hall_ic_update_cover_state(hall, hall->state);
	input_report_switch(input, hall->event, hall->state);

	ret = input_register_device(input);
	if (ret)
		return ret;

	hall->input = input;
	return 0;
}

static void hall_ic_create_sec_sysfs(struct hall_ic_drvdata *ddata)
{
	struct hall_ic_data *hall;
	int ret;

	if (!IS_ENABLED(CONFIG_DRV_SAMSUNG))
		return;

	ddata->sec_dev = sec_device_create(ddata, "hall_ic");
	if (IS_ERR_OR_NULL(ddata->sec_dev)) {
		dev_err(ddata->dev, "failed to create /sys/class/sec/hall_ic\n");
		ddata->sec_dev = NULL;
		return;
	}

	ret = device_create_file(ddata->sec_dev, &dev_attr_hall_number);
	if (ret)
		dev_warn(ddata->dev, "failed to create hall_number attr: %d\n", ret);

	ret = device_create_file(ddata->sec_dev, &dev_attr_debounce);
	if (ret)
		dev_warn(ddata->dev, "failed to create debounce attr: %d\n", ret);

	list_for_each_entry(hall, &ddata->halls, list) {
		const struct device_attribute *attr = NULL;

		if (hall->event == HALL_SW_FLIP)
			attr = &dev_attr_hall_detect;
		else if (hall->event == HALL_SW_WACOM_HALL)
			attr = &dev_attr_hall_wacom_detect;
		else if (hall->event == HALL_SW_CERTIFYHALL)
			attr = &dev_attr_certify_hall_detect;

		if (attr) {
			ret = device_create_file(ddata->sec_dev, attr);
			if (ret)
				dev_warn(ddata->dev,
					 "failed to create %s attr: %d\n",
					 attr->attr.name, ret);
		}
	}
}

static int hall_ic_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node, *pp;
	struct hall_ic_drvdata *ddata;
	struct hall_ic_data *hall;
	int ret;

	if (!np)
		return -ENODEV;

	ddata = devm_kzalloc(dev, sizeof(*ddata), GFP_KERNEL);
	if (!ddata)
		return -ENOMEM;

	ddata->dev = dev;
	mutex_init(&ddata->lock);
	INIT_LIST_HEAD(&ddata->halls);

	if (of_property_read_u32(np, "hall_ic,debounce-interval",
				 &ddata->debounce_ms))
		ddata->debounce_ms = HALL_DEFAULT_DEBOUNCE_MS;

	for_each_available_child_of_node(np, pp) {
		u32 dt_event = 0;

		hall = devm_kzalloc(dev, sizeof(*hall), GFP_KERNEL);
		if (!hall) {
			of_node_put(pp);
			return -ENOMEM;
		}

		hall->ddata = ddata;
		if (of_property_read_string(pp, "label", &hall->name))
			hall->name = pp->name;

		if (of_property_read_u32(pp, "event", &dt_event)) {
			dev_err(dev, "hall child %pOF missing event property\n", pp);
			of_node_put(pp);
			return -EINVAL;
		}

		ret = hall_ic_map_event(dt_event, &hall->event);
		if (ret) {
			dev_err(dev, "hall child %s has unsupported event 0x%x\n",
				hall->name, dt_event);
			of_node_put(pp);
			return ret;
		}

		hall->gpiod = devm_fwnode_gpiod_get(dev, of_fwnode_handle(pp),
						    NULL, GPIOD_IN, hall->name);
		if (IS_ERR(hall->gpiod)) {
			ret = PTR_ERR(hall->gpiod);
			of_node_put(pp);
			return dev_err_probe(dev, ret,
					     "failed to get gpio for %s\n",
					     hall->name);
		}

		hall->irq = gpiod_to_irq(hall->gpiod);
		if (hall->irq < 0) {
			ret = hall->irq;
			of_node_put(pp);
			return dev_err_probe(dev, ret,
					     "failed to get irq for %s\n",
					     hall->name);
		}

		INIT_DELAYED_WORK(&hall->dwork, hall_ic_work);
		list_add_tail(&hall->list, &ddata->halls);
		ddata->nhalls++;
	}

	if (!ddata->nhalls)
		return -ENODEV;

	device_init_wakeup(dev, true);
	platform_set_drvdata(pdev, ddata);

	list_for_each_entry(hall, &ddata->halls, list) {
		hall->ws = wakeup_source_register(dev, hall->name);
		if (!hall->ws) {
			ret = -ENOMEM;
			goto err_cleanup;
		}

		ret = hall_ic_register_input(hall);
		if (ret) {
			dev_err(dev, "failed to register input %s: %d\n",
				hall->name, ret);
			goto err_cleanup;
		}

		ret = devm_request_threaded_irq(dev, hall->irq, NULL,
						hall_ic_irq_handler,
						IRQF_TRIGGER_RISING |
						IRQF_TRIGGER_FALLING |
						IRQF_ONESHOT,
						hall->name, hall);
		if (ret) {
			dev_err(dev, "failed to request irq %d for %s: %d\n",
				hall->irq, hall->name, ret);
			goto err_cleanup;
		}
	}

	hall_ic_create_sec_sysfs(ddata);
	ddata->probe_done = true;

	dev_info(dev, "probed %u hall sensors (debounce=%ums)\n",
		 ddata->nhalls, ddata->debounce_ms);
	return 0;

err_cleanup:
	list_for_each_entry(hall, &ddata->halls, list) {
		cancel_delayed_work_sync(&hall->dwork);
		if (hall->ws)
			wakeup_source_unregister(hall->ws);
	}
	device_init_wakeup(dev, false);
	return ret;
}

static void hall_ic_remove(struct platform_device *pdev)
{
	struct hall_ic_drvdata *ddata = platform_get_drvdata(pdev);
	struct hall_ic_data *hall;

	list_for_each_entry(hall, &ddata->halls, list) {
		cancel_delayed_work_sync(&hall->dwork);
		if (hall->ws)
			wakeup_source_unregister(hall->ws);
	}

	if (ddata->sec_dev)
		sec_device_destroy(ddata->sec_dev->devt);

	device_init_wakeup(&pdev->dev, false);
}

static int hall_ic_suspend(struct device *dev)
{
	struct hall_ic_drvdata *ddata = dev_get_drvdata(dev);
	struct hall_ic_data *hall;

	list_for_each_entry(hall, &ddata->halls, list)
		enable_irq_wake(hall->irq);

	return 0;
}

static int hall_ic_resume(struct device *dev)
{
	struct hall_ic_drvdata *ddata = dev_get_drvdata(dev);
	struct hall_ic_data *hall;

	list_for_each_entry(hall, &ddata->halls, list) {
		int state;

		disable_irq_wake(hall->irq);
		mutex_lock(&ddata->lock);
		state = hall_ic_read_state(hall);
		hall->state = state;
		hall_ic_update_cover_state(hall, state);
		if (hall->input) {
			input_report_switch(hall->input, hall->event, state);
			input_sync(hall->input);
		}
		mutex_unlock(&ddata->lock);
	}

	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(hall_ic_pm_ops, hall_ic_suspend, hall_ic_resume);

static const struct of_device_id hall_ic_dt_ids[] = {
	{ .compatible = "hall_ic" },
	{ }
};
MODULE_DEVICE_TABLE(of, hall_ic_dt_ids);

static struct platform_driver hall_ic_driver = {
	.probe = hall_ic_probe,
	.remove = hall_ic_remove,
	.driver = {
		.name = "hall_ic",
		.pm = pm_sleep_ptr(&hall_ic_pm_ops),
		.of_match_table = hall_ic_dt_ids,
	},
};
module_platform_driver(hall_ic_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Samsung Hall IC driver for magnetic covers");
