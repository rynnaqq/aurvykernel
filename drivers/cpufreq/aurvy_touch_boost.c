// SPDX-License-Identifier: GPL-2.0
/*
 * AURVY Touch Response Engine (drivers/cpufreq/aurvy_touch_boost.c)
 *
 * KMI-safe, thermal-respecting touch-triggered CPU frequency boost using
 * standard mainline Linux input_register_handler() + FREQ_QOS_MIN requests.
 *
 * Design guarantees:
 *  - Integrates with any GKI/vendor touchscreen driver (including MediaTek
 *    out-of-tree touch drivers like gt9896s/gt9886) via Linux input core.
 *  - Uses FREQ_QOS_MIN per CPUFreq policy, so thermal FREQ_QOS_MAX limits
 *    and hardware safety caps ALWAYS take precedence.
 *  - Automatically discovers vendor CPUFreq policies created after boot via
 *    CPUFREQ_POLICY_NOTIFIER and cleans up cleanly on CPUFREQ_REMOVE_POLICY.
 *  - Debounces rapid touch events (cooldown_ms) to prevent boost spam,
 *    expires automatically (duration_ms), and cancels immediately on suspend.
 */

#include <linux/atomic.h>
#include <linux/aurvy.h>
#include <linux/cpufreq.h>
#include <linux/init.h>
#include <linux/input.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm_qos.h>
#include <linux/slab.h>
#include <linux/suspend.h>
#include <linux/workqueue.h>

#define AURVY_MAX_POLICIES	8

struct aurvy_policy_slot {
	bool active;
	unsigned int cpu;
	unsigned int min_freq;
	unsigned int max_freq;
	struct cpufreq_policy *policy;
	struct freq_qos_request req;
};

static bool enabled = true;
module_param(enabled, bool, 0644);
MODULE_PARM_DESC(enabled, "Enable AURVY touch-triggered CPU boost");

static unsigned int duration_ms = 80;
module_param(duration_ms, uint, 0644);
MODULE_PARM_DESC(duration_ms, "Touch boost duration in ms (clamped 20..500)");

static unsigned int min_freq_pct = 55;
module_param(min_freq_pct, uint, 0644);
MODULE_PARM_DESC(min_freq_pct, "Boost floor % of cluster freq span (0..85)");

static unsigned int cooldown_ms = 40;
module_param(cooldown_ms, uint, 0644);
MODULE_PARM_DESC(cooldown_ms, "Minimum interval between boost triggers in ms");

static bool boost_big_cluster = true;
module_param(boost_big_cluster, bool, 0644);
MODULE_PARM_DESC(boost_big_cluster, "Include highest-capacity CPU cluster");

static unsigned long boost_count;
module_param(boost_count, ulong, 0444);
MODULE_PARM_DESC(boost_count, "Total touch boost activations since boot");

static unsigned int active_policies;
module_param(active_policies, uint, 0444);
MODULE_PARM_DESC(active_policies, "Number of CPUFreq policies attached");

static DEFINE_MUTEX(boost_lock);
static struct aurvy_policy_slot slots[AURVY_MAX_POLICIES];
static struct workqueue_struct *boost_wq;
static struct work_struct boost_work;
static struct delayed_work unboost_work;
static atomic64_t last_boost_ns = ATOMIC64_INIT(0);
static atomic_t is_suspended = ATOMIC_INIT(0);

static void aurvy_attach_policy_locked(struct cpufreq_policy *policy)
{
	int i, free_idx = -1, ret;

	if (!policy)
		return;

	for (i = 0; i < AURVY_MAX_POLICIES; i++) {
		if (slots[i].active && slots[i].policy == policy) {
			slots[i].min_freq = policy->cpuinfo.min_freq;
			slots[i].max_freq = policy->cpuinfo.max_freq;
			return;
		}
		if (!slots[i].active && free_idx < 0)
			free_idx = i;
	}

	if (free_idx < 0)
		return;

	ret = freq_qos_add_request(&policy->constraints, &slots[free_idx].req,
				   FREQ_QOS_MIN, FREQ_QOS_MIN_DEFAULT_VALUE);
	if (ret < 0) {
		pr_warn("aurvy_touch_boost: freq_qos_add_request(cpu%u) failed: %d\n",
			policy->cpu, ret);
		return;
	}

	slots[free_idx].active = true;
	slots[free_idx].cpu = policy->cpu;
	slots[free_idx].min_freq = policy->cpuinfo.min_freq;
	slots[free_idx].max_freq = policy->cpuinfo.max_freq;
	slots[free_idx].policy = policy;
	active_policies++;
}

