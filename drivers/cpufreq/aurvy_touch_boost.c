// SPDX-License-Identifier: GPL-2.0
/*
 * AURVY Touch Response Engine (drivers/cpufreq/aurvy_touch_boost.c)
 *
 * KMI-safe touch-triggered CPU frequency boost using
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
 *  - Boosts the big cluster only for swipes, multi-touch and rapid taps
 *    (smart_big_cluster); a single light tap boosts the little cluster alone.
 */

#include <linux/atomic.h>
#include <linux/aurvy.h>
#include <linux/bitops.h>
#include <linux/cpufreq.h>
#include <linux/init.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm_qos.h>
#include <linux/slab.h>
#include <linux/suspend.h>
#include <linux/workqueue.h>

#define AURVY_MAX_POLICIES		8

struct aurvy_policy_slot {
	bool active;
	unsigned int cpu;
	unsigned int min_freq;
	unsigned int max_freq;
	struct cpufreq_policy *policy;
	struct freq_qos_request req;
	bool boosted;
	unsigned long until;	/* jiffies when the boost expires */
};

/* Touch tracking for one input device, serialized by its event_lock. */
struct aurvy_touch_dev {
	struct input_handle handle;
	unsigned long fingers;	/* bitmap of slots in contact */
	unsigned int slot;
	int x, y;		/* slot 0 position */
	int down_x, down_y;	/* slot 0 position at touch-down */
	bool slot0_down;	/* slot 0 touched down in this report */
	bool touched;		/* contact or motion in this report */
	bool lifted;		/* finger-up in this report */
	s64 last_down_ns;
	u64 since_prev_ms;	/* gap before the touch-down in this report */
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

static bool smart_big_cluster = true;
module_param(smart_big_cluster, bool, 0644);
MODULE_PARM_DESC(smart_big_cluster, "Boost the big cluster only for swipes, multi-touch and rapid taps (0=every touch)");

static unsigned int big_move_px = 48;
module_param(big_move_px, uint, 0644);
MODULE_PARM_DESC(big_move_px, "Finger travel since touch-down that counts as a swipe");

static unsigned int big_rapid_ms = 250;
module_param(big_rapid_ms, uint, 0644);
MODULE_PARM_DESC(big_rapid_ms, "Maximum gap between touch-downs that counts as rapid tapping (ms)");

static unsigned long boost_count;
module_param(boost_count, ulong, 0444);
MODULE_PARM_DESC(boost_count, "Total touch boost activations since boot");

static unsigned long little_only_boost_count;
module_param(little_only_boost_count, ulong, 0444);
MODULE_PARM_DESC(little_only_boost_count, "Boosts that left the big cluster alone");

static unsigned long big_boost_count;
module_param(big_boost_count, ulong, 0444);
MODULE_PARM_DESC(big_boost_count, "Boosts that included the big cluster");

static unsigned int active_policies;
module_param(active_policies, uint, 0444);
MODULE_PARM_DESC(active_policies, "Number of CPUFreq policies attached");

static DEFINE_MUTEX(boost_lock);
static struct aurvy_policy_slot slots[AURVY_MAX_POLICIES];
static struct workqueue_struct *boost_wq;
static struct work_struct boost_work;
static struct delayed_work unboost_work;
static atomic64_t last_boost_ns = ATOMIC64_INIT(0);
static atomic64_t last_big_ns = ATOMIC64_INIT(0);
static atomic_t want_big = ATOMIC_INIT(0);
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
		if (!slots[i].boosted)
			continue;
		slots[i].boosted = false;
		freq_qos_update_request(&slots[i].req,
					FREQ_QOS_MIN_DEFAULT_VALUE);
	}
}

/* Drop expired boosts and re-arm the work for the next one to expire. */
static void aurvy_expire_boosts_locked(void)
{
	unsigned long now = jiffies, next = 0;
	bool pending = false;
	int i;

	for (i = 0; i < AURVY_MAX_POLICIES; i++) {
		if (!slots[i].boosted)
			continue;

		if (time_after_eq(now, slots[i].until)) {
			slots[i].boosted = false;
			freq_qos_update_request(&slots[i].req,
						FREQ_QOS_MIN_DEFAULT_VALUE);
		} else if (!pending || time_before(slots[i].until, next)) {
			next = slots[i].until;
			pending = true;
		}
	}

	if (pending)
		mod_delayed_work(boost_wq, &unboost_work, next - now);
}

