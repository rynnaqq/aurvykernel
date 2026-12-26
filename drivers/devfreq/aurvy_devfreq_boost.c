// SPDX-License-Identifier: GPL-2.0
/*
 * AURVY devfreq touch boost (drivers/devfreq/aurvy_devfreq_boost.c)
 *
 * Raises the minimum frequency of GPU (and optionally DRAM) devfreq devices
 * for a moment after a touch, using DEV_PM_QOS_MIN_FREQUENCY requests. Thermal
 * DEV_PM_QOS_MAX_FREQUENCY limits and disabled OPPs always win.
 *
 * A GPU whose devfreq profile never polls its load is not attached. MediaTek
 * GPUs (stock X6882 included) are run by the vendor GED driver; their devfreq
 * node only passes thermal ceilings on, so a floor requested here would be
 * counted as a boost without ever reaching the GPU.
 */

#include <linux/atomic.h>
#include <linux/aurvy.h>
#include <linux/device.h>
#include <linux/init.h>
#include <linux/input.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm_qos.h>
#include <linux/slab.h>
#include <linux/suspend.h>
#include <linux/workqueue.h>
#include "governor.h"

#define AURVY_DF_SLOTS	4

struct aurvy_df_slot {
	struct devfreq *df;
	struct dev_pm_qos_request min_req;
	struct dev_pm_qos_request max_req;	/* see aurvy_df_release() */
	unsigned long idle_hz;			/* rate before the boost */
	bool is_gpu;
	bool boosted;
};

static bool enabled = true;
module_param(enabled, bool, 0644);
MODULE_PARM_DESC(enabled, "Enable the devfreq touch boost");

static bool boost_ddr;
module_param(boost_ddr, bool, 0644);
MODULE_PARM_DESC(boost_ddr, "Also boost the DRAM bus (0=off)");

static unsigned int duration_ms = 80;
module_param(duration_ms, uint, 0644);
MODULE_PARM_DESC(duration_ms, "Boost duration in ms (clamped 20..500)");

static unsigned int cooldown_ms = 50;
module_param(cooldown_ms, uint, 0644);
MODULE_PARM_DESC(cooldown_ms, "Minimum interval between boosts in ms");

static unsigned int gpu_min_freq_pct = 50;
module_param(gpu_min_freq_pct, uint, 0644);
MODULE_PARM_DESC(gpu_min_freq_pct, "GPU floor as % of its frequency span (0..85)");

static unsigned int ddr_min_freq_pct = 40;
module_param(ddr_min_freq_pct, uint, 0644);
MODULE_PARM_DESC(ddr_min_freq_pct, "DRAM floor as % of its frequency span (0..85)");

static unsigned int attached_gpu;
module_param(attached_gpu, uint, 0444);
MODULE_PARM_DESC(attached_gpu, "GPU devfreq devices this driver can boost");

static unsigned int attached_ddr;
module_param(attached_ddr, uint, 0444);
MODULE_PARM_DESC(attached_ddr, "DRAM devfreq devices this driver can boost");

static unsigned long boost_count;
module_param(boost_count, ulong, 0444);
MODULE_PARM_DESC(boost_count, "Boosts applied since boot");

static unsigned int last_gpu_khz;
module_param(last_gpu_khz, uint, 0444);
MODULE_PARM_DESC(last_gpu_khz, "Last GPU floor requested (kHz)");

/* Protects the slots, so no work can touch a device once it is detached. */
static DEFINE_MUTEX(df_lock);
static struct aurvy_df_slot slots[AURVY_DF_SLOTS];
static atomic64_t last_boost_ns = ATOMIC64_INIT(0);
static bool suspended;

static void aurvy_df_release(struct aurvy_df_slot *s)
{
	if (!s->boosted)
		return;

	s->boosted = false;
	dev_pm_qos_update_request(&s->min_req, 0);
	if (s->df->profile->polling_ms)
		return;

	/*
	 * Without polling the governor keeps the boosted rate (the userspace
	 * governor returns the previous one). Pull it down with a ceiling that
	 * lasts only as long as the update.
	 */
	dev_pm_qos_update_request(&s->max_req,
				  DIV_ROUND_UP(max(s->idle_hz, s->df->scaling_min_freq),
					       1000));
	dev_pm_qos_update_request(&s->max_req, PM_QOS_MAX_FREQUENCY_DEFAULT_VALUE);
}

