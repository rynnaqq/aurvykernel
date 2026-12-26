/* SPDX-License-Identifier: GPL-2.0 */
/*
 * AURVY Kernel shared definitions and pure state-machine helpers.
 *
 * Keeping pure math and state-transition helpers here allows both the
 * runtime kernel drivers and the KUnit test suite to execute and verify
 * the exact same logic.
 */
#ifndef _LINUX_AURVY_H
#define _LINUX_AURVY_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/math64.h>
#include <linux/string.h>
#endif

#define AURVY_KERNEL_NAME		"AurvyKernelGoBrrrr"
#define AURVY_KMI_GENERATION		"android12-5.10"

#define AURVY_TOUCH_BOOST_MIN_MS	20U
#define AURVY_TOUCH_BOOST_MAX_MS	500U
#define AURVY_TOUCH_BOOST_MAX_PCT	85U

#define AURVY_CHARGE_STOP_MIN_PCT	50
#define AURVY_CHARGE_STOP_MAX_PCT	100
#define AURVY_CHARGE_BYPASS_MIN_LO	10
#define AURVY_CHARGE_BYPASS_MIN_HI	50
#define AURVY_CHARGE_BYPASS_HYST_PCT	2 /* recharge past the floor before pausing */
#define AURVY_CHARGE_TEMP_HYST_DECIDEG	20 /* 2.0 C hysteresis */
#define AURVY_CHARGE_CURR_MIN_UA	500000 /* 500 mA safe slow-charge floor */

/**
 * aurvy_calc_boost_freq - Compute bounded CPU frequency floor for touch boost.
 * @min_freq: Policy minimum frequency (kHz).
 * @max_freq: Policy maximum frequency (kHz).
 * @pct: Requested boost percentage of the frequency span (clamped to 0..85%).
 *
 * Returns a frequency floor in kHz strictly within [min_freq, max_freq].
 * Clamping pct to <=85% prevents slamming peak voltage rails during simple
 * scrolling/gestures while still providing immediate ramp responsiveness.
 */
static inline unsigned int aurvy_calc_boost_freq(unsigned int min_freq,
						 unsigned int max_freq,
						 unsigned int pct)
{
	u64 span;

	if (max_freq <= min_freq || pct == 0)
		return min_freq;

	if (pct > AURVY_TOUCH_BOOST_MAX_PCT)
		pct = AURVY_TOUCH_BOOST_MAX_PCT;

	span = (u64)(max_freq - min_freq);
	return min_freq + (unsigned int)div_u64(span * pct, 100);
}

/**
 * aurvy_calc_thermal_boost_pct - Taper touch boost percentage under thermal load.
 * @base_pct: Configured boost percentage (clamped to 0..85%).
 * @temp_mc: Current hardware sensor temperature in millidegrees C.
 * @warm_mc: Temperature (mC) where thermal tapering begins.
 * @hot_mc: Temperature (mC) where synthetic touch boost pauses completely.
 * @is_big_cluster: True for highest-capacity performance cluster.
 *
 * Sheds big-cluster touch boost first (linearly to 0% by @hot_mc) so sustained
 * gaming threads keep thermal headroom, while gently tapering the little
 * cluster down to 50% of @base_pct before pausing at @hot_mc.
 */
static inline unsigned int aurvy_calc_thermal_boost_pct(unsigned int base_pct,
							int temp_mc,
							int warm_mc,
							int hot_mc,
							bool is_big_cluster)
{
	u64 span, above;

	if (base_pct == 0)
		return 0;

	if (base_pct > AURVY_TOUCH_BOOST_MAX_PCT)
		base_pct = AURVY_TOUCH_BOOST_MAX_PCT;

	if (warm_mc <= 0 || hot_mc <= warm_mc || temp_mc < warm_mc)
		return base_pct;

	if (temp_mc >= hot_mc)
		return 0;

	span = (u64)(hot_mc - warm_mc);
	above = (u64)(temp_mc - warm_mc);

	if (is_big_cluster)
		return (unsigned int)div_u64((u64)base_pct * (span - above), span);

	/* Little cluster tapers gently from base_pct down to base_pct / 2 */
	return base_pct - (unsigned int)div_u64((u64)base_pct * above, span * 2);
}

