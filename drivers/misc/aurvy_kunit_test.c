// SPDX-License-Identifier: GPL-2.0
/*
 * AURVY Kernel KUnit Test Suite (drivers/misc/aurvy_kunit_test.c)
 *
 * Validates pure AURVY subsystem state machines and invariants:
 *  - Touch Response Engine frequency-floor calculation and safety clamping.
 *  - Charging Control capacity cutoff, hysteresis band, and thermal guard.
 *  - Kernel identity release-string authenticity (real 5.10 Linux version).
 */

#include <kunit/test.h>
#include <linux/aurvy.h>
#include <linux/jiffies.h>
#include <linux/rcupdate.h>
#include <linux/string.h>
#include <linux/utsname.h>

static void aurvy_touch_boost_math_test(struct kunit *test)
{
	/* 0% or invalid spans return min_freq safely */
	KUNIT_EXPECT_EQ(test, aurvy_calc_boost_freq(500000, 2000000, 0), 500000U);
	KUNIT_EXPECT_EQ(test, aurvy_calc_boost_freq(2000000, 2000000, 55), 2000000U);
	KUNIT_EXPECT_EQ(test, aurvy_calc_boost_freq(2200000, 2000000, 55), 2200000U);

	/* Standard 55% boost across 500 MHz .. 2000 MHz -> 1325 MHz */
	KUNIT_EXPECT_EQ(test, aurvy_calc_boost_freq(500000, 2000000, 55), 1325000U);

	/* Requests above safety cap (85%) are clamped to 85% -> 1775 MHz */
	KUNIT_EXPECT_EQ(test, aurvy_calc_boost_freq(500000, 2000000, 85), 1775000U);
	KUNIT_EXPECT_EQ(test, aurvy_calc_boost_freq(500000, 2000000, 100), 1775000U);
	KUNIT_EXPECT_EQ(test, aurvy_calc_boost_freq(500000, 2000000, 999), 1775000U);
}

static void aurvy_charge_hysteresis_test(struct kunit *test)
{
	/* Disabled control never limits charging */
	KUNIT_EXPECT_FALSE(test, aurvy_charge_eval_state(false, 100, 500, 80, 75, 450, false));
	KUNIT_EXPECT_FALSE(test, aurvy_charge_eval_state(false, 100, 500, 80, 75, 450, true));

	/* Normal charging below stop_pct */
	KUNIT_EXPECT_FALSE(test, aurvy_charge_eval_state(true, 79, 320, 80, 75, 450, false));

	/* Reaches stop_pct -> engages charge limit */
	KUNIT_EXPECT_TRUE(test, aurvy_charge_eval_state(true, 80, 320, 80, 75, 450, false));
	KUNIT_EXPECT_TRUE(test, aurvy_charge_eval_state(true, 100, 320, 100, 95, 450, false));

	/* Hysteresis band (resume_pct < cap < stop_pct): stays limited */
	KUNIT_EXPECT_TRUE(test, aurvy_charge_eval_state(true, 78, 320, 80, 75, 450, true));
	KUNIT_EXPECT_TRUE(test, aurvy_charge_eval_state(true, 76, 320, 80, 75, 450, true));

	/* Drops to resume_pct -> resumes normal charging */
	KUNIT_EXPECT_FALSE(test, aurvy_charge_eval_state(true, 75, 320, 80, 75, 450, true));

	/* Thermal safety threshold (45.0 C) overrides low battery capacity */
	KUNIT_EXPECT_TRUE(test, aurvy_charge_eval_state(true, 40, 450, 80, 75, 450, false));
	/* Stays paused inside 2.0 C thermal hysteresis (43.5 C > 43.0 C) */
	KUNIT_EXPECT_TRUE(test, aurvy_charge_eval_state(true, 40, 435, 80, 75, 450, true));
	/* Resumes once cooled to 43.0 C */
	KUNIT_EXPECT_FALSE(test, aurvy_charge_eval_state(true, 40, 430, 80, 75, 450, true));

	/* Invalid resume >= stop is clamped safely below stop */
	KUNIT_EXPECT_FALSE(test, aurvy_charge_eval_state(true, 79, 320, 80, 90, 450, true));

	/* Gaming bypass pauses charging even when enabled=false and cap < stop */
	KUNIT_EXPECT_TRUE(test, aurvy_charge_eval_state_v2(false, true, 15, 45, 340, 100, 95, 450, false));
	/* Emergency low-battery floor protects against draining dead during bypass */
	KUNIT_EXPECT_FALSE(test, aurvy_charge_eval_state_v2(false, true, 15, 15, 340, 100, 95, 450, true));
	KUNIT_EXPECT_FALSE(test, aurvy_charge_eval_state_v2(false, true, 15, 12, 340, 100, 95, 450, true));
	/* Unsafe bypass_min_pct below 10% is clamped up to 10% */
	KUNIT_EXPECT_FALSE(test, aurvy_charge_eval_state_v2(false, true, 0, 10, 340, 100, 95, 450, true));
	KUNIT_EXPECT_TRUE(test, aurvy_charge_eval_state_v2(false, true, 0, 11, 340, 100, 95, 450, true));
	/* At the floor, charge a little past it before pausing again */
	KUNIT_EXPECT_FALSE(test, aurvy_charge_eval_state_v2(false, true, 15, 17, 340, 100, 95, 450, false));
	KUNIT_EXPECT_TRUE(test, aurvy_charge_eval_state_v2(false, true, 15, 18, 340, 100, 95, 450, false));
	KUNIT_EXPECT_TRUE(test, aurvy_charge_eval_state_v2(false, true, 15, 16, 340, 100, 95, 450, true));
	/* The user's thermal guard still applies at the bypass floor */
	KUNIT_EXPECT_TRUE(test, aurvy_charge_eval_state_v2(true, true, 15, 15, 500, 80, 75, 450, false));
}

