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
#include <linux/device.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kernfs.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>

enum aurvy_charge_method {
	AURVY_CHG_UNSUPPORTED = 0,
	AURVY_CHG_PLATFORM_BYPASS,
	AURVY_CHG_THRESHOLD,
	AURVY_CHG_CONTROL_LIMIT,
	AURVY_CHG_INPUT_CURRENT,
};

static DEFINE_MUTEX(charge_lock);
static struct delayed_work charge_eval_work;
static struct kobject *charge_kobj;
static bool charge_wq_ready;

static bool enabled;
static bool bypass;

static int aurvy_charge_bool_set(const char *val, const struct kernel_param *kp)
{
	int ret = param_set_bool(val, kp);

	if (!ret && READ_ONCE(charge_wq_ready))
		mod_delayed_work(system_power_efficient_wq, &charge_eval_work, 0);
	return ret;
}

static const struct kernel_param_ops aurvy_charge_bool_ops = {
	.set = aurvy_charge_bool_set,
	.get = param_get_bool,
};

static int aurvy_charge_int_set(const char *val, const struct kernel_param *kp)
{
	int ret = param_set_int(val, kp);

	if (!ret && READ_ONCE(charge_wq_ready))
		mod_delayed_work(system_power_efficient_wq, &charge_eval_work, 0);
	return ret;
}

static const struct kernel_param_ops aurvy_charge_int_ops = {
	.set = aurvy_charge_int_set,
	.get = param_get_int,
};

module_param_cb(enabled, &aurvy_charge_bool_ops, &enabled, 0644);
MODULE_PARM_DESC(enabled, "Enable AURVY charge limit & hysteresis control (0=stock)");

module_param_cb(bypass, &aurvy_charge_bool_ops, &bypass, 0644);
MODULE_PARM_DESC(bypass, "Gaming bypass / battery-idle mode while plugged in (0=off)");

static int charge_current_ua;
module_param_cb(charge_current_ua, &aurvy_charge_int_ops, &charge_current_ua, 0644);
MODULE_PARM_DESC(charge_current_ua, "Opt-in cool/slow charge current cap in uA (0=stock fast charge, >=500000, <=hw max)");

static int bypass_min_pct = 15;
module_param(bypass_min_pct, int, 0644);
MODULE_PARM_DESC(bypass_min_pct, "Minimum battery % safety floor during bypass (10..50)");

static int stop_pct = 100;
module_param(stop_pct, int, 0644);
MODULE_PARM_DESC(stop_pct, "Charge cutoff percentage (50..100)");

static int resume_pct = 95;
module_param(resume_pct, int, 0644);
MODULE_PARM_DESC(resume_pct, "Charge resume hysteresis percentage (< stop_pct)");

static int max_temp_decideg = 450;
module_param(max_temp_decideg, int, 0644);
MODULE_PARM_DESC(max_temp_decideg, "Thermal charging pause threshold (tenths of C, e.g. 450=45.0C)");

static unsigned int enforce_interval_ms = 5000;
module_param(enforce_interval_ms, uint, 0644);
MODULE_PARM_DESC(enforce_interval_ms, "Periodic limit re-check interval in ms while actively limiting");

static bool state_limited;
static bool apply_failed;
static unsigned long enforce_count;
static enum aurvy_charge_method active_method = AURVY_CHG_UNSUPPORTED;
static char control_supply_name[32] = "none";
static char platform_attr_name[32] = "none";
static int saved_input_curr_ua = -1;
static bool curr_cap_supported;
static bool curr_cap_applied;
static char curr_supply_name[32] = "none";
static int saved_chg_curr_max_ua = -1;
static int applied_curr_ua;
static unsigned long curr_enforce_count;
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

static const char *const platform_charger_attrs[] = {
	"bypass_charger",
	"tran_aichg_disable_charger",
	NULL,
};