/**
 * aurvy_touch_wants_big_cluster - Does this touch justify boosting big cores?
 * @abs_dx: Distance moved on X since touch-down.
 * @abs_dy: Distance moved on Y since touch-down.
 * @active_fingers: Fingers on the screen.
 * @since_prev_ms: Gap between the last two touch-downs (0 if there is none).
 * @move_thresh_px: Swipe/scroll threshold.
 * @rapid_ms: Rapid-tap threshold.
 *
 * Multi-touch, a swipe or rapid taps want the big cluster. A single light tap
 * is served by the little cluster alone.
 */
static inline bool aurvy_touch_wants_big_cluster(int abs_dx, int abs_dy,
						 unsigned int active_fingers,
						 u64 since_prev_ms,
						 unsigned int move_thresh_px,
						 unsigned int rapid_ms)
{
	return active_fingers >= 2 ||
	       (u64)abs_dx + abs_dy >= move_thresh_px ||
	       (since_prev_ms > 0 && since_prev_ms <= rapid_ms);
}

/**
 * aurvy_calc_devfreq_boost_khz - Compute a devfreq boost floor for PM QoS.
 * @min_hz: Lowest device frequency (Hz).
 * @max_hz: Highest device frequency (Hz).
 * @pct: Requested percentage of the frequency span (clamped to 0..85%).
 *
 * Returns kHz, the unit devfreq expects in DEV_PM_QOS_MIN_FREQUENCY, or 0 (no
 * floor) when there is nothing to boost.
 */
static inline unsigned int aurvy_calc_devfreq_boost_khz(unsigned long min_hz,
							unsigned long max_hz,
							unsigned int pct)
{
	if (max_hz <= min_hz || pct == 0)
		return 0;

	if (pct > AURVY_TOUCH_BOOST_MAX_PCT)
		pct = AURVY_TOUCH_BOOST_MAX_PCT;

	return (unsigned int)div_u64(min_hz + div_u64((u64)(max_hz - min_hz) * pct, 100),
				     1000);
}

/**
 * struct aurvy_cass_cand - One CPU considered for a waking task.
 * @load: Sixteenths of the CPU's current capacity in use with the task on it.
 * @exit_lat: Idle exit latency in us, UINT_MAX when the CPU is busy.
 * @cap_orig: CPU capacity without thermal, RT or IRQ pressure.
 * @has_rt: Real-time tasks are runnable there.
 * @fits: The task fits, given the CPU's capacity and the task's uclamp.
 * @is_prev: The task last ran there.
 */
struct aurvy_cass_cand {
	unsigned int load;
	unsigned int exit_lat;
	unsigned int cap_orig;
	bool has_rt;
	bool fits;
	bool is_prev;
};

/**
 * aurvy_cass_cpu_better - Is @a a strictly better CPU than @b for this task?
 * @a: Candidate CPU.
 * @b: Best CPU so far.
 * @prefer_big: The task is boosted or woken synchronously.
 */
static inline bool aurvy_cass_cpu_better(const struct aurvy_cass_cand *a,
					 const struct aurvy_cass_cand *b,
					 bool prefer_big)
{
	if (a->has_rt != b->has_rt)
		return !a->has_rt;
	if (a->fits != b->fits)
		return a->fits;
	if (a->load != b->load)
		return a->load < b->load;
	if (a->exit_lat != b->exit_lat)
		return a->exit_lat < b->exit_lat;
	/* A small task that landed on a big CPU must not stay there for its cache. */
	if (!prefer_big && a->cap_orig != b->cap_orig)
		return a->cap_orig < b->cap_orig;
	if (a->is_prev != b->is_prev)
		return a->is_prev;

	return a->cap_orig > b->cap_orig;
}