static void aurvy_detach_policy_locked(struct cpufreq_policy *policy)
{
	int i;

	if (!policy)
		return;

	for (i = 0; i < AURVY_MAX_POLICIES; i++) {
		if (slots[i].active && slots[i].policy == policy) {
			freq_qos_remove_request(&slots[i].req);
			memset(&slots[i], 0, sizeof(slots[i]));
			if (active_policies > 0)
				active_policies--;
			return;
		}
	}
}

static void aurvy_scan_existing_policies_locked(void)
{
	int cpu;

	for_each_online_cpu(cpu) {
		struct cpufreq_policy *policy = cpufreq_cpu_get(cpu);

		if (!policy)
			continue;
		aurvy_attach_policy_locked(policy);
		cpufreq_cpu_put(policy);
	}
}

static void aurvy_reset_boost_locked(void)
{
	int i;

	for (i = 0; i < AURVY_MAX_POLICIES; i++) {
		if (slots[i].active)
			freq_qos_update_request(&slots[i].req,
						FREQ_QOS_MIN_DEFAULT_VALUE);
	}
}

static void aurvy_unboost_work_fn(struct work_struct *work)
{
	mutex_lock(&boost_lock);
	aurvy_reset_boost_locked();
	mutex_unlock(&boost_lock);
}

static void aurvy_boost_work_fn(struct work_struct *work)
{
	unsigned int dur_ms, pct, highest_max = 0;
	int i;

	if (!READ_ONCE(enabled) || atomic_read(&is_suspended))
		return;

	dur_ms = clamp(READ_ONCE(duration_ms), AURVY_TOUCH_BOOST_MIN_MS,
		       AURVY_TOUCH_BOOST_MAX_MS);
	pct = min(READ_ONCE(min_freq_pct), AURVY_TOUCH_BOOST_MAX_PCT);

	mutex_lock(&boost_lock);
	if (active_policies == 0)
		aurvy_scan_existing_policies_locked();

	for (i = 0; i < AURVY_MAX_POLICIES; i++) {
		if (slots[i].active && slots[i].max_freq > highest_max)
			highest_max = slots[i].max_freq;
	}

	for (i = 0; i < AURVY_MAX_POLICIES; i++) {
		unsigned int target;

		if (!slots[i].active)
			continue;
		if (!READ_ONCE(boost_big_cluster) &&
		    active_policies > 1 &&
		    slots[i].max_freq == highest_max)
			continue;

		target = aurvy_calc_boost_freq(slots[i].min_freq,
					       slots[i].max_freq, pct);
		freq_qos_update_request(&slots[i].req, target);
	}

	boost_count++;
	mutex_unlock(&boost_lock);

	mod_delayed_work(boost_wq, &unboost_work, msecs_to_jiffies(dur_ms));
}

static int aurvy_cpufreq_policy_cb(struct notifier_block *nb,
				   unsigned long val, void *data)
{
	struct cpufreq_policy *policy = data;

	mutex_lock(&boost_lock);
	if (val == CPUFREQ_CREATE_POLICY)
		aurvy_attach_policy_locked(policy);
	else if (val == CPUFREQ_REMOVE_POLICY)
		aurvy_detach_policy_locked(policy);
	mutex_unlock(&boost_lock);

	return NOTIFY_OK;
}

static struct notifier_block aurvy_cpufreq_nb = {
	.notifier_call = aurvy_cpufreq_policy_cb,
};

static int aurvy_pm_cb(struct notifier_block *nb, unsigned long action,
		       void *data)
{
	switch (action) {
	case PM_SUSPEND_PREPARE:
		atomic_set(&is_suspended, 1);
		cancel_work_sync(&boost_work);
		cancel_delayed_work_sync(&unboost_work);
		mutex_lock(&boost_lock);
		aurvy_reset_boost_locked();
		mutex_unlock(&boost_lock);
		break;
	case PM_POST_SUSPEND:
		atomic_set(&is_suspended, 0);
		break;
	default:
		break;
	}
	return NOTIFY_OK;
}

static struct notifier_block aurvy_pm_nb = {
	.notifier_call = aurvy_pm_cb,
};

