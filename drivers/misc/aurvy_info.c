// SPDX-License-Identifier: GPL-2.0
/*
 * AURVY Kernel Identity & Transparent Feature Telemetry (/sys/kernel/aurvy/)
 *
 * Exposes legitimate, read-only AURVY branding, real UTS_RELEASE kernel
 * release metadata, and dynamically computed compiled-in feature flags.
 * Never spoofs Linux version, Verified Boot, or hardware sensor data.
 */

#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/power_supply.h>
#include <linux/suspend.h>
#include <linux/sysfs.h>
#include <linux/utsname.h>
#include <linux/aurvy.h>

static struct kobject *aurvy_kobj;

static DEFINE_MUTEX(sleep_report_lock);
static bool sleep_pending;
static u64 sleep_start_ns;
static bool sleep_start_valid;
static bool sleep_start_has_uah;
static bool sleep_start_charging;
static int sleep_start_pct;
static int sleep_start_uah;

static unsigned long sleep_cycles;
static u64 last_sleep_duration_sec;
static int last_sleep_start_pct = -1;
static int last_sleep_end_pct = -1;
static int last_sleep_delta_pct;
static int last_sleep_delta_uah;
static unsigned int last_sleep_drain_x100;
static bool last_sleep_charging;
static u64 total_sleep_sec;
static u64 unplugged_sleep_sec;
static int unplugged_delta_pct;

static const char *const aurvy_bat_names[] = {
	"battery",
	"BAT0",
	"mtk-battery",
	NULL,
};

static bool aurvy_read_bat_snapshot(int *cap_out, int *uah_out,
				    bool *has_uah_out, bool *charging_out)
{
	int i;

	*cap_out = -1;
	*uah_out = 0;
	*has_uah_out = false;
	*charging_out = false;

	for (i = 0; aurvy_bat_names[i]; i++) {
		union power_supply_propval val;
		struct power_supply *psy =
			power_supply_get_by_name(aurvy_bat_names[i]);
		bool ok = false;

		if (!psy)
			continue;

		if (!power_supply_get_property(psy, POWER_SUPPLY_PROP_CAPACITY,
					       &val)) {
			*cap_out = val.intval;
			ok = true;
		}
		if (!power_supply_get_property(psy,
					       POWER_SUPPLY_PROP_CHARGE_COUNTER,
					       &val)) {
			*uah_out = val.intval;
			*has_uah_out = true;
		}
		if (!power_supply_get_property(psy, POWER_SUPPLY_PROP_STATUS,
					       &val)) {
			*charging_out =
				(val.intval == POWER_SUPPLY_STATUS_CHARGING ||
				 val.intval == POWER_SUPPLY_STATUS_FULL);
		}
		power_supply_put(psy);
		if (ok)
			return true;
	}

	return false;
}

static int aurvy_pm_notifier_cb(struct notifier_block *nb,
				unsigned long action, void *data)
{
	if (action == PM_SUSPEND_PREPARE) {
		mutex_lock(&sleep_report_lock);
		sleep_start_ns = ktime_get_boottime_ns();
		sleep_start_valid = aurvy_read_bat_snapshot(&sleep_start_pct,
							    &sleep_start_uah,
							    &sleep_start_has_uah,
							    &sleep_start_charging);
		sleep_pending = true;
		mutex_unlock(&sleep_report_lock);
	} else if (action == PM_POST_SUSPEND) {
		u64 now_ns, dur_sec;
		int end_pct = -1, end_uah = 0;
		bool end_valid, end_has_uah = false, end_charging = false;

		mutex_lock(&sleep_report_lock);
		if (!sleep_pending) {
			mutex_unlock(&sleep_report_lock);
			return NOTIFY_DONE;
		}
		sleep_pending = false;

		now_ns = ktime_get_boottime_ns();
		dur_sec = now_ns > sleep_start_ns ?
			  div_u64(now_ns - sleep_start_ns, NSEC_PER_SEC) : 0;

		if (dur_sec >= 1) {
			bool was_charging;
			int delta_pct = 0;
			int delta_uah = 0;

			end_valid = aurvy_read_bat_snapshot(&end_pct, &end_uah,
							    &end_has_uah,
							    &end_charging);
			was_charging = sleep_start_charging || end_charging;

			if (sleep_start_valid && end_valid)
				delta_pct = sleep_start_pct - end_pct;
			if (sleep_start_has_uah && end_has_uah)
				delta_uah = sleep_start_uah - end_uah;

			sleep_cycles++;
			last_sleep_duration_sec = dur_sec;
			last_sleep_start_pct = sleep_start_pct;
			last_sleep_end_pct = end_pct;
			last_sleep_delta_pct = delta_pct;
			last_sleep_delta_uah = delta_uah;
			last_sleep_charging = was_charging;
			last_sleep_drain_x100 = was_charging ? 0 :
				aurvy_calc_drain_rate_x100(delta_pct, dur_sec);
			total_sleep_sec += dur_sec;

			if (!was_charging && sleep_start_valid && end_valid) {
				unplugged_sleep_sec += dur_sec;
				if (delta_pct > 0)
					unplugged_delta_pct += delta_pct;
			}
		}
		mutex_unlock(&sleep_report_lock);
	}

	return NOTIFY_DONE;
}

