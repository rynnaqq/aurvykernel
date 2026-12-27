// SPDX-License-Identifier: GPL-2.0
/*
 * Host-executable unit test runner for include/linux/aurvy.h pure helpers.
 *
 * Mirrors drivers/misc/aurvy_kunit_test.c so the exact production math and
 * state-machine helpers in include/linux/aurvy.h can be compiled and executed
 * natively on any host (and in CI) without requiring UML or QEMU.
 *
 * Build & run:
 *   clang -Wall -Wextra -Werror tools/aurvy/test_aurvy_logic.c -o /tmp/test_aurvy && /tmp/test_aurvy
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Minimal host shims matching kernel <linux/types.h>, <linux/kernel.h>, <linux/math64.h> */
typedef uint64_t u64;
#define _LINUX_TYPES_H
#define _LINUX_KERNEL_H
#define _LINUX_MATH64_H

static inline int clamp_int(int val, int lo, int hi)
{
	return val < lo ? lo : (val > hi ? hi : val);
}
#define clamp(val, lo, hi) clamp_int((val), (lo), (hi))

static inline u64 div_u64(u64 dividend, uint32_t divisor)
{
	return dividend / divisor;
}

static inline u64 div64_u64(u64 dividend, u64 divisor)
{
	return dividend / divisor;
}

#include "../../include/linux/aurvy.h"

static void test_touch_boost_math(void)
{
	assert(aurvy_calc_boost_freq(500000, 2000000, 0) == 500000U);
	assert(aurvy_calc_boost_freq(2000000, 2000000, 55) == 2000000U);
	assert(aurvy_calc_boost_freq(2200000, 2000000, 55) == 2200000U);
	assert(aurvy_calc_boost_freq(500000, 2000000, 55) == 1325000U);
	assert(aurvy_calc_boost_freq(500000, 2000000, 85) == 1775000U);
	assert(aurvy_calc_boost_freq(500000, 2000000, 100) == 1775000U);
	assert(aurvy_calc_boost_freq(500000, 2000000, 999) == 1775000U);
	printf("ok 1 - aurvy_touch_boost_math_test\n");
}

static void test_charge_hysteresis(void)
{
	/* Disabled control never limits charging */
	assert(!aurvy_charge_eval_state(false, 100, 500, 80, 75, 450, false));
	assert(!aurvy_charge_eval_state(false, 100, 500, 80, 75, 450, true));

	/* Normal charging below stop_pct */
	assert(!aurvy_charge_eval_state(true, 79, 320, 80, 75, 450, false));

	/* Reaches stop_pct -> engages charge limit */
	assert(aurvy_charge_eval_state(true, 80, 320, 80, 75, 450, false));
	assert(aurvy_charge_eval_state(true, 100, 320, 100, 95, 450, false));

	/* Hysteresis band (resume_pct < cap < stop_pct): stays limited */
	assert(aurvy_charge_eval_state(true, 78, 320, 80, 75, 450, true));
	assert(aurvy_charge_eval_state(true, 76, 320, 80, 75, 450, true));

	/* Drops to resume_pct -> resumes normal charging */
	assert(!aurvy_charge_eval_state(true, 75, 320, 80, 75, 450, true));

	/* Thermal safety threshold (45.0 C) overrides low battery capacity */
	assert(aurvy_charge_eval_state(true, 40, 450, 80, 75, 450, false));
	/* Stays paused inside 2.0 C thermal hysteresis (43.5 C > 43.0 C) */
	assert(aurvy_charge_eval_state(true, 40, 435, 80, 75, 450, true));
	/* Resumes once cooled to 43.0 C */
	assert(!aurvy_charge_eval_state(true, 40, 430, 80, 75, 450, true));

	/* Invalid resume >= stop is clamped safely below stop */
	assert(!aurvy_charge_eval_state(true, 79, 320, 80, 90, 450, true));

	/* Gaming bypass pauses charging even when enabled=false and cap < stop */
	assert(aurvy_charge_eval_state_v2(false, true, 15, 45, 340, 100, 95, 450, false));
	/* Emergency low-battery safety floor prevents draining dead during bypass */
	assert(!aurvy_charge_eval_state_v2(false, true, 15, 15, 340, 100, 95, 450, true));
	assert(!aurvy_charge_eval_state_v2(false, true, 15, 12, 340, 100, 95, 450, true));
	/* Unsafe bypass_min_pct below 10% is clamped up to 10% */
	assert(!aurvy_charge_eval_state_v2(false, true, 0, 10, 340, 100, 95, 450, true));
	assert(aurvy_charge_eval_state_v2(false, true, 0, 11, 340, 100, 95, 450, true));
	/* At the floor, charge a little past it before pausing again */
	assert(!aurvy_charge_eval_state_v2(false, true, 15, 17, 340, 100, 95, 450, false));
	assert(aurvy_charge_eval_state_v2(false, true, 15, 18, 340, 100, 95, 450, false));
	assert(aurvy_charge_eval_state_v2(false, true, 15, 16, 340, 100, 95, 450, true));
	/* The user's thermal guard still applies at the bypass floor */
	assert(aurvy_charge_eval_state_v2(true, true, 15, 15, 500, 80, 75, 450, false));
	printf("ok 2 - aurvy_charge_hysteresis_and_bypass_test\n");
}