static void aurvy_charge_current_needs_write_test(struct kunit *test)
{
	/* No cap requested */
	KUNIT_EXPECT_FALSE(test, aurvy_charge_current_needs_write(3000000, 0, 0));
	/* First application, and a vendor driver raising it back above the cap */
	KUNIT_EXPECT_TRUE(test, aurvy_charge_current_needs_write(3000000, 800000, 0));
	KUNIT_EXPECT_TRUE(test, aurvy_charge_current_needs_write(3000000, 800000, 800000));
	/* Already at the cap */
	KUNIT_EXPECT_FALSE(test, aurvy_charge_current_needs_write(800000, 800000, 800000));
	/* Vendor thermal throttling below the cap must never be raised */
	KUNIT_EXPECT_FALSE(test, aurvy_charge_current_needs_write(500000, 800000, 800000));
	/* The user raising an active cap takes effect */
	KUNIT_EXPECT_TRUE(test, aurvy_charge_current_needs_write(800000, 1200000, 800000));
	/* ... but not while thermal throttling holds the limit below our cap */
	KUNIT_EXPECT_FALSE(test, aurvy_charge_current_needs_write(500000, 1200000, 800000));
}

static void aurvy_lazy_rcu_cb(struct rcu_head *head)
{
}

static void aurvy_rcu_barrier_lazy_test(struct kunit *test)
{
	struct rcu_head head;
	unsigned long start;

	init_rcu_head_on_stack(&head);
	/* Drain first so the lazy callback is alone on this CPU. */
	rcu_barrier();
	start = jiffies;
	call_rcu_lazy(&head, aurvy_lazy_rcu_cb);
	rcu_barrier();
	/* Must not sit out the 5 s lazy flush timer. */
	KUNIT_EXPECT_LT(test, jiffies - start, (unsigned long)HZ);
	destroy_rcu_head_on_stack(&head);
}

static void aurvy_cool_charge_clamp_test(struct kunit *test)
{
	/* <= 0 or unknown hardware max disables cap cleanly */
	KUNIT_EXPECT_EQ(test, aurvy_clamp_charge_current_ua(0, 1200000), 0);
	KUNIT_EXPECT_EQ(test, aurvy_clamp_charge_current_ua(-500000, 1200000), 0);
	KUNIT_EXPECT_EQ(test, aurvy_clamp_charge_current_ua(800000, 0), 0);
	KUNIT_EXPECT_EQ(test, aurvy_clamp_charge_current_ua(800000, -95), 0);

	/* Normal overnight slow charge cap within [500 mA, hw_max] */
	KUNIT_EXPECT_EQ(test, aurvy_clamp_charge_current_ua(800000, 1200000), 800000);
	KUNIT_EXPECT_EQ(test, aurvy_clamp_charge_current_ua(1000000, 3000000), 1000000);

	/* Clamped up to safe 500 mA floor, never stalls charging */
	KUNIT_EXPECT_EQ(test, aurvy_clamp_charge_current_ua(100000, 1200000), 500000);

	/* Strictly clamped <= hardware ceiling (never overcurrent) */
	KUNIT_EXPECT_EQ(test, aurvy_clamp_charge_current_ua(5000000, 1200000), 1200000);
	KUNIT_EXPECT_EQ(test, aurvy_clamp_charge_current_ua(800000, 400000), 400000);
}

static void aurvy_sleep_drain_rate_test(struct kunit *test)
{
	/* Zero/negative delta or zero duration returns 0 safely */
	KUNIT_EXPECT_EQ(test, aurvy_calc_drain_rate_x100(0, 3600), 0U);
	KUNIT_EXPECT_EQ(test, aurvy_calc_drain_rate_x100(-3, 3600), 0U);
	KUNIT_EXPECT_EQ(test, aurvy_calc_drain_rate_x100(2, 0), 0U);

	/* 1% over 1h -> 1.00 %/hr (100); 1% over 2h -> 0.50 %/hr (50) */
	KUNIT_EXPECT_EQ(test, aurvy_calc_drain_rate_x100(1, 3600), 100U);
	KUNIT_EXPECT_EQ(test, aurvy_calc_drain_rate_x100(1, 7200), 50U);

	/* 3% over 8h overnight (28800s) -> 0.37 %/hr (37) */
	KUNIT_EXPECT_EQ(test, aurvy_calc_drain_rate_x100(3, 28800), 37U);
}