static struct notifier_block aurvy_pm_nb = {
	.notifier_call = aurvy_pm_notifier_cb,
};

static ssize_t name_show(struct kobject *kobj, struct kobj_attribute *attr,
			 char *buf)
{
	return sysfs_emit(buf, "%s\n", AURVY_KERNEL_NAME);
}

static ssize_t release_show(struct kobject *kobj, struct kobj_attribute *attr,
			    char *buf)
{
	return sysfs_emit(buf, "%s\n", init_uts_ns.name.release);
}

static ssize_t variant_show(struct kobject *kobj, struct kobj_attribute *attr,
			    char *buf)
{
	const char *variant = "Vanilla";

	if (IS_ENABLED(CONFIG_KSU_SUSFS))
		variant = "BakaSU+SUSFS";
	else if (IS_ENABLED(CONFIG_KSU))
		variant = "BakaSU";

	return sysfs_emit(buf, "%s\n", variant);
}

static ssize_t profile_show(struct kobject *kobj, struct kobj_attribute *attr,
			    char *buf)
{
	const char *profile = IS_ENABLED(CONFIG_KUNIT) ? "dev" : "prod";

	return sysfs_emit(buf, "%s\n", profile);
}

static ssize_t kmi_generation_show(struct kobject *kobj,
				   struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%s\n", AURVY_KMI_GENERATION);
}

static ssize_t features_show(struct kobject *kobj, struct kobj_attribute *attr,
			     char *buf)
{
	int pelt_ms = IS_ENABLED(CONFIG_PELT_UTIL_HALFLIFE_8) ? 8 :
		      IS_ENABLED(CONFIG_PELT_UTIL_HALFLIFE_12) ? 12 :
		      IS_ENABLED(CONFIG_PELT_UTIL_HALFLIFE_16) ? 16 : 32;

	return sysfs_emit(buf,
			  "bore=%d pelt_ms=%d next_buddy=%d rcu_lazy=%d bbr3=%d "
			  "blk_wbt=%d wq_pe=%d touch_boost=%d charge_ctrl=%d "
			  "wl_blocker=%d sleep_report=1 vm_tuning=%d "
			  "damon_tune=%d net_tuning=%d futex_waitv=1 "
			  "o3=%d cortex_tune=%d arm64_ce=%d btrfs=%d "
			  "ksu=%d susfs=%d kunit=%d\n",
			  IS_ENABLED(CONFIG_SCHED_BORE),
			  pelt_ms,
			  IS_ENABLED(CONFIG_AURVY_SCHED_TUNING),
			  IS_ENABLED(CONFIG_RCU_LAZY),
			  IS_ENABLED(CONFIG_TCP_CONG_BBR3),
			  IS_ENABLED(CONFIG_BLK_WBT),
			  IS_ENABLED(CONFIG_WQ_POWER_EFFICIENT_DEFAULT),
			  IS_ENABLED(CONFIG_AURVY_TOUCH_BOOST),
			  IS_ENABLED(CONFIG_AURVY_CHARGE_CTRL),
			  IS_ENABLED(CONFIG_AURVY_WAKELOCK_BLOCKER),
			  IS_ENABLED(CONFIG_AURVY_VM_TUNING),
			  IS_ENABLED(CONFIG_AURVY_DAMON_TUNING),
			  IS_ENABLED(CONFIG_AURVY_NET_TUNING),
			  IS_ENABLED(CONFIG_CC_OPTIMIZE_FOR_PERFORMANCE_O3),
			  IS_ENABLED(CONFIG_AURVY_ARM64_CORTEX_TUNE),
			  IS_ENABLED(CONFIG_CRYPTO_CHACHA20_NEON),
			  IS_ENABLED(CONFIG_BTRFS_FS),
			  IS_ENABLED(CONFIG_KSU),
			  IS_ENABLED(CONFIG_KSU_SUSFS),
			  IS_ENABLED(CONFIG_KUNIT));
}