static void aurvy_input_event(struct input_handle *handle, unsigned int type,
			      unsigned int code, int value)
{
	s64 now_ns, last_ns, cd_ns;

	if (!READ_ONCE(enabled) || atomic_read(&is_suspended))
		return;

	if (type == EV_ABS) {
		if (code != ABS_MT_POSITION_X && code != ABS_MT_POSITION_Y &&
		    code != ABS_MT_TRACKING_ID)
			return;
	} else if (type == EV_KEY) {
		if (code != BTN_TOUCH || value != 1)
			return;
	} else {
		return;
	}

	now_ns = ktime_get_ns();
	last_ns = atomic64_read(&last_boost_ns);
	cd_ns = (s64)READ_ONCE(cooldown_ms) * NSEC_PER_MSEC;

	if (now_ns - last_ns < cd_ns)
		return;

	if (atomic64_cmpxchg(&last_boost_ns, last_ns, now_ns) == last_ns)
		queue_work(boost_wq, &boost_work);
}

static int aurvy_input_connect(struct input_handler *handler,
			       struct input_dev *dev,
			       const struct input_device_id *id)
{
	struct input_handle *handle;
	int err;

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return -ENOMEM;

	handle->dev = dev;
	handle->handler = handler;
	handle->name = "aurvy_touch_boost";

	err = input_register_handle(handle);
	if (err)
		goto err_free;

	err = input_open_device(handle);
	if (err)
		goto err_unreg;

	pr_info("aurvy_touch_boost: attached to input device '%s'\n",
		dev->name ? dev->name : "unknown");
	return 0;

err_unreg:
	input_unregister_handle(handle);
err_free:
	kfree(handle);
	return err;
}

static void aurvy_input_disconnect(struct input_handle *handle)
{
	input_close_device(handle);
	input_unregister_handle(handle);
	kfree(handle);
}

static const struct input_device_id aurvy_touch_ids[] = {
	{
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT |
			 INPUT_DEVICE_ID_MATCH_ABSBIT,
		.evbit = { BIT_MASK(EV_ABS) },
		.absbit = {
			[BIT_WORD(ABS_MT_POSITION_X)] =
				BIT_MASK(ABS_MT_POSITION_X),
		},
	},
	{
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT |
			 INPUT_DEVICE_ID_MATCH_KEYBIT,
		.evbit = { BIT_MASK(EV_KEY) },
		.keybit = {
			[BIT_WORD(BTN_TOUCH)] = BIT_MASK(BTN_TOUCH),
		},
	},
	{ },
};

static struct input_handler aurvy_input_handler = {
	.event		= aurvy_input_event,
	.connect	= aurvy_input_connect,
	.disconnect	= aurvy_input_disconnect,
	.name		= "aurvy_touch_boost",
	.id_table	= aurvy_touch_ids,
};

static int __init aurvy_touch_boost_init(void)
{
	int ret;

	boost_wq = alloc_workqueue("aurvy_tboost",
				   WQ_HIGHPRI | WQ_UNBOUND, 1);
	if (!boost_wq)
		return -ENOMEM;

	INIT_WORK(&boost_work, aurvy_boost_work_fn);
	INIT_DELAYED_WORK(&unboost_work, aurvy_unboost_work_fn);

	ret = cpufreq_register_notifier(&aurvy_cpufreq_nb,
					CPUFREQ_POLICY_NOTIFIER);
	if (ret)
		goto err_wq;

	mutex_lock(&boost_lock);
	aurvy_scan_existing_policies_locked();
	mutex_unlock(&boost_lock);

	register_pm_notifier(&aurvy_pm_nb);

	ret = input_register_handler(&aurvy_input_handler);
	if (ret)
		goto err_unreg;

	pr_info("aurvy_touch_boost: initialized (duration=%ums, floor=%u%%, cooldown=%ums)\n",
		duration_ms, min_freq_pct, cooldown_ms);
	return 0;

err_unreg:
	unregister_pm_notifier(&aurvy_pm_nb);
	cpufreq_unregister_notifier(&aurvy_cpufreq_nb, CPUFREQ_POLICY_NOTIFIER);
err_wq:
	destroy_workqueue(boost_wq);
	return ret;
}
late_initcall(aurvy_touch_boost_init);

MODULE_LICENSE("GPL v2");
