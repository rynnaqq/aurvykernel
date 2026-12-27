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
#include <linux/thermal.h>
#include <linux/utsname.h>
#include <linux/workqueue.h>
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
static u64 standby_ns;
static int standby_pct = -1;	/* -1: charging or unknown */

/* Peak thermal monitor: sampled only while the system is awake. */
#define AURVY_THERMAL_SAMPLE_MS	2000
#define AURVY_TZ_NONE		INT_MIN

enum { AURVY_TZ_SOC, AURVY_TZ_GPU, AURVY_TZ_PMIC, AURVY_TZ_BATTERY, AURVY_TZ_NR };

static struct aurvy_tz {
	const char *name;
	int mc;
	int peak_mc;
} aurvy_tz[AURVY_TZ_NR] = {
	[AURVY_TZ_SOC]		= { "soc_max", AURVY_TZ_NONE, AURVY_TZ_NONE },
	[AURVY_TZ_GPU]		= { "gpu1", AURVY_TZ_NONE, AURVY_TZ_NONE },
	[AURVY_TZ_PMIC]		= { "pmic6366_pmu", AURVY_TZ_NONE, AURVY_TZ_NONE },
	[AURVY_TZ_BATTERY]	= { "battery", AURVY_TZ_NONE, AURVY_TZ_NONE },
};

static struct {
	const char *name;
	int zone;
	int min_mc;
	u64 ms;
} aurvy_bands[] = {
	{ "soc_ge_70c_sec", AURVY_TZ_SOC, 70000 },
	{ "soc_ge_80c_sec", AURVY_TZ_SOC, 80000 },
	{ "bat_ge_43c_sec", AURVY_TZ_BATTERY, 43000 },
	{ "bat_ge_45c_sec", AURVY_TZ_BATTERY, 45000 },
};

static DEFINE_MUTEX(thermal_lock);
static unsigned long thermal_samples;
static s64 thermal_last_ns;

static void aurvy_thermal_sample_fn(struct work_struct *work);
static DECLARE_DELAYED_WORK(thermal_work, aurvy_thermal_sample_fn);

static void aurvy_thermal_sample_fn(struct work_struct *work)
{
	s64 now_ns = ktime_get_ns();	/* does not advance during suspend */
	u64 dt_ms = 0;
	int i;

	mutex_lock(&thermal_lock);
	if (thermal_last_ns)
		dt_ms = div_u64(now_ns - thermal_last_ns, NSEC_PER_MSEC);
	thermal_last_ns = now_ns;
	thermal_samples++;

	for (i = 0; i < AURVY_TZ_NR; i++) {
		/* Looked up every time: vendor zones register late. */
		struct thermal_zone_device *tz =
			thermal_zone_get_zone_by_name(aurvy_tz[i].name);
		int mc;

		if (IS_ERR(tz) || thermal_zone_get_temp(tz, &mc) ||
		    mc <= -40000 || mc >= 150000)
			mc = AURVY_TZ_NONE;
		aurvy_tz[i].mc = mc;
		aurvy_tz[i].peak_mc = max(aurvy_tz[i].peak_mc, mc);
	}
	for (i = 0; i < ARRAY_SIZE(aurvy_bands); i++) {
		if (aurvy_tz[aurvy_bands[i].zone].mc >= aurvy_bands[i].min_mc)
			aurvy_bands[i].ms += dt_ms;
	}
	mutex_unlock(&thermal_lock);

	queue_delayed_work(system_power_efficient_wq, &thermal_work,
			   msecs_to_jiffies(AURVY_THERMAL_SAMPLE_MS));
}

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
	if (action == PM_SUSPEND_PREPARE)
		cancel_delayed_work_sync(&thermal_work);
	else if (action == PM_POST_SUSPEND)
		queue_delayed_work(system_power_efficient_wq, &thermal_work, 0);

	if (action == PM_SUSPEND_PREPARE) {
		mutex_lock(&sleep_report_lock);
		sleep_start_ns = ktime_get_boottime_ns();
		sleep_start_valid = aurvy_read_bat_snapshot(&sleep_start_pct,
							    &sleep_start_uah,
							    &sleep_start_has_uah,
							    &sleep_start_charging);
		if (sleep_start_valid && !sleep_start_charging) {
			unplugged_delta_pct +=
				aurvy_standby_gap_drop(standby_pct, sleep_start_pct,
						       div_u64(sleep_start_ns - standby_ns,
							       NSEC_PER_SEC));
			standby_pct = sleep_start_pct;
		} else {
			standby_pct = -1;
		}
		standby_ns = sleep_start_ns;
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
				standby_pct = end_pct;
			} else {
				standby_pct = -1;
			}
			standby_ns = now_ns;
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
			  "devfreq_boost=%d cass=%d thermal_stats=1 "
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
			  IS_ENABLED(CONFIG_AURVY_DEVFREQ_BOOST),
			  IS_ENABLED(CONFIG_SCHED_CASS),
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

