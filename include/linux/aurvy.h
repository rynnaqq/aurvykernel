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
#endif

#define AURVY_KERNEL_NAME		"AurvyKernelGoBrrrr"
#define AURVY_KMI_GENERATION		"android12-5.10"

#define AURVY_TOUCH_BOOST_MIN_MS	20U
#define AURVY_TOUCH_BOOST_MAX_MS	500U
#define AURVY_TOUCH_BOOST_MAX_PCT	85U

#define AURVY_CHARGE_STOP_MIN_PCT	50
#define AURVY_CHARGE_STOP_MAX_PCT	100
#define AURVY_CHARGE_TEMP_HYST_DECIDEG	20 /* 2.0 C hysteresis */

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
 * aurvy_charge_eval_state - Evaluate charging limit & thermal safety hysteresis.
 * @enabled: Whether user enabled charging limit control.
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
static inline bool aurvy_charge_eval_state(bool enabled,
					   int capacity,
					   int temp_decideg,
					   int stop_pct,
					   int resume_pct,
					   int max_temp_decideg,
					   bool currently_limited)
{
	if (!enabled)
		return false;

	stop_pct = clamp(stop_pct, AURVY_CHARGE_STOP_MIN_PCT,
			 AURVY_CHARGE_STOP_MAX_PCT);
	resume_pct = clamp(resume_pct, 10, stop_pct - 1);

	/* Thermal protection always takes precedence over capacity state. */
	if (max_temp_decideg > 0) {
		if (temp_decideg >= max_temp_decideg)
			return true;
		if (currently_limited &&
		    temp_decideg > max_temp_decideg - AURVY_CHARGE_TEMP_HYST_DECIDEG)
			return true;
	}

	if (capacity >= stop_pct)
		return true;

	if (currently_limited && capacity > resume_pct)
		return true;

	return false;
}

#endif /* _LINUX_AURVY_H */
