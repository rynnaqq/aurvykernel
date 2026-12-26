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
#include <linux/module.h>
#include <linux/sysfs.h>
#include <linux/utsname.h>
#include <linux/aurvy.h>

static struct kobject *aurvy_kobj;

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
	return sysfs_emit(buf,
			  "bore=%d rcu_lazy=%d bbr3=%d blk_wbt=%d wq_pe=%d "
			  "touch_boost=%d charge_ctrl=%d wl_blocker=%d "
			  "vm_tuning=%d damon_tune=%d net_tuning=%d "
			  "futex_waitv=1 o3=%d cortex_tune=%d arm64_ce=%d "
			  "ksu=%d susfs=%d kunit=%d\n",
			  IS_ENABLED(CONFIG_SCHED_BORE),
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
			  IS_ENABLED(CONFIG_KSU),
			  IS_ENABLED(CONFIG_KSU_SUSFS),
			  IS_ENABLED(CONFIG_KUNIT));
}

static struct kobj_attribute aurvy_attr_name = __ATTR_RO(name);
static struct kobj_attribute aurvy_attr_release = __ATTR_RO(release);
static struct kobj_attribute aurvy_attr_variant = __ATTR_RO(variant);
static struct kobj_attribute aurvy_attr_profile = __ATTR_RO(profile);
static struct kobj_attribute aurvy_attr_kmi = __ATTR_RO(kmi_generation);
static struct kobj_attribute aurvy_attr_features = __ATTR_RO(features);

static struct attribute *aurvy_attrs[] = {
	&aurvy_attr_name.attr,
	&aurvy_attr_release.attr,
	&aurvy_attr_variant.attr,
	&aurvy_attr_profile.attr,
	&aurvy_attr_kmi.attr,
	&aurvy_attr_features.attr,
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

	pr_info("aurvy_info: %s (%s) initialized\n",
		AURVY_KERNEL_NAME, init_uts_ns.name.release);
	return 0;
}
late_initcall(aurvy_info_init);

MODULE_LICENSE("GPL v2");