static void test_wakelock_protection(void)
{
	assert(aurvy_wl_is_protected(NULL));
	assert(aurvy_wl_is_protected(""));
	assert(aurvy_wl_is_protected("alarmtimer.0.auto"));
	assert(aurvy_wl_is_protected("PowerManagerService.WakeLocks"));
	assert(aurvy_wl_is_protected("mtk_charger_wakelock"));
	assert(aurvy_wl_is_protected("ccci_md1"));
	assert(aurvy_wl_is_protected("ccmni_md1"));
	assert(aurvy_wl_is_protected("usb_otg_wake"));
	assert(aurvy_wl_is_protected("USB suspend lock"));
	assert(aurvy_wl_is_protected("ufs_hba_wake"));
	assert(aurvy_wl_is_protected("disp_crtc0_wakelock"));
	assert(aurvy_wl_is_protected("cmdq_0_pm_lock"));
	assert(!aurvy_wl_is_protected("wlan_rx_wake"));
	assert(!aurvy_wl_is_protected("WLAN timeout"));
	assert(!aurvy_wl_is_protected("tran_wakelock"));
	assert(!aurvy_wl_is_protected("NETLINK"));
	assert(!aurvy_wl_is_protected("qcom_rx_wakelock"));
	printf("ok 3 - aurvy_wakelock_protection_test\n");
}

static void test_cool_charge_clamp(void)
{
	assert(aurvy_clamp_charge_current_ua(0, 1200000) == 0);
	assert(aurvy_clamp_charge_current_ua(-500000, 1200000) == 0);
	assert(aurvy_clamp_charge_current_ua(800000, 0) == 0);
	assert(aurvy_clamp_charge_current_ua(800000, -95) == 0);
	assert(aurvy_clamp_charge_current_ua(800000, 1200000) == 800000);
	assert(aurvy_clamp_charge_current_ua(1000000, 3000000) == 1000000);
	assert(aurvy_clamp_charge_current_ua(100000, 1200000) == 500000);
	assert(aurvy_clamp_charge_current_ua(5000000, 1200000) == 1200000);
	assert(aurvy_clamp_charge_current_ua(800000, 400000) == 400000);
	printf("ok 4 - aurvy_cool_charge_clamp_test\n");
}

