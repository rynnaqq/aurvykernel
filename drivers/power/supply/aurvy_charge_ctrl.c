// SPDX-License-Identifier: GPL-2.0
/*
 * AURVY Charging Control (drivers/power/supply/aurvy_charge_ctrl.c)
 *
 * Hardware-honest, KMI-safe charging monitor and configurable charge-cutoff /
 * hysteresis controller layered on top of standard Linux power_supply APIs.
 *
 * Safety & honesty guarantees:
 *  - Opt-in (enabled=0 by default) so stock manufacturer charging behavior is
 *    preserved unless explicitly configured by the user.
 *  - Never forces unsupported voltages or current limits above hardware caps.
 *  - Probes whether the active OEM/vendor power_supply driver actually exposes
 *    a writable standard control property (CHARGE_CONTROL_END_THRESHOLD,
 *    CHARGE_CONTROL_LIMIT, or INPUT_CURRENT_LIMIT). If none is exposed by the
 *    vendor driver, it transparently reports control_supported=0 instead of
 *    faking control, while still exposing accurate real-time telemetry.
 */

#include <linux/aurvy.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/power_supply.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>

enum aurvy_charge_method {
	AURVY_CHG_UNSUPPORTED = 0,
	AURVY_CHG_THRESHOLD,
	AURVY_CHG_CONTROL_LIMIT,
	AURVY_CHG_INPUT_CURRENT,
};

static bool enabled;
module_param(enabled, bool, 0644);
MODULE_PARM_DESC(enabled, "Enable AURVY charge limit & hysteresis control (0=stock)");

static int stop_pct = 100;
module_param(stop_pct, int, 0644);
MODULE_PARM_DESC(stop_pct, "Charge cutoff percentage (50..100)");

static int resume_pct = 95;
module_param(resume_pct, int, 0644);
MODULE_PARM_DESC(resume_pct, "Charge resume hysteresis percentage (< stop_pct)");

static int max_temp_decideg = 450;
module_param(max_temp_decideg, int, 0644);
MODULE_PARM_DESC(max_temp_decideg, "Thermal charging pause threshold (tenths of C, e.g. 450=45.0C)");

static DEFINE_MUTEX(charge_lock);
static struct delayed_work charge_eval_work;
static struct kobject *charge_kobj;

static bool state_limited;
static enum aurvy_charge_method active_method = AURVY_CHG_UNSUPPORTED;
static char control_supply_name[32] = "none";
static int saved_input_curr_ua = -1;
static int cached_capacity = -1;
static int cached_temp_decideg;
static int cached_status = POWER_SUPPLY_STATUS_UNKNOWN;
static int cached_voltage_uv;
static int cached_current_ua;

static const char *const battery_supply_candidates[] = {
	"battery",
	"BAT0",
	"mtk-battery",
	NULL,
};

static const char *const charger_supply_candidates[] = {
	"mtk-master-charger",
	"battery",
	"charger",
	"usb",
	"ac",
	NULL,
};

static const char *aurvy_method_str(enum aurvy_charge_method m)
{
	switch (m) {
	case AURVY_CHG_THRESHOLD:
		return "charge_control_threshold";
	case AURVY_CHG_CONTROL_LIMIT:
		return "charge_control_limit";
	case AURVY_CHG_INPUT_CURRENT:
		return "input_current_limit";
	default:
		return "unsupported";
	}
}

static const char *aurvy_status_str(int status)
{
	switch (status) {
	case POWER_SUPPLY_STATUS_CHARGING:
		return "Charging";
	case POWER_SUPPLY_STATUS_DISCHARGING:
		return "Discharging";
	case POWER_SUPPLY_STATUS_NOT_CHARGING:
		return "Not charging";
	case POWER_SUPPLY_STATUS_FULL:
		return "Full";
	default:
		return "Unknown";
	}
}

static struct power_supply *aurvy_find_battery_psy(void)
{
	int i;

	for (i = 0; battery_supply_candidates[i]; i++) {
		struct power_supply *psy =
			power_supply_get_by_name(battery_supply_candidates[i]);
		if (psy)
			return psy;
	}
	return NULL;
}

static struct power_supply *aurvy_probe_control_psy(enum aurvy_charge_method *out_method)
{
	int i;

	*out_method = AURVY_CHG_UNSUPPORTED;