static void aurvy_df_release_all(void)
{
	int i;

	mutex_lock(&df_lock);
	for (i = 0; i < AURVY_DF_SLOTS; i++) {
		if (slots[i].df)
			aurvy_df_release(&slots[i]);
	}
	mutex_unlock(&df_lock);
}

static void aurvy_df_unboost_fn(struct work_struct *work)
{
	aurvy_df_release_all();
}
static DECLARE_DELAYED_WORK(unboost_work, aurvy_df_unboost_fn);

static void aurvy_df_boost_fn(struct work_struct *work)
{
	bool boosted = false;
	int i;

	mutex_lock(&df_lock);
	for (i = 0; i < AURVY_DF_SLOTS && !READ_ONCE(suspended); i++) {
		struct aurvy_df_slot *s = &slots[i];
		unsigned int khz;

		if (!s->df || (!s->is_gpu && !READ_ONCE(boost_ddr)))
			continue;

		khz = aurvy_calc_devfreq_boost_khz(s->df->scaling_min_freq,
						   s->df->scaling_max_freq,
						   s->is_gpu ? READ_ONCE(gpu_min_freq_pct) :
							       READ_ONCE(ddr_min_freq_pct));
		if (!khz)
			continue;

		if (!s->boosted)
			s->idle_hz = READ_ONCE(s->df->previous_freq);
		s->boosted = true;
		dev_pm_qos_update_request(&s->min_req, khz);
		if (s->is_gpu)
			last_gpu_khz = khz;
		boosted = true;
	}
	if (boosted) {
		boost_count++;
		mod_delayed_work(system_highpri_wq, &unboost_work,
				 msecs_to_jiffies(clamp(READ_ONCE(duration_ms),
							AURVY_TOUCH_BOOST_MIN_MS,
							AURVY_TOUCH_BOOST_MAX_MS)));
	}
	mutex_unlock(&df_lock);
}
static DECLARE_WORK(boost_work, aurvy_df_boost_fn);

/* Called by devfreq_add_device() once the device is fully set up. */
void aurvy_devfreq_boost_attach(struct devfreq *df)
{
	struct device *dev = df->dev.parent;
	const char *name = dev_name(dev);
	bool gpu = aurvy_strcasestr(name, "mali") || aurvy_strcasestr(name, "gpu");
	int i;

	if (!gpu && !aurvy_strcasestr(name, "dvfsrc") && !aurvy_strcasestr(name, "ddr"))
		return;

	if (gpu && !df->profile->polling_ms) {
		dev_info(dev, "aurvy_devfreq_boost: devfreq does not set this GPU's speed, not attaching\n");
		return;
	}

	mutex_lock(&df_lock);
	for (i = 0; i < AURVY_DF_SLOTS; i++) {
		struct aurvy_df_slot *s = &slots[i];

		if (s->df)
			continue;
		if (dev_pm_qos_add_request(dev, &s->min_req,
					   DEV_PM_QOS_MIN_FREQUENCY, 0) < 0)
			break;
		if (dev_pm_qos_add_request(dev, &s->max_req, DEV_PM_QOS_MAX_FREQUENCY,
					   PM_QOS_MAX_FREQUENCY_DEFAULT_VALUE) < 0) {
			dev_pm_qos_remove_request(&s->min_req);
			break;
		}
		s->df = df;
		s->is_gpu = gpu;
		if (gpu)
			attached_gpu++;
		else
			attached_ddr++;
		break;
	}
	mutex_unlock(&df_lock);
}