static void aurvy_thermal_boost_taper_test(struct kunit *test)
{
	/* Below warm threshold: full configured boost */
	KUNIT_EXPECT_EQ(test, aurvy_calc_thermal_boost_pct(60, 50000, 62000, 74000, false), 60U);
	KUNIT_EXPECT_EQ(test, aurvy_calc_thermal_boost_pct(60, 50000, 62000, 74000, true), 60U);

	/* Midpoint between 62 C and 74 C (68 C): big -> 30%, little -> 45% */
	KUNIT_EXPECT_EQ(test, aurvy_calc_thermal_boost_pct(60, 68000, 62000, 74000, true), 30U);
	KUNIT_EXPECT_EQ(test, aurvy_calc_thermal_boost_pct(60, 68000, 62000, 74000, false), 45U);

	/* At or above hot threshold: synthetic boost pauses completely */
	KUNIT_EXPECT_EQ(test, aurvy_calc_thermal_boost_pct(60, 74000, 62000, 74000, true), 0U);
	KUNIT_EXPECT_EQ(test, aurvy_calc_thermal_boost_pct(60, 74000, 62000, 74000, false), 0U);
	KUNIT_EXPECT_EQ(test, aurvy_calc_thermal_boost_pct(60, 82000, 62000, 74000, false), 0U);

	/* Invalid thresholds safely bypass taper while still clamping <= 85% */
	KUNIT_EXPECT_EQ(test, aurvy_calc_thermal_boost_pct(95, 70000, 70000, 60000, true), 85U);
}

static void aurvy_wakelock_protection_test(struct kunit *test)
{
	/* Critical wakeup sources must ALWAYS be protected */
	KUNIT_EXPECT_TRUE(test, aurvy_wl_is_protected(NULL));
	KUNIT_EXPECT_TRUE(test, aurvy_wl_is_protected(""));
	KUNIT_EXPECT_TRUE(test, aurvy_wl_is_protected("alarmtimer.0.auto"));
	KUNIT_EXPECT_TRUE(test, aurvy_wl_is_protected("PowerManagerService.WakeLocks"));
	KUNIT_EXPECT_TRUE(test, aurvy_wl_is_protected("mtk_charger_wakelock"));
	KUNIT_EXPECT_TRUE(test, aurvy_wl_is_protected("ccci_md1"));
	KUNIT_EXPECT_TRUE(test, aurvy_wl_is_protected("ccmni_md1"));
	KUNIT_EXPECT_TRUE(test, aurvy_wl_is_protected("usb_otg_wake"));
	KUNIT_EXPECT_TRUE(test, aurvy_wl_is_protected("USB suspend lock"));
	KUNIT_EXPECT_TRUE(test, aurvy_wl_is_protected("ufs_hba_wake"));
	KUNIT_EXPECT_TRUE(test, aurvy_wl_is_protected("disp_crtc0_wakelock"));
	KUNIT_EXPECT_TRUE(test, aurvy_wl_is_protected("cmdq_0_pm_lock"));

	/* Non-critical noisy wakelocks may be listed by user */
	KUNIT_EXPECT_FALSE(test, aurvy_wl_is_protected("wlan_rx_wake"));
	KUNIT_EXPECT_FALSE(test, aurvy_wl_is_protected("WLAN timeout"));
	KUNIT_EXPECT_FALSE(test, aurvy_wl_is_protected("tran_wakelock"));
	KUNIT_EXPECT_FALSE(test, aurvy_wl_is_protected("NETLINK"));
	KUNIT_EXPECT_FALSE(test, aurvy_wl_is_protected("qcom_rx_wakelock"));
}

static void aurvy_identity_invariants_test(struct kunit *test)
{
	/* Kernel release must truthfully begin with real Linux 5.10. */
	KUNIT_EXPECT_TRUE(test, strncmp(init_uts_ns.name.release, "5.10.", 5) == 0);
	KUNIT_EXPECT_TRUE(test, strlen(AURVY_KERNEL_NAME) > 0);
}

static struct kunit_case aurvy_test_cases[] = {
	KUNIT_CASE(aurvy_touch_boost_math_test),
	KUNIT_CASE(aurvy_thermal_boost_taper_test),
	KUNIT_CASE(aurvy_charge_hysteresis_test),
	KUNIT_CASE(aurvy_cool_charge_clamp_test),
	KUNIT_CASE(aurvy_charge_current_needs_write_test),
	KUNIT_CASE(aurvy_rcu_barrier_lazy_test),
	KUNIT_CASE(aurvy_sleep_drain_rate_test),
	KUNIT_CASE(aurvy_wakelock_protection_test),
	KUNIT_CASE(aurvy_identity_invariants_test),
	{}
};

static struct kunit_suite aurvy_test_suite = {
	.name = "aurvy",
	.test_cases = aurvy_test_cases,
};

kunit_test_suites(&aurvy_test_suite);

MODULE_LICENSE("GPL v2");