#ifdef __KERNEL__
/**
 * struct aurvy_cass_stats - Who placed each fair-class wakeup.
 * @selected: CASS.
 * @rvh_fair: The android_rvh_select_task_rq_fair vendor hook.
 * @rvh_feec: The android_rvh_find_energy_efficient_cpu vendor hook.
 * @fallback: The stock scheduler (CASS off or no allowed CPU).
 */
struct aurvy_cass_stats {
	unsigned long selected;
	unsigned long rvh_fair;
	unsigned long rvh_feec;
	unsigned long fallback;
};

extern unsigned int sysctl_sched_cass;
void aurvy_cass_read_stats(struct aurvy_cass_stats *sum);
#endif

/**
 * aurvy_charge_eval_state_v2 - Evaluate charging limit, bypass & thermal guard.
 * @enabled: Whether user enabled charging limit control.
 * @bypass: Gaming bypass / battery-idle mode (pause charging while plugged in).
 * @bypass_min_pct: Emergency battery % safety floor during bypass (10..50%).
 * @capacity: Current battery state-of-charge (0..100%).
 * @temp_decideg: Current battery temperature in tenths of degC (e.g. 350 = 35.0C).
 * @stop_pct: Charge cutoff percentage (clamped to 50..100%).
 * @resume_pct: Charge resume percentage (clamped strictly below stop_pct).
 * @max_temp_decideg: Thermal charging safety limit in tenths of degC (e.g. 450).
 * @currently_limited: Whether charging is currently paused/limited.
 *
 * Returns true if charging should be limited/paused, false if normal charging
 * should be allowed.
 */
static inline bool aurvy_charge_eval_state_v2(bool enabled,
					      bool bypass,
					      int bypass_min_pct,
					      int capacity,
					      int temp_decideg,
					      int stop_pct,
					      int resume_pct,
					      int max_temp_decideg,
					      bool currently_limited)
{
	/* Thermal protection always takes precedence over capacity state. */
	if (enabled && max_temp_decideg > 0) {
		if (temp_decideg >= max_temp_decideg)
			return true;
		if (currently_limited &&
		    temp_decideg > max_temp_decideg - AURVY_CHARGE_TEMP_HYST_DECIDEG)
			return true;
	}

	if (bypass) {
		/* Never allow bypass to drain the battery below the safety floor. */
		bypass_min_pct = clamp(bypass_min_pct,
				       AURVY_CHARGE_BYPASS_MIN_LO,
				       AURVY_CHARGE_BYPASS_MIN_HI);
		if (!currently_limited)
			bypass_min_pct += AURVY_CHARGE_BYPASS_HYST_PCT;
		return capacity > bypass_min_pct;
	}

	if (!enabled)
		return false;

	stop_pct = clamp(stop_pct, AURVY_CHARGE_STOP_MIN_PCT,
			 AURVY_CHARGE_STOP_MAX_PCT);
	resume_pct = clamp(resume_pct, 10, stop_pct - 1);

	if (capacity >= stop_pct)
		return true;

	if (currently_limited && capacity > resume_pct)
		return true;

	return false;
}

static inline bool aurvy_charge_eval_state(bool enabled,
					   int capacity,
					   int temp_decideg,
					   int stop_pct,
					   int resume_pct,
					   int max_temp_decideg,
					   bool currently_limited)
{
	return aurvy_charge_eval_state_v2(enabled, false, 15, capacity,
					  temp_decideg, stop_pct, resume_pct,
					  max_temp_decideg, currently_limited);
}

/**
 * aurvy_clamp_charge_current_ua - Clamp an opt-in slow/cool charge current cap.
 * @requested_ua: Requested max charge current in microamps (<=0 disables cap).
 * @hw_max_ua: Hardware/stock max charge current reported by the charger IC.
 *
 * Returns 0 if the cap is disabled or @hw_max_ua is unknown/invalid.
 * Otherwise returns a safe cap strictly <= @hw_max_ua (never overclocking
 * charger current) and >= AURVY_CHARGE_CURR_MIN_UA (when hardware allows).
 */