static void test_charge_current_needs_write(void)
{
	/* No cap requested */
	assert(!aurvy_charge_current_needs_write(3000000, 0, 0));
	/* First application, and a vendor driver raising it back above the cap */
	assert(aurvy_charge_current_needs_write(3000000, 800000, 0));
	assert(aurvy_charge_current_needs_write(3000000, 800000, 800000));
	/* Already at the cap */
	assert(!aurvy_charge_current_needs_write(800000, 800000, 800000));
	/* Vendor thermal throttling below the cap must never be raised */
	assert(!aurvy_charge_current_needs_write(500000, 800000, 800000));
	/* The user raising an active cap takes effect */
	assert(aurvy_charge_current_needs_write(800000, 1200000, 800000));
	/* ... but not while thermal throttling holds the limit below our cap */
	assert(!aurvy_charge_current_needs_write(500000, 1200000, 800000));
	printf("ok 6 - aurvy_charge_current_needs_write_test\n");
}

static void test_sleep_drain_rate(void)
{
	assert(aurvy_calc_drain_rate_x100(0, 3600) == 0U);
	assert(aurvy_calc_drain_rate_x100(-3, 3600) == 0U);
	assert(aurvy_calc_drain_rate_x100(2, 0) == 0U);
	assert(aurvy_calc_drain_rate_x100(1, 3600) == 100U);
	assert(aurvy_calc_drain_rate_x100(1, 7200) == 50U);
	assert(aurvy_calc_drain_rate_x100(3, 28800) == 37U);

	/* The gauge moves while briefly awake between two sleeps */
	assert(aurvy_standby_gap_drop(44, 43, 1) == 1);
	assert(aurvy_standby_gap_drop(44, 44, 1) == 0);
	assert(aurvy_standby_gap_drop(44, 42, AURVY_STANDBY_GAP_SEC) == 2);
	/* Someone used the phone in between: not standby */
	assert(aurvy_standby_gap_drop(44, 40, AURVY_STANDBY_GAP_SEC + 1) == 0);
	/* Charged in between, or no earlier unplugged sleep (-1) */
	assert(aurvy_standby_gap_drop(44, 45, 1) == 0);
	assert(aurvy_standby_gap_drop(-1, 44, 1) == 0);
	printf("ok 5 - aurvy_sleep_drain_rate_test\n");
}

static void test_touch_wants_big_cluster(void)
{
	/* Single light tap stays on the little cluster */
	assert(!aurvy_touch_wants_big_cluster(0, 0, 1, 0, 48, 250));
	assert(!aurvy_touch_wants_big_cluster(3, 2, 1, 900, 48, 250));
	/* Swipe: both axes count, threshold is inclusive */
	assert(aurvy_touch_wants_big_cluster(30, 18, 1, 900, 48, 250));
	assert(!aurvy_touch_wants_big_cluster(30, 17, 1, 900, 48, 250));
	/* Multi-touch */
	assert(aurvy_touch_wants_big_cluster(0, 0, 2, 900, 48, 250));
	/* Rapid taps; 0 means there was no previous tap */
	assert(aurvy_touch_wants_big_cluster(0, 0, 1, 1, 48, 250));
	assert(aurvy_touch_wants_big_cluster(0, 0, 1, 250, 48, 250));
	assert(!aurvy_touch_wants_big_cluster(0, 0, 1, 251, 48, 250));
	/* Fallback: no finger and no motion */
	assert(!aurvy_touch_wants_big_cluster(0, 0, 0, 0, 48, 250));
	printf("ok 7 - aurvy_touch_wants_big_cluster_test\n");
}

static void test_devfreq_boost_khz(void)
{
	/* 390-1100 MHz at 50% -> 745 MHz, in kHz */
	assert(aurvy_calc_devfreq_boost_khz(390000000UL, 1100000000UL, 50) == 745000U);
	/* Clamped to 85% */
	assert(aurvy_calc_devfreq_boost_khz(390000000UL, 1100000000UL, 85) == 993500U);
	assert(aurvy_calc_devfreq_boost_khz(390000000UL, 1100000000UL, 100) == 993500U);
	/* DRAM rates above 4 GHz do not overflow */
	assert(aurvy_calc_devfreq_boost_khz(800000000UL, 4266000000UL, 40) == 2186400U);
	/* Nothing to boost */
	assert(aurvy_calc_devfreq_boost_khz(390000000UL, 1100000000UL, 0) == 0U);
	assert(aurvy_calc_devfreq_boost_khz(1100000000UL, 1100000000UL, 50) == 0U);
	assert(aurvy_calc_devfreq_boost_khz(1100000000UL, 390000000UL, 50) == 0U);
	printf("ok 8 - aurvy_devfreq_boost_khz_test\n");
}

