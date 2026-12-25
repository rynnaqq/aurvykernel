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
	printf("ok 2 - aurvy_charge_hysteresis_test\n");
}

int main(void)
{
	printf("TAP version 14\n1..2\n");
	test_touch_boost_math();
	test_charge_hysteresis();
	printf("PASS: all AURVY host logic unit tests succeeded.\n");
	return 0;
}