static inline int aurvy_clamp_charge_current_ua(int requested_ua, int hw_max_ua)
{
	if (requested_ua <= 0 || hw_max_ua <= 0)
		return 0;

	if (hw_max_ua <= AURVY_CHARGE_CURR_MIN_UA)
		return hw_max_ua;

	return clamp(requested_ua, AURVY_CHARGE_CURR_MIN_UA, hw_max_ua);
}

/**
 * aurvy_charge_current_needs_write - Decide whether to (re)write the cap.
 * @cur_ua: Limit the charger reports now.
 * @target_ua: Clamped cap to enforce (<=0 means no cap).
 * @applied_ua: Cap last written by AURVY (0 if none).
 *
 * A limit below the last cap we wrote is vendor thermal throttling and is never
 * raised, not even when the user raises the cap; the new cap applies once the
 * throttling ends.
 */
static inline bool aurvy_charge_current_needs_write(int cur_ua, int target_ua,
						    int applied_ua)
{
	if (target_ua <= 0)
		return false;

	return cur_ua > target_ua ||
	       (applied_ua > 0 && applied_ua != target_ua && cur_ua >= applied_ua);
}

/**
 * aurvy_calc_drain_rate_x100 - Compute standby battery drain in 0.01 %/hr units.
 * @delta_pct: Battery percentage lost during sleep (<=0 returns 0).
 * @duration_sec: Sleep duration in seconds (0 returns 0 safely).
 *
 * Example: 1% lost over 7200s (2h) -> returns 50 (representing 0.50 %/hr).
 */
static inline unsigned int aurvy_calc_drain_rate_x100(int delta_pct,
						      u64 duration_sec)
{
	u64 rate;

	if (delta_pct <= 0 || duration_sec == 0)
		return 0;

	if (delta_pct > 100000)
		delta_pct = 100000;

	rate = div64_u64((u64)delta_pct * 360000ULL, duration_sec);
	if (rate > 100000000ULL)
		rate = 100000000ULL;

	return (unsigned int)rate;
}

static inline bool aurvy_strcasestr(const char *haystack, const char *needle)
{
	size_t i;

	if (!haystack || !needle || !needle[0])
		return false;

	for (; *haystack; haystack++) {
		for (i = 0; needle[i]; i++) {
			unsigned char h = (unsigned char)haystack[i];
			unsigned char n = (unsigned char)needle[i];

			if (!h)
				return false;
			if (h >= 'A' && h <= 'Z')
				h = (unsigned char)(h + ('a' - 'A'));
			if (n >= 'A' && n <= 'Z')
				n = (unsigned char)(n + ('a' - 'A'));
			if (h != n)
				break;
		}
		if (!needle[i])
			return true;
	}

	return false;
}

/**
 * aurvy_wl_is_protected - Protect essential system wakeup sources from blocking.
 * @name: Wakeup source name.
 *
 * Returns true if blocking @name could break alarms, incoming calls, modem,
 * display pipeline, power button, storage flush, or charging safety.
 */
static inline bool aurvy_wl_is_protected(const char *name)
{
	static const char *const protected_tokens[] = {
		"alarm",
		"powermanagerservice",
		"keyevents",
		"power-key",
		"power_key",
		"autosleep",
		"eventpoll",
		"suspend_backoff",
		"mtk_charger",
		"battery",
		"charger",
		"usb",
		"ccci",
		"ccmni",
		"modem",
		"ril",
		"rtc",
		"ufs",
		"mmc",
		"disp_",
		"cmdq",
		NULL,
	};
	int i;

	if (!name || !name[0])
		return true;

	for (i = 0; protected_tokens[i]; i++) {
		if (aurvy_strcasestr(name, protected_tokens[i]))
			return true;
	}

	return false;
}

#endif /* _LINUX_AURVY_H */
