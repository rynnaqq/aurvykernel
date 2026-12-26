// SPDX-License-Identifier: GPL-2.0
/*
 * AURVY Wakelock Auditor & Safe Blocker (drivers/base/power/aurvy_wakelock.c)
 *
 * KMI-safe wakeup-source auditor and opt-in wakelock blocker for deep sleep.
 *
 * Design & safety guarantees:
 *  - Zero changes to struct wakeup_source (preserves Android 12 GKI KMI).
 *  - Opt-in (enabled=0 by default): runs as a zero-overhead passive auditor
 *    until explicitly enabled by the user.
 *  - Hardcoded immutable safety allowlist (aurvy_wl_is_protected): refuses to
 *    block alarms, incoming calls/modem, power key, charging, USB, or storage
 *    wakeup sources even if listed in blocklist.
 *  - Lock-free RCU lookup safe in IRQ/atomic context inside __pm_stay_awake()
 *    and non-hard pm_wakeup_ws_event().
 */

#include <linux/atomic.h>
#include <linux/aurvy.h>
#include <linux/ctype.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/rcupdate.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>

#include "power.h"

#define AURVY_WL_MAX_ENTRIES	32
#define AURVY_WL_NAME_LEN	64

struct aurvy_wl_list {
	struct rcu_head rcu;
	unsigned int count;
	char entries[AURVY_WL_MAX_ENTRIES][AURVY_WL_NAME_LEN];
};

static DEFINE_MUTEX(wl_write_lock);
static struct aurvy_wl_list __rcu *active_blocklist;
static struct kobject *wl_kobj;

static bool wl_enabled;
static atomic64_t wl_blocked_count = ATOMIC64_INIT(0);
static unsigned int wl_rejected_protected;

bool aurvy_wl_is_listed(const char *name)
{
	struct aurvy_wl_list *list;
	unsigned int i;
	bool found = false;

	if (!name || !name[0])
		return false;

	rcu_read_lock();
	list = rcu_dereference(active_blocklist);
	if (list) {
		for (i = 0; i < list->count; i++) {
			if (!strcmp(name, list->entries[i])) {
				found = true;
				break;
			}
		}
	}
	rcu_read_unlock();

	return found;
}

bool aurvy_wl_should_block_now(const char *name)
{
	if (likely(!READ_ONCE(wl_enabled)))
		return false;

	if (!name || !name[0] || aurvy_wl_is_protected(name))
		return false;

	if (aurvy_wl_is_listed(name)) {
		atomic64_inc(&wl_blocked_count);
		return true;
	}

	return false;
}

static ssize_t enabled_show(struct kobject *kobj, struct kobj_attribute *attr,
			    char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(wl_enabled) ? 1 : 0);
}

static ssize_t enabled_store(struct kobject *kobj, struct kobj_attribute *attr,
			     const char *buf, size_t count)
{
	bool val;
	int ret;

	ret = kstrtobool(buf, &val);
	if (ret)
		return ret;

	WRITE_ONCE(wl_enabled, val);
	pr_info("aurvy_wakelock: blocker %s\n", val ? "enabled" : "disabled");
	return count;
}

static ssize_t blocklist_show(struct kobject *kobj, struct kobj_attribute *attr,
			      char *buf)
{
	struct aurvy_wl_list *list;
	unsigned int i;
	ssize_t n = 0;

	rcu_read_lock();
	list = rcu_dereference(active_blocklist);
	if (list) {
		for (i = 0; i < list->count; i++) {
			n += sysfs_emit_at(buf, n, "%s%s",
					   i ? ";" : "",
					   list->entries[i]);
		}
	}
	rcu_read_unlock();

	n += sysfs_emit_at(buf, n, "\n");
	return n;
}