/* Called by devfreq_remove_device() before the device is torn down. */
void aurvy_devfreq_boost_detach(struct devfreq *df)
{
	int i;

	mutex_lock(&df_lock);
	for (i = 0; i < AURVY_DF_SLOTS; i++) {
		struct aurvy_df_slot *s = &slots[i];

		if (s->df != df)
			continue;
		if (s->is_gpu)
			attached_gpu--;
		else
			attached_ddr--;
		dev_pm_qos_remove_request(&s->min_req);
		dev_pm_qos_remove_request(&s->max_req);
		memset(s, 0, sizeof(*s));
	}
	mutex_unlock(&df_lock);
}

static int aurvy_df_pm_cb(struct notifier_block *nb, unsigned long action, void *data)
{
	if (action == PM_SUSPEND_PREPARE) {
		WRITE_ONCE(suspended, true);
		cancel_work_sync(&boost_work);
		cancel_delayed_work_sync(&unboost_work);
		aurvy_df_release_all();
	} else if (action == PM_POST_SUSPEND) {
		WRITE_ONCE(suspended, false);
	}
	return NOTIFY_OK;
}

static struct notifier_block aurvy_df_pm_nb = {
	.notifier_call = aurvy_df_pm_cb,
};

static void aurvy_df_input_event(struct input_handle *handle, unsigned int type,
				 unsigned int code, int value)
{
	s64 now_ns, last_ns;

	/* Contacts and motion only; a bare finger-up is not worth a boost. */
	if (!(type == EV_ABS && (code == ABS_MT_POSITION_X ||
				 code == ABS_MT_POSITION_Y ||
				 (code == ABS_MT_TRACKING_ID && value >= 0))) &&
	    !(type == EV_KEY && code == BTN_TOUCH && value == 1))
		return;

	if (!READ_ONCE(enabled) || READ_ONCE(suspended) ||
	    (!READ_ONCE(attached_gpu) &&
	     !(READ_ONCE(boost_ddr) && READ_ONCE(attached_ddr))))
		return;

	now_ns = ktime_get_ns();
	last_ns = atomic64_read(&last_boost_ns);
	if (now_ns - last_ns < (s64)READ_ONCE(cooldown_ms) * NSEC_PER_MSEC)
		return;
	if (atomic64_cmpxchg(&last_boost_ns, last_ns, now_ns) == last_ns)
		queue_work(system_highpri_wq, &boost_work);
}

static int aurvy_df_input_connect(struct input_handler *handler, struct input_dev *dev,
				  const struct input_device_id *id)
{
	struct input_handle *handle;
	int err;

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return -ENOMEM;

	handle->dev = dev;
	handle->handler = handler;
	handle->name = "aurvy_devfreq_boost";

	err = input_register_handle(handle);
	if (err)
		goto err_free;

	err = input_open_device(handle);
	if (err)
		goto err_unreg;

	return 0;

err_unreg:
	input_unregister_handle(handle);
err_free:
	kfree(handle);
	return err;
}

static void aurvy_df_input_disconnect(struct input_handle *handle)
{
	input_close_device(handle);
	input_unregister_handle(handle);
	kfree(handle);
}

static const struct input_device_id aurvy_df_touch_ids[] = {
	{
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT | INPUT_DEVICE_ID_MATCH_ABSBIT,
		.evbit = { BIT_MASK(EV_ABS) },
		.absbit = {
			[BIT_WORD(ABS_MT_POSITION_X)] = BIT_MASK(ABS_MT_POSITION_X),
		},
	},
	{ },
};

static struct input_handler aurvy_df_input_handler = {
	.event		= aurvy_df_input_event,
	.connect	= aurvy_df_input_connect,
	.disconnect	= aurvy_df_input_disconnect,
	.name		= "aurvy_devfreq_boost",
	.id_table	= aurvy_df_touch_ids,
};

static int __init aurvy_devfreq_boost_init(void)
{
	int ret;

	ret = register_pm_notifier(&aurvy_df_pm_nb);
	if (ret)
		return ret;

	ret = input_register_handler(&aurvy_df_input_handler);
	if (ret)
		unregister_pm_notifier(&aurvy_df_pm_nb);
	return ret;
}
late_initcall(aurvy_devfreq_boost_init);

MODULE_LICENSE("GPL v2");