/*
 * If a floor leaves no step below a limit that lies between two steps, cpufreq
 * raises the limit to the next step. Keep the floor on a step every limit allows.
 */
static unsigned int aurvy_cap_to_limits(struct cpufreq_policy *policy,
					unsigned int khz)
{
	unsigned int limit = freq_qos_read_value(&policy->constraints,
						 FREQ_QOS_MAX);
	struct cpufreq_frequency_table *pos;
	unsigned int top = 0;

	if (!policy->freq_table)
		return khz;

	cpufreq_for_each_valid_entry(pos, policy->freq_table) {
		if (pos->frequency <= limit)
			top = max(top, pos->frequency);
	}

	return min(khz, top);
}

static void aurvy_unboost_work_fn(struct work_struct *work)
{
	mutex_lock(&boost_lock);
	aurvy_expire_boosts_locked();
	mutex_unlock(&boost_lock);
}

static void aurvy_boost_work_fn(struct work_struct *work)
{
	unsigned int dur_ms, pct, big_pct, highest_max = 0;
	int i;
	bool big = atomic_xchg(&want_big, 0);
	bool any_boosted = false, big_boosted = false;

	if (!READ_ONCE(enabled) || atomic_read(&is_suspended))
		return;

	dur_ms = clamp(READ_ONCE(duration_ms), AURVY_TOUCH_BOOST_MIN_MS,
		       AURVY_TOUCH_BOOST_MAX_MS);
	pct = min(READ_ONCE(min_freq_pct), AURVY_TOUCH_BOOST_MAX_PCT);

	mutex_lock(&boost_lock);
	if (active_policies == 0)
		aurvy_scan_existing_policies_locked();

	big_pct = READ_ONCE(boost_big_cluster) ? pct : 0;

	for (i = 0; i < AURVY_MAX_POLICIES; i++) {
		if (slots[i].active && slots[i].max_freq > highest_max)
			highest_max = slots[i].max_freq;
	}

	for (i = 0; i < AURVY_MAX_POLICIES; i++) {
		unsigned int target_pct, target;
		bool is_big;

		if (!slots[i].active)
			continue;

		is_big = (active_policies > 1 &&
			  slots[i].max_freq == highest_max);
		target_pct = is_big ? big_pct : pct;

		/* A little-only touch leaves a running big boost to its own expiry. */
		if (is_big && !big)
			continue;

		if (target_pct == 0) {
			slots[i].boosted = false;
			freq_qos_update_request(&slots[i].req,
						FREQ_QOS_MIN_DEFAULT_VALUE);
			continue;
		}

		target = aurvy_calc_boost_freq(slots[i].min_freq,
					       slots[i].max_freq, target_pct);
		target = aurvy_cap_to_limits(slots[i].policy, target);
		freq_qos_update_request(&slots[i].req, target);
		slots[i].until = jiffies + msecs_to_jiffies(dur_ms);
		slots[i].boosted = true;
		any_boosted = true;
		big_boosted |= is_big;
	}

	if (big_boosted)
		big_boost_count++;
	else if (any_boosted)
		little_only_boost_count++;
	if (any_boosted)
		boost_count++;
	aurvy_expire_boosts_locked();
	mutex_unlock(&boost_lock);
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

static void aurvy_queue_boost(bool big)
{
	/* A big boost is not held back by an earlier little-only one. */
	atomic64_t *last = big ? &last_big_ns : &last_boost_ns;
	s64 now_ns = ktime_get_ns();
	s64 last_ns = atomic64_read(last);

	if (now_ns - last_ns < (s64)READ_ONCE(cooldown_ms) * NSEC_PER_MSEC)
		return;
	if (atomic64_cmpxchg(last, last_ns, now_ns) != last_ns)
		return;

	if (big) {
		atomic64_set(&last_boost_ns, now_ns);
		atomic_set(&want_big, 1);
	}
	queue_work(boost_wq, &boost_work);
}

static void aurvy_track_contact(struct aurvy_touch_dev *td, bool down)
{
	s64 now_ns;

	if (!down) {
		if (td->slot < BITS_PER_LONG)
			__clear_bit(td->slot, &td->fingers);
		td->lifted = true;
		return;
	}

	now_ns = ktime_get_ns();
	td->since_prev_ms = td->last_down_ns ?
		div_u64(now_ns - td->last_down_ns, NSEC_PER_MSEC) : 0;
	td->last_down_ns = now_ns;
	if (td->slot < BITS_PER_LONG)
		__set_bit(td->slot, &td->fingers);
	if (td->slot == 0)
		td->slot0_down = true;
	td->touched = true;
}

/* End of one touch report: all contacts and positions are up to date. */
static void aurvy_touch_report(struct aurvy_touch_dev *td)
{
	bool touched = td->touched, lifted = td->lifted, big = true;
	u64 since_prev_ms = td->since_prev_ms;
	int dx = 0, dy = 0;

	td->touched = false;
	td->lifted = false;
	/* A rapid tap counts once, not for as long as the finger then rests. */
	td->since_prev_ms = 0;
	if (td->slot0_down) {
		td->down_x = td->x;
		td->down_y = td->y;
		td->slot0_down = false;
	}

	if ((!touched && !lifted) || !READ_ONCE(enabled) ||
	    atomic_read(&is_suspended))
		return;

	/* Without slots there is no gesture data; boost both clusters. */
	if (READ_ONCE(smart_big_cluster) && td->handle.dev->mt) {
		if (test_bit(0, &td->fingers)) {
			dx = abs(td->x - td->down_x);
			dy = abs(td->y - td->down_y);
		}
		/* A bare finger-up never needs the big cluster. */
		big = touched &&
		      aurvy_touch_wants_big_cluster(dx, dy,
						    hweight_long(td->fingers),
						    since_prev_ms,
						    READ_ONCE(big_move_px),
						    READ_ONCE(big_rapid_ms));
	}

	aurvy_queue_boost(big);
}

/* Contacts are tracked even while boosting is off, so the count stays right. */
static void aurvy_input_event(struct input_handle *handle, unsigned int type,
			      unsigned int code, int value)
{
	struct aurvy_touch_dev *td =
		container_of(handle, struct aurvy_touch_dev, handle);

	if (type == EV_SYN && code == SYN_REPORT) {
		aurvy_touch_report(td);
	} else if (type == EV_KEY && code == BTN_TOUCH && value == 1) {
		td->touched = true;
	} else if (type == EV_ABS) {
		switch (code) {
		case ABS_MT_SLOT:
			td->slot = value;
			break;
		case ABS_MT_TRACKING_ID:
			aurvy_track_contact(td, value >= 0);
			break;
		case ABS_MT_POSITION_X:
			if (td->slot == 0)
				td->x = value;
			td->touched = true;
			break;
		case ABS_MT_POSITION_Y:
			if (td->slot == 0)
				td->y = value;
			td->touched = true;
			break;
		}
	}
}

static int aurvy_input_connect(struct input_handler *handler,
			       struct input_dev *dev,
			       const struct input_device_id *id)
{
	struct aurvy_touch_dev *td;
	struct input_handle *handle;
	int err;

	td = kzalloc(sizeof(*td), GFP_KERNEL);
	if (!td)
		return -ENOMEM;

	/* The input core only reports changes, so start from its current state. */
	if (dev->mt) {
		td->slot = input_abs_get_val(dev, ABS_MT_SLOT);
		td->x = input_mt_get_value(&dev->mt->slots[0], ABS_MT_POSITION_X);
		td->y = input_mt_get_value(&dev->mt->slots[0], ABS_MT_POSITION_Y);
	}

	handle = &td->handle;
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
	kfree(td);
	return err;
}

static void aurvy_input_disconnect(struct input_handle *handle)
{
	input_close_device(handle);
	input_unregister_handle(handle);
	kfree(container_of(handle, struct aurvy_touch_dev, handle));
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
