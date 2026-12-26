// SPDX-License-Identifier: GPL-2.0
/*
 * Capacity-aware wakeup placement, after the idea of Sultan Alsawaf's Capacity
 * Aware Superset Scheduler (CASS): compare CPUs by how busy each would be
 * relative to its own capacity, then break ties by idle depth, cache affinity
 * and cluster.
 *
 * Included by fair.c. Android vendor hooks always decide first; CASS only
 * places the wakeups they leave open. On the X6882 that is mostly while the
 * system is overutilized, when MediaTek's scheduler.ko declines to choose.
 */
#include <linux/aurvy.h>

unsigned int sysctl_sched_cass __read_mostly = 1;

static DEFINE_PER_CPU(struct aurvy_cass_stats, cass_stats);

#define cass_count(event)	this_cpu_inc(cass_stats.event)

void aurvy_cass_read_stats(struct aurvy_cass_stats *sum)
{
	int cpu;

	memset(sum, 0, sizeof(*sum));
	for_each_possible_cpu(cpu) {
		const struct aurvy_cass_stats *s = per_cpu_ptr(&cass_stats, cpu);

		sum->selected += READ_ONCE(s->selected);
		sum->rvh_fair += READ_ONCE(s->rvh_fair);
		sum->rvh_feec += READ_ONCE(s->rvh_feec);
		sum->fallback += READ_ONCE(s->fallback);
	}
}

/*
 * Pick a CPU for the waking task @p, or return -1 to leave it to the stock
 * path. The caller has synced @p's load average.
 */
static int cass_select_cpu(struct task_struct *p, int prev_cpu, int sync)
{
	unsigned long uc_min = uclamp_eff_value(p, UCLAMP_MIN);
	unsigned long uc_max = uclamp_eff_value(p, UCLAMP_MAX);
	unsigned long task_util = task_util_est(p);
	struct aurvy_cass_cand cand, best;
	int cpu, best_cpu = -1;

	if (!READ_ONCE(sysctl_sched_cass))
		goto out;

	rcu_read_lock();	/* for idle_get_state() */
	for_each_cpu_and(cpu, p->cpus_ptr, cpu_active_mask) {
		unsigned long other_util = cpu_util_without(cpu, p);
		struct rq *rq = cpu_rq(cpu);

		cand.has_rt = rq->rt.rt_nr_running;
		/* uclamp describes the task alone; the CPU needs room for all. */
		cand.fits = util_fits_cpu(task_util, uc_min, uc_max, cpu) &&
			    fits_capacity(other_util + min(task_util, uc_max),
					  capacity_of(cpu));
		/*
		 * Coarse steps on purpose: load averages are noisy, and tiny
		 * tasks must tie here so that they can stay on little CPUs.
		 */
		cand.load = (other_util + task_util) * 16 / capacity_of(cpu);
		cand.exit_lat = UINT_MAX;
		if (available_idle_cpu(cpu)) {
			struct cpuidle_state *idle = idle_get_state(rq);

			cand.exit_lat = idle ? idle->exit_latency : 0;
		}
		cand.is_prev = cpu == prev_cpu;
		cand.cap_orig = capacity_orig_of(cpu);

		if (best_cpu < 0 ||
		    aurvy_cass_cpu_better(&cand, &best, sync || uc_min)) {
			best = cand;
			best_cpu = cpu;
		}
	}
	rcu_read_unlock();
out:
	if (best_cpu >= 0)
		cass_count(selected);
	else
		cass_count(fallback);

	return best_cpu;
}