	for (i = 0; charger_supply_candidates[i]; i++) {
		struct power_supply *psy =
			power_supply_get_by_name(charger_supply_candidates[i]);
		if (!psy)
			continue;

		if (power_supply_property_is_writeable(psy,
				POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD) > 0) {
			*out_method = AURVY_CHG_THRESHOLD;
			return psy;
		}
		if (power_supply_property_is_writeable(psy,
				POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT) > 0) {
			*out_method = AURVY_CHG_CONTROL_LIMIT;
			return psy;
		}
		if (power_supply_property_is_writeable(psy,
				POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT) > 0) {
			*out_method = AURVY_CHG_INPUT_CURRENT;
			return psy;
		}
		power_supply_put(psy);
	}
	return NULL;
}

static void aurvy_apply_limit_locked(struct power_supply *ctrl_psy,
				     enum aurvy_charge_method method,
				     bool want_limit)
{
	union power_supply_propval val;
	int ret;

	if (!ctrl_psy || method == AURVY_CHG_UNSUPPORTED)
		return;

	switch (method) {
	case AURVY_CHG_THRESHOLD:
		val.intval = want_limit
			? clamp(READ_ONCE(stop_pct), AURVY_CHARGE_STOP_MIN_PCT,
				AURVY_CHARGE_STOP_MAX_PCT)
			: 100;
		power_supply_set_property(ctrl_psy,
			POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD, &val);
		if (power_supply_property_is_writeable(ctrl_psy,
				POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD) > 0) {
			val.intval = clamp(READ_ONCE(resume_pct), 10,
					   clamp(READ_ONCE(stop_pct),
						 AURVY_CHARGE_STOP_MIN_PCT,
						 AURVY_CHARGE_STOP_MAX_PCT) - 1);
			power_supply_set_property(ctrl_psy,
				POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD, &val);
		}
		break;

	case AURVY_CHG_CONTROL_LIMIT:
		if (want_limit) {
			ret = power_supply_get_property(ctrl_psy,
				POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT_MAX, &val);
			if (ret || val.intval <= 0)
				return;
		} else {
			val.intval = 0;
		}
		power_supply_set_property(ctrl_psy,
			POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT, &val);
		break;

	case AURVY_CHG_INPUT_CURRENT:
		if (want_limit) {
			if (saved_input_curr_ua < 0) {
				ret = power_supply_get_property(ctrl_psy,
					POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT, &val);
				if (!ret && val.intval > 0)
					saved_input_curr_ua = val.intval;
			}
			val.intval = 0;
			power_supply_set_property(ctrl_psy,
				POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT, &val);
		} else if (saved_input_curr_ua > 0) {
			val.intval = saved_input_curr_ua;
			power_supply_set_property(ctrl_psy,
				POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT, &val);
			saved_input_curr_ua = -1;
		}
		break;

	default:
		break;
	}
}

static void aurvy_charge_eval_work_fn(struct work_struct *work)
{
	struct power_supply *bat_psy, *ctrl_psy;
	union power_supply_propval val;
	enum aurvy_charge_method method;
	bool want_limit;

	mutex_lock(&charge_lock);

	bat_psy = aurvy_find_battery_psy();
	if (bat_psy) {
		if (!power_supply_get_property(bat_psy,
				POWER_SUPPLY_PROP_CAPACITY, &val))
			cached_capacity = val.intval;
		if (!power_supply_get_property(bat_psy,
				POWER_SUPPLY_PROP_TEMP, &val))
			cached_temp_decideg = val.intval;
		if (!power_supply_get_property(bat_psy,
				POWER_SUPPLY_PROP_STATUS, &val))
			cached_status = val.intval;
		if (!power_supply_get_property(bat_psy,
				POWER_SUPPLY_PROP_VOLTAGE_NOW, &val))
			cached_voltage_uv = val.intval;
		if (!power_supply_get_property(bat_psy,
				POWER_SUPPLY_PROP_CURRENT_NOW, &val))
			cached_current_ua = val.intval;
		power_supply_put(bat_psy);
	}

	ctrl_psy = aurvy_probe_control_psy(&method);
	active_method = method;
	if (ctrl_psy && ctrl_psy->desc && ctrl_psy->desc->name)
		strscpy(control_supply_name, ctrl_psy->desc->name,
			sizeof(control_supply_name));
	else
		strscpy(control_supply_name, "none",
			sizeof(control_supply_name));

	if (cached_capacity >= 0) {
		want_limit = aurvy_charge_eval_state(READ_ONCE(enabled),
						     cached_capacity,
						     cached_temp_decideg,
						     READ_ONCE(stop_pct),
						     READ_ONCE(resume_pct),
						     READ_ONCE(max_temp_decideg),
						     state_limited);

		if (want_limit != state_limited) {
			if (method != AURVY_CHG_UNSUPPORTED) {
				aurvy_apply_limit_locked(ctrl_psy, method,
							 want_limit);
				state_limited = want_limit;
				pr_info("aurvy_charge_ctrl: %s charging via %s (%s, cap=%d%%, temp=%d.%dC)\n",
					want_limit ? "limiting" : "resuming",
					aurvy_method_str(method),
					control_supply_name,
					cached_capacity,
					cached_temp_decideg / 10,
					abs(cached_temp_decideg % 10));
			} else if (want_limit) {
				pr_info_once("aurvy_charge_ctrl: vendor power_supply exposes no writable standard charge control; telemetry-only mode\n");
			}
		}
	}

	if (ctrl_psy)
		power_supply_put(ctrl_psy);

	mutex_unlock(&charge_lock);
}