static ssize_t blocklist_store(struct kobject *kobj,
			       struct kobj_attribute *attr,
			       const char *buf, size_t count)
{
	struct aurvy_wl_list *new_list, *old_list;
	char *copy, *cur, *tok;
	unsigned int rejected = 0;

	if (count > PAGE_SIZE)
		return -EINVAL;

	copy = kstrndup(buf, count, GFP_KERNEL);
	if (!copy)
		return -ENOMEM;

	new_list = kzalloc(sizeof(*new_list), GFP_KERNEL);
	if (!new_list) {
		kfree(copy);
		return -ENOMEM;
	}

	cur = copy;
	while ((tok = strsep(&cur, ";,\n")) != NULL) {
		char *trimmed = strim(tok);
		bool dup = false;
		unsigned int i;

		if (!trimmed[0])
			continue;

		if (aurvy_wl_is_protected(trimmed)) {
			rejected++;
			pr_warn("aurvy_wakelock: refusing to block protected wakeup source '%s'\n",
				trimmed);
			continue;
		}

		for (i = 0; i < new_list->count; i++) {
			if (!strcmp(new_list->entries[i], trimmed)) {
				dup = true;
				break;
			}
		}
		if (dup)
			continue;

		if (new_list->count >= AURVY_WL_MAX_ENTRIES)
			break;

		strscpy(new_list->entries[new_list->count], trimmed,
			AURVY_WL_NAME_LEN);
		new_list->count++;
	}

	kfree(copy);

	mutex_lock(&wl_write_lock);
	old_list = rcu_dereference_protected(active_blocklist,
					     lockdep_is_held(&wl_write_lock));
	rcu_assign_pointer(active_blocklist, new_list);
	wl_rejected_protected = rejected;
	mutex_unlock(&wl_write_lock);

	if (old_list)
		kfree_rcu(old_list, rcu);

	return count;
}

static ssize_t stats_show(struct kobject *kobj, struct kobj_attribute *attr,
			  char *buf)
{
	struct aurvy_wl_list *list;
	unsigned int entries = 0;

	rcu_read_lock();
	list = rcu_dereference(active_blocklist);
	if (list)
		entries = list->count;
	rcu_read_unlock();

	return sysfs_emit(buf,
			  "enabled=%d\n"
			  "blocked_count=%lld\n"
			  "blocklist_entries=%u\n"
			  "rejected_protected=%u\n",
			  READ_ONCE(wl_enabled) ? 1 : 0,
			  (long long)atomic64_read(&wl_blocked_count),
			  entries,
			  READ_ONCE(wl_rejected_protected));
}

static ssize_t top_show(struct kobject *kobj, struct kobj_attribute *attr,
			char *buf)
{
	return pm_aurvy_format_top_wakeup_sources(buf, PAGE_SIZE);
}

static struct kobj_attribute aurvy_wl_attr_enabled = __ATTR_RW(enabled);
static struct kobj_attribute aurvy_wl_attr_blocklist = __ATTR_RW(blocklist);
static struct kobj_attribute aurvy_wl_attr_stats = __ATTR_RO(stats);
static struct kobj_attribute aurvy_wl_attr_top = __ATTR_RO(top);

static struct attribute *aurvy_wl_attrs[] = {
	&aurvy_wl_attr_enabled.attr,
	&aurvy_wl_attr_blocklist.attr,
	&aurvy_wl_attr_stats.attr,
	&aurvy_wl_attr_top.attr,
	NULL,
};

static const struct attribute_group aurvy_wl_attr_group = {
	.attrs = aurvy_wl_attrs,
};

static int __init aurvy_wakelock_init(void)
{
	int ret;

	wl_kobj = kobject_create_and_add("aurvy_wakelock", kernel_kobj);
	if (!wl_kobj)
		return -ENOMEM;

	ret = sysfs_create_group(wl_kobj, &aurvy_wl_attr_group);
	if (ret) {
		kobject_put(wl_kobj);
		wl_kobj = NULL;
		return ret;
	}

	pr_info("aurvy_wakelock: auditor & safe blocker initialized (enabled=0)\n");
	return 0;
}
late_initcall(aurvy_wakelock_init);

MODULE_LICENSE("GPL v2");