static void test_cass_cpu_better(void)
{
	const struct aurvy_cass_cand base = {
		.load = 4, .exit_lat = 100, .cap_orig = 348, .fits = true,
	};
	struct aurvy_cass_cand a = base, b = base;

	/* Identical candidates: keep the one already chosen */
	assert(!aurvy_cass_cpu_better(&a, &b, false));

	/* RT avoidance outranks everything below it */
	b.has_rt = true; b.load = 0; b.is_prev = true;
	assert(aurvy_cass_cpu_better(&a, &b, false));
	assert(!aurvy_cass_cpu_better(&b, &a, false));

	/* A CPU the task fits on beats a less loaded one it does not fit on */
	a = b = base; b.fits = false; b.load = 0;
	assert(aurvy_cass_cpu_better(&a, &b, false));

	/* Lower load relative to capacity, even on a sleepier CPU */
	a = b = base; a.load = 3; a.exit_lat = 900;
	assert(aurvy_cass_cpu_better(&a, &b, false));
	assert(!aurvy_cass_cpu_better(&b, &a, false));

	/* Shallowest idle state; a busy CPU (UINT_MAX) loses to any idle one */
	a = b = base; a.exit_lat = 1; b.is_prev = true;
	assert(aurvy_cass_cpu_better(&a, &b, false));
	b.exit_lat = 0xffffffffU; a.exit_lat = 900;
	assert(aurvy_cass_cpu_better(&a, &b, false));

	/* prev_cpu: decides within a cluster, and for boosted or sync tasks */
	a = b = base; a.is_prev = true;
	assert(aurvy_cass_cpu_better(&a, &b, false));
	assert(!aurvy_cass_cpu_better(&b, &a, false));
	b.cap_orig = 1024;
	assert(aurvy_cass_cpu_better(&a, &b, true));
	assert(!aurvy_cass_cpu_better(&b, &a, true));

	/* ... but a tiny task does not stay on a big CPU for its cache */
	a = b = base; b.is_prev = true; b.cap_orig = 1024;
	assert(aurvy_cass_cpu_better(&a, &b, false));
	assert(!aurvy_cass_cpu_better(&b, &a, false));

	/* Last resort: boosted or sync -> big cluster, tiny -> little cluster */
	a = b = base; a.cap_orig = 1024;
	assert(aurvy_cass_cpu_better(&a, &b, true));
	assert(!aurvy_cass_cpu_better(&a, &b, false));
	assert(aurvy_cass_cpu_better(&b, &a, false));
	printf("ok 9 - aurvy_cass_cpu_better_test\n");
}

static void test_readaround_pages(void)
{
	/* 128 KiB is 32 pages of 4 KiB; 0 keeps the device setting (1 MiB here) */
	assert(aurvy_readaround_pages(128, 4, 256) == 32U);
	assert(aurvy_readaround_pages(0, 4, 256) == 256U);
	/* Never more than the device setting, never less than the missing page */
	assert(aurvy_readaround_pages(1024, 4, 32) == 32U);
	assert(aurvy_readaround_pages(1, 4, 256) == 1U);
	/* 64 KiB pages */
	assert(aurvy_readaround_pages(128, 64, 16) == 2U);
	printf("ok 10 - aurvy_readaround_pages_test\n");
}

int main(void)
{
	printf("TAP version 14\n1..10\n");
	test_touch_boost_math();
	test_charge_hysteresis();
	test_wakelock_protection();
	test_cool_charge_clamp();
	test_sleep_drain_rate();
	test_charge_current_needs_write();
	test_touch_wants_big_cluster();
	test_devfreq_boost_khz();
	test_cass_cpu_better();
	test_readaround_pages();
	printf("PASS: all AURVY host logic unit tests succeeded.\n");
	return 0;
}