static int aurvy_psy_notifier_cb(struct notifier_block *nb,
				 unsigned long event, void *data)
{
	if (event == PSY_EVENT_PROP_CHANGED)
		mod_delayed_work(system_power_efficient_wq, &charge_eval_work,
				 msecs_to_jiffies(250));
	return NOTIFY_OK;
}

static struct notifier_block aurvy_psy_nb = {
	.notifier_call = aurvy_psy_notifier_cb,
};

static ssize_t status_show(struct kobject *kobj, struct kobj_attribute *attr,
			   char *buf)
{
	ssize_t n;

	aurvy_charge_eval_work_fn(NULL);
	mutex_lock(&charge_lock);
	n = sysfs_emit(buf,
		       "enabled=%d\n"
		       "control_supported=%d\n"
		       "control_method=%s\n"
		       "control_supply=%s\n"
		       "state_limited=%d\n"
		       "stop_pct=%d\n"
		       "resume_pct=%d\n"
		       "max_temp_decideg=%d\n"
		       "battery_capacity=%d\n"
		       "battery_temp_decideg=%d\n"
		       "battery_status=%s\n"
		       "battery_voltage_uv=%d\n"
		       "battery_current_ua=%d\n",
		       READ_ONCE(enabled),
		       active_method != AURVY_CHG_UNSUPPORTED,
		       aurvy_method_str(active_method),
		       control_supply_name,
		       state_limited,
		       READ_ONCE(stop_pct),
		       READ_ONCE(resume_pct),
		       READ_ONCE(max_temp_decideg),
		       cached_capacity,
		       cached_temp_decideg,
		       aurvy_status_str(cached_status),
		       cached_voltage_uv,
		       cached_current_ua);
	mutex_unlock(&charge_lock);
	return n;
}

static struct kobj_attribute aurvy_charge_attr_status = __ATTR_RO(status);

static struct attribute *aurvy_charge_attrs[] = {
	&aurvy_charge_attr_status.attr,
	NULL,
};

static const struct attribute_group aurvy_charge_attr_group = {
	.attrs = aurvy_charge_attrs,
};

static int __init aurvy_charge_ctrl_init(void)
{
	int ret;

	INIT_DELAYED_WORK(&charge_eval_work, aurvy_charge_eval_work_fn);

	charge_kobj = kobject_create_and_add("aurvy_charge", kernel_kobj);
	if (charge_kobj) {
		if (sysfs_create_group(charge_kobj, &aurvy_charge_attr_group)) {
			kobject_put(charge_kobj);
			charge_kobj = NULL;
		}
	}

	ret = power_supply_reg_notifier(&aurvy_psy_nb);
	if (ret) {
		pr_warn("aurvy_charge_ctrl: power_supply_reg_notifier failed: %d\n",
			ret);
		return ret;
	}

	schedule_delayed_work(&charge_eval_work, msecs_to_jiffies(3000));
	pr_info("aurvy_charge_ctrl: initialized (enabled=%d, stop=%d%%, resume=%d%%, max_temp=%d.%dC)\n",
		enabled, stop_pct, resume_pct,
		max_temp_decideg / 10, abs(max_temp_decideg % 10));
	return 0;
}
late_initcall(aurvy_charge_ctrl_init);

MODULE_LICENSE("GPL v2");