static ssize_t sleep_report_show(struct kobject *kobj,
				 struct kobj_attribute *attr, char *buf)
{
	unsigned int avg_x100;
	ssize_t n;

	mutex_lock(&sleep_report_lock);
	avg_x100 = aurvy_calc_drain_rate_x100(unplugged_delta_pct,
					      unplugged_sleep_sec);
	n = sysfs_emit(buf,
		       "cycles=%lu\n"
		       "last_duration_sec=%llu\n"
		       "last_start_pct=%d\n"
		       "last_end_pct=%d\n"
		       "last_delta_pct=%d\n"
		       "last_delta_uah=%d\n"
		       "last_drain_pct_per_hr=%u.%02u\n"
		       "last_charging=%d\n"
		       "total_sleep_sec=%llu\n"
		       "unplugged_sleep_sec=%llu\n"
		       "unplugged_delta_pct=%d\n"
		       "avg_unplugged_drain_pct_per_hr=%u.%02u\n",
		       sleep_cycles,
		       (unsigned long long)last_sleep_duration_sec,
		       last_sleep_start_pct,
		       last_sleep_end_pct,
		       last_sleep_delta_pct,
		       last_sleep_delta_uah,
		       last_sleep_drain_x100 / 100,
		       last_sleep_drain_x100 % 100,
		       last_sleep_charging,
		       (unsigned long long)total_sleep_sec,
		       (unsigned long long)unplugged_sleep_sec,
		       unplugged_delta_pct,
		       avg_x100 / 100,
		       avg_x100 % 100);
	mutex_unlock(&sleep_report_lock);
	return n;
}

#ifdef CONFIG_SCHED_CASS
static ssize_t cass_stats_show(struct kobject *kobj,
			       struct kobj_attribute *attr, char *buf)
{
	struct aurvy_cass_stats s;

	aurvy_cass_read_stats(&s);
	return sysfs_emit(buf,
			  "enabled=%u\n"
			  "cass_selected=%lu\n"
			  "rvh_fair_override=%lu\n"
			  "rvh_feec_override=%lu\n"
			  "fallback_eas=%lu\n",
			  READ_ONCE(sysctl_sched_cass),
			  s.selected, s.rvh_fair, s.rvh_feec, s.fallback);
}
static struct kobj_attribute aurvy_attr_cass_stats = __ATTR_RO(cass_stats);
#endif

static struct kobj_attribute aurvy_attr_name = __ATTR_RO(name);
static struct kobj_attribute aurvy_attr_release = __ATTR_RO(release);
static struct kobj_attribute aurvy_attr_variant = __ATTR_RO(variant);
static struct kobj_attribute aurvy_attr_profile = __ATTR_RO(profile);
static struct kobj_attribute aurvy_attr_kmi = __ATTR_RO(kmi_generation);
static struct kobj_attribute aurvy_attr_features = __ATTR_RO(features);
static struct kobj_attribute aurvy_attr_sleep_report = __ATTR_RO(sleep_report);

static struct attribute *aurvy_attrs[] = {
	&aurvy_attr_name.attr,
	&aurvy_attr_release.attr,
	&aurvy_attr_variant.attr,
	&aurvy_attr_profile.attr,
	&aurvy_attr_kmi.attr,
	&aurvy_attr_features.attr,
	&aurvy_attr_sleep_report.attr,
#ifdef CONFIG_SCHED_CASS
	&aurvy_attr_cass_stats.attr,
#endif
	NULL,
};

static const struct attribute_group aurvy_attr_group = {
	.attrs = aurvy_attrs,
};

static int __init aurvy_info_init(void)
{
	int ret;

	aurvy_kobj = kobject_create_and_add("aurvy", kernel_kobj);
	if (!aurvy_kobj)
		return -ENOMEM;

	ret = sysfs_create_group(aurvy_kobj, &aurvy_attr_group);
	if (ret) {
		kobject_put(aurvy_kobj);
		aurvy_kobj = NULL;
		return ret;
	}

	if (register_pm_notifier(&aurvy_pm_nb))
		pr_warn("aurvy_info: failed to register PM notifier for sleep_report\n");

	pr_info("aurvy_info: %s (%s) initialized\n",
		AURVY_KERNEL_NAME, init_uts_ns.name.release);
	return 0;
}
late_initcall(aurvy_info_init);

MODULE_LICENSE("GPL v2");