static ssize_t thermal_stats_show(struct kobject *kobj,
				  struct kobj_attribute *attr, char *buf)
{
	ssize_t n;
	int i;

	mutex_lock(&thermal_lock);
	n = sysfs_emit(buf, "samples=%lu\n", thermal_samples);
	for (i = 0; i < AURVY_TZ_NR; i++) {
		const struct aurvy_tz *z = &aurvy_tz[i];

		if (z->mc == AURVY_TZ_NONE)
			n += sysfs_emit_at(buf, n, "%s_mc=missing\n", z->name);
		else
			n += sysfs_emit_at(buf, n, "%s_mc=%d\n", z->name, z->mc);
		if (z->peak_mc == AURVY_TZ_NONE)
			n += sysfs_emit_at(buf, n, "%s_peak_mc=missing\n", z->name);
		else
			n += sysfs_emit_at(buf, n, "%s_peak_mc=%d\n", z->name, z->peak_mc);
	}
	for (i = 0; i < ARRAY_SIZE(aurvy_bands); i++)
		n += sysfs_emit_at(buf, n, "%s=%llu\n", aurvy_bands[i].name,
				   div_u64(aurvy_bands[i].ms, MSEC_PER_SEC));
	mutex_unlock(&thermal_lock);
	return n;
}

static ssize_t thermal_stats_reset_store(struct kobject *kobj,
					 struct kobj_attribute *attr,
					 const char *buf, size_t count)
{
	bool reset;
	int i;

	if (kstrtobool(buf, &reset) || !reset)
		return -EINVAL;

	mutex_lock(&thermal_lock);
	thermal_samples = 0;
	thermal_last_ns = ktime_get_ns();	/* count from now on */
	for (i = 0; i < AURVY_TZ_NR; i++)
		aurvy_tz[i].peak_mc = aurvy_tz[i].mc;
	for (i = 0; i < ARRAY_SIZE(aurvy_bands); i++)
		aurvy_bands[i].ms = 0;
	mutex_unlock(&thermal_lock);
	return count;
}

static struct kobj_attribute aurvy_attr_name = __ATTR_RO(name);
static struct kobj_attribute aurvy_attr_release = __ATTR_RO(release);
static struct kobj_attribute aurvy_attr_variant = __ATTR_RO(variant);
static struct kobj_attribute aurvy_attr_profile = __ATTR_RO(profile);
static struct kobj_attribute aurvy_attr_kmi = __ATTR_RO(kmi_generation);
static struct kobj_attribute aurvy_attr_features = __ATTR_RO(features);
static struct kobj_attribute aurvy_attr_sleep_report = __ATTR_RO(sleep_report);
static struct kobj_attribute aurvy_attr_thermal_stats = __ATTR_RO(thermal_stats);
static struct kobj_attribute aurvy_attr_thermal_stats_reset = __ATTR_WO(thermal_stats_reset);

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
	&aurvy_attr_thermal_stats.attr,
	&aurvy_attr_thermal_stats_reset.attr,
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

	queue_delayed_work(system_power_efficient_wq, &thermal_work,
			   msecs_to_jiffies(AURVY_THERMAL_SAMPLE_MS));

	pr_info("aurvy_info: %s (%s) initialized\n",
		AURVY_KERNEL_NAME, init_uts_ns.name.release);
	return 0;
}
late_initcall(aurvy_info_init);

MODULE_LICENSE("GPL v2");