static const char *aurvy_method_str(enum aurvy_charge_method m)
{
	switch (m) {
	case AURVY_CHG_PLATFORM_BYPASS:
		return platform_attr_name;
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

static bool aurvy_probe_platform_bypass(char *attr_out, size_t attr_sz)
{
	struct device *dev;
	int i;

	dev = bus_find_device_by_name(&platform_bus_type, NULL, "charger");
	if (!dev)
		return false;

	if (!dev->kobj.sd || !dev->kobj.ktype || !dev->kobj.ktype->sysfs_ops ||
	    !dev->kobj.ktype->sysfs_ops->store) {
		put_device(dev);
		return false;
	}

	for (i = 0; platform_charger_attrs[i]; i++) {
		struct kernfs_node *kn =
			kernfs_find_and_get(dev->kobj.sd, platform_charger_attrs[i]);

		if (!kn)
			continue;
		if (kernfs_type(kn) == KERNFS_FILE && (kn->mode & 0222) &&
		    kn->priv) {
			strscpy(attr_out, platform_charger_attrs[i], attr_sz);
			kernfs_put(kn);
			put_device(dev);
			return true;
		}
		kernfs_put(kn);
	}

	put_device(dev);
	return false;
}

static int aurvy_write_platform_bypass(const char *attr_name, bool enable_limit)
{
	struct device *dev;
	struct kernfs_node *kn;
	const struct sysfs_ops *ops;
	const char *val = enable_limit ? "1\n" : "0\n";
	ssize_t ret = -ENODEV;

	if (!attr_name || !attr_name[0] || !strcmp(attr_name, "none"))
		return -ENODEV;

	dev = bus_find_device_by_name(&platform_bus_type, NULL, "charger");
	if (!dev)
		return -ENODEV;

	if (!dev->kobj.sd || !dev->kobj.ktype || !dev->kobj.ktype->sysfs_ops ||
	    !dev->kobj.ktype->sysfs_ops->store) {
		put_device(dev);
		return -ENODEV;
	}

	ops = dev->kobj.ktype->sysfs_ops;
	kn = kernfs_find_and_get(dev->kobj.sd, attr_name);
	if (kn) {
		if (kernfs_type(kn) == KERNFS_FILE && (kn->mode & 0222) &&
		    kn->priv)
			ret = ops->store(&dev->kobj, kn->priv, val, 2);
		kernfs_put(kn);
	}

	put_device(dev);
	return ret < 0 ? (int)ret : 0;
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

static struct power_supply *aurvy_probe_curr_psy(int *cur_val_out)
{
	int i;

	for (i = 0; charger_supply_candidates[i]; i++) {
		union power_supply_propval val;
		struct power_supply *psy =
			power_supply_get_by_name(charger_supply_candidates[i]);

		if (!psy)
			continue;

		if (power_supply_property_is_writeable(psy,
				POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX) > 0 &&
		    !power_supply_get_property(psy,
				POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX,
				&val) &&
		    val.intval >= 0) {
			if (cur_val_out)
				*cur_val_out = val.intval;
			return psy;
		}
		power_supply_put(psy);
	}
	return NULL;
}

static int aurvy_apply_limit_locked(struct power_supply *ctrl_psy,
				    enum aurvy_charge_method method,
				    bool want_limit)
{
	union power_supply_propval val;
	int orig_ua, ret;

	if (method == AURVY_CHG_PLATFORM_BYPASS)
		return aurvy_write_platform_bypass(platform_attr_name, want_limit);

	if (!ctrl_psy)
		return -ENODEV;

	switch (method) {
	case AURVY_CHG_THRESHOLD:
		val.intval = want_limit
			? clamp(READ_ONCE(stop_pct), AURVY_CHARGE_STOP_MIN_PCT,
				AURVY_CHARGE_STOP_MAX_PCT)
			: 100;
		ret = power_supply_set_property(ctrl_psy,
			POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD, &val);
		if (ret)
			return ret;
		if (power_supply_property_is_writeable(ctrl_psy,
				POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD) > 0) {
			val.intval = clamp(READ_ONCE(resume_pct), 10,
					   clamp(READ_ONCE(stop_pct),
						 AURVY_CHARGE_STOP_MIN_PCT,
						 AURVY_CHARGE_STOP_MAX_PCT) - 1);
			power_supply_set_property(ctrl_psy,
				POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD, &val);
		}
		return 0;

	case AURVY_CHG_CONTROL_LIMIT:
		if (want_limit) {
			ret = power_supply_get_property(ctrl_psy,
				POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT_MAX, &val);
			if (ret || val.intval <= 0)
				return ret ?: -EINVAL;
		} else {
			val.intval = 0;
		}
		return power_supply_set_property(ctrl_psy,
			POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT, &val);

	case AURVY_CHG_INPUT_CURRENT:
		if (want_limit) {
			orig_ua = saved_input_curr_ua;
			if (orig_ua < 0) {
				/* Never pause charging without a value to resume it with. */
				ret = power_supply_get_property(ctrl_psy,
					POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT, &val);
				if (ret || val.intval <= 0)
					return ret ?: -EINVAL;
				orig_ua = val.intval;
			}
			val.intval = 0;
			ret = power_supply_set_property(ctrl_psy,
				POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT, &val);
			if (!ret)
				saved_input_curr_ua = orig_ua;
			return ret;
		}
		if (saved_input_curr_ua > 0) {
			val.intval = saved_input_curr_ua;
			ret = power_supply_set_property(ctrl_psy,
				POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT, &val);
			if (ret)
				return ret;
			saved_input_curr_ua = -1;
		}
		return 0;

	default:
		return -EOPNOTSUPP;
	}
}

static void aurvy_charge_eval_work_fn(struct work_struct *work)
{
	struct power_supply *bat_psy, *ctrl_psy, *curr_psy;
	union power_supply_propval val;
	enum aurvy_charge_method method;
	int cur_chg_ua = 0;
	bool want_limit, recheck;
	int ret = 0;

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

	ctrl_psy = NULL;
	if (aurvy_probe_platform_bypass(platform_attr_name,
					sizeof(platform_attr_name))) {
		method = AURVY_CHG_PLATFORM_BYPASS;
		active_method = method;
		strscpy(control_supply_name, "platform:charger",
			sizeof(control_supply_name));
	} else {
		strscpy(platform_attr_name, "none", sizeof(platform_attr_name));
		ctrl_psy = aurvy_probe_control_psy(&method);
		active_method = method;
		if (ctrl_psy && ctrl_psy->desc && ctrl_psy->desc->name)
			strscpy(control_supply_name, ctrl_psy->desc->name,
				sizeof(control_supply_name));
		else
			strscpy(control_supply_name, "none",
				sizeof(control_supply_name));
	}

	if (cached_capacity >= 0) {
		want_limit = aurvy_charge_eval_state_v2(READ_ONCE(enabled),
							READ_ONCE(bypass),
							READ_ONCE(bypass_min_pct),
							cached_capacity,
							cached_temp_decideg,
							READ_ONCE(stop_pct),
							READ_ONCE(resume_pct),
							READ_ONCE(max_temp_decideg),
							state_limited);

		if (want_limit != state_limited) {
			if (method != AURVY_CHG_UNSUPPORTED) {
				ret = aurvy_apply_limit_locked(ctrl_psy, method,
							       want_limit);
				if (!ret) {
					state_limited = want_limit;
					pr_info("aurvy_charge_ctrl: %s charging via %s (%s, bypass=%d, cap=%d%%, temp=%d.%dC)\n",
						want_limit ? "limiting" : "resuming",
						aurvy_method_str(method),
						control_supply_name,
						READ_ONCE(bypass),
						cached_capacity,
						cached_temp_decideg / 10,
						abs(cached_temp_decideg % 10));
				} else if (!apply_failed) {
					pr_warn("aurvy_charge_ctrl: %s charging via %s failed: %d, will retry\n",
						want_limit ? "limiting" : "resuming",
						aurvy_method_str(method), ret);
				}
			} else if (want_limit) {
				pr_info_once("aurvy_charge_ctrl: vendor power_supply exposes no writable standard charge control; telemetry-only mode\n");
			}
		} else if (want_limit && state_limited &&
			   method == AURVY_CHG_INPUT_CURRENT && ctrl_psy) {
			/*
			 * Vendor charger daemons (e.g. mtk_charger_framework)
			 * may periodically rewrite input_current_limit while
			 * plugged in. Re-enforce 0 uA if it drifted back up.
			 */
			if (!power_supply_get_property(ctrl_psy,
					POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
					&val) && val.intval > 0) {
				if (saved_input_curr_ua < 0)
					saved_input_curr_ua = val.intval;
				val.intval = 0;
				if (!power_supply_set_property(ctrl_psy,
						POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
						&val))
					enforce_count++;
			}
		}
		apply_failed = ret != 0;

		/*
		 * Opt-in overnight cool/slow charge current cap. Strictly
		 * clamped to [500 mA, hardware stock max] so it can never
		 * force current above manufacturer safety limits.
		 *
		 * Unsupported on the stock Transsion charger (the one with the
		 * platform bypass attribute): it accepts this write but drops
		 * the value, so the cap would be reported without existing.
		 */
		curr_psy = method == AURVY_CHG_PLATFORM_BYPASS ?
			   NULL : aurvy_probe_curr_psy(&cur_chg_ua);
		curr_cap_supported = (curr_psy != NULL);
		if (curr_psy && curr_psy->desc && curr_psy->desc->name)
			strscpy(curr_supply_name, curr_psy->desc->name,
				sizeof(curr_supply_name));
		else
			strscpy(curr_supply_name, "none",
				sizeof(curr_supply_name));

		if (curr_psy) {
			int req_ua = READ_ONCE(charge_current_ua);

			if (cached_status == POWER_SUPPLY_STATUS_DISCHARGING) {
				if (curr_cap_applied && saved_chg_curr_max_ua > 0) {
					val.intval = saved_chg_curr_max_ua;
					power_supply_set_property(curr_psy,
						POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX,
						&val);
				}
				curr_cap_applied = false;
				applied_curr_ua = 0;
				saved_chg_curr_max_ua = -1;
			} else if (req_ua <= 0) {
				if (curr_cap_applied && saved_chg_curr_max_ua > 0) {
					val.intval = saved_chg_curr_max_ua;
					power_supply_set_property(curr_psy,
						POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX,
						&val);
					pr_info("aurvy_charge_ctrl: restored stock charge current (%d uA) on %s\n",
						saved_chg_curr_max_ua,
						curr_supply_name);
				}
				curr_cap_applied = false;
				applied_curr_ua = 0;
				if (cur_chg_ua > 0)
					saved_chg_curr_max_ua = cur_chg_ua;
			} else if (!state_limited) {
				int hw_cap;
				int target_ua;

				if (!curr_cap_applied && cur_chg_ua > 0)
					saved_chg_curr_max_ua = cur_chg_ua;
				else if (curr_cap_applied &&
					 cur_chg_ua > applied_curr_ua &&
					 cur_chg_ua > saved_chg_curr_max_ua)
					saved_chg_curr_max_ua = cur_chg_ua;

				hw_cap = saved_chg_curr_max_ua > 0 ?
					 saved_chg_curr_max_ua : cur_chg_ua;
				target_ua = aurvy_clamp_charge_current_ua(req_ua,
									  hw_cap);

				if (aurvy_charge_current_needs_write(cur_chg_ua, target_ua,
								     applied_curr_ua)) {
					val.intval = target_ua;
					if (!power_supply_set_property(curr_psy,
							POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX,
							&val)) {
						if (!curr_cap_applied ||
						    applied_curr_ua != target_ua) {
							pr_info("aurvy_charge_ctrl: cool-charge cap %d uA (hw_max=%d uA) on %s\n",
								target_ua, hw_cap,
								curr_supply_name);
						} else {
							curr_enforce_count++;
						}
						curr_cap_applied = true;
						applied_curr_ua = target_ua;
					}
				} else if (target_ua > 0 &&
					   cur_chg_ua == target_ua) {
					curr_cap_applied = true;
					applied_curr_ua = target_ua;
				}
			}
			power_supply_put(curr_psy);
		} else {
			curr_cap_applied = false;
			applied_curr_ua = 0;
			saved_chg_curr_max_ua = -1;
		}

		/*
		 * Schedule periodic re-enforcement only while actively
		 * limiting on a plugged-in charger so unplugged deep sleep
		 * incurs zero wakeups. A failed resume is always retried: it
		 * leaves charging off, which can itself read as discharging.
		 */
		recheck = apply_failed || curr_cap_applied ||
			  (state_limited && method == AURVY_CHG_INPUT_CURRENT);
		if (cached_status == POWER_SUPPLY_STATUS_DISCHARGING)
			recheck = apply_failed && !want_limit;
		if (recheck && READ_ONCE(charge_wq_ready)) {
			unsigned int iv = clamp(READ_ONCE(enforce_interval_ms),
						1000U, 60000U);
			mod_delayed_work(system_power_efficient_wq,
					 &charge_eval_work,
					 msecs_to_jiffies(iv));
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
		       "bypass=%d\n"
		       "bypass_min_pct=%d\n"
		       "control_supported=%d\n"
		       "control_method=%s\n"
		       "control_supply=%s\n"
		       "state_limited=%d\n"
		       "enforce_count=%lu\n"
		       "charge_current_ua=%d\n"
		       "charge_current_supported=%d\n"
		       "charge_current_supply=%s\n"
		       "charge_current_active=%d\n"
		       "charge_current_applied_ua=%d\n"
		       "charge_current_hw_max_ua=%d\n"
		       "charge_current_enforce_count=%lu\n"
		       "stop_pct=%d\n"
		       "resume_pct=%d\n"
		       "max_temp_decideg=%d\n"
		       "battery_capacity=%d\n"
		       "battery_temp_decideg=%d\n"
		       "battery_status=%s\n"
		       "battery_voltage_uv=%d\n"
		       "battery_current_ua=%d\n",
		       READ_ONCE(enabled),
		       READ_ONCE(bypass),
		       READ_ONCE(bypass_min_pct),
		       active_method != AURVY_CHG_UNSUPPORTED,
		       aurvy_method_str(active_method),
		       control_supply_name,
		       state_limited,
		       enforce_count,
		       READ_ONCE(charge_current_ua),
		       curr_cap_supported,
		       curr_supply_name,
		       curr_cap_applied,
		       applied_curr_ua,
		       saved_chg_curr_max_ua > 0 ? saved_chg_curr_max_ua : 0,
		       curr_enforce_count,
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

	WRITE_ONCE(charge_wq_ready, true);
	schedule_delayed_work(&charge_eval_work, msecs_to_jiffies(3000));
	pr_info("aurvy_charge_ctrl: initialized (enabled=%d, bypass=%d, stop=%d%%, resume=%d%%, max_temp=%d.%dC)\n",
		enabled, bypass, stop_pct, resume_pct,
		max_temp_decideg / 10, abs(max_temp_decideg % 10));
	return 0;
}
late_initcall(aurvy_charge_ctrl_init);

MODULE_LICENSE("GPL v2");
