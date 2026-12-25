/* SPDX-License-Identifier: (BSD-3-Clause OR GPL-2.0) */
/*
 * tcp_bbr3_compat.h - In-tree Android 12 GKI 5.10 compatibility layer for
 * Google's TCP BBRv3 congestion control (net/ipv4/tcp_bbr3.c).
 *
 * Preserves Android 12 GKI 2.0 KMI (zero changes to struct inet_connection_sock,
 * struct tcp_sock, struct rate_sample, or struct tcp_congestion_ops) by storing
 * a pointer to the ~200-byte struct bbr in icsk_ca_priv (104 bytes).
 */
#ifndef _NET_IPV4_TCP_BBR3_COMPAT_H
#define _NET_IPV4_TCP_BBR3_COMPAT_H

#include <linux/kernel.h>
#include <linux/bitops.h>
#include <linux/random.h>
#include <linux/prandom.h>
#include <net/tcp.h>
#include <net/inet_connection_sock.h>

/* --- Exact capabilities verified for Android 12 GKI 5.10.272 --- */
#define HAVE_PRANDOM_U32_MAX			1
#define HAVE_TCP_STAMP_US_DELTA			1
#define HAVE_TCP_ECN_OK				1
#define HAVE_TCP_CONG_NEEDS_ECN			1
#define HAVE___TCP_SEND_ACK			1
#define HAVE_RATE_SAMPLE_LOSSES			1
#define HAVE_RATE_SAMPLE_PRIOR_IN_FLIGHT	1
#define HAVE_TCP_SOCK_DELIVERED_CE		1
#define HAVE_TCP_SOCK_TCP_CLOCK_CACHE		1
#define HAVE_TCP_SOCK_IS_SACK_RENEG		1
#define HAVE_TCP_SOCK_LOST			1
#define HAVE_TCP_SOCK_LOST_OUT			1
#define HAVE_TCP_SOCK_PRIOR_CWND		1

struct bbr;	/* defined in tcp_bbr3.c */

/*
 * struct bbr for BBRv3 is ~200 bytes; icsk_ca_priv is 104 bytes on 5.10 GKI.
 * Keep a pointer in icsk_ca_priv and kzalloc() the state block in bbr_init();
 * bbr_release() frees it.
 */
static inline struct bbr **bbr_ca_slot(struct sock *sk)
{
	return (struct bbr **)inet_csk_ca(sk);
}

static inline struct bbr *bbr_ca(const struct sock *sk)
{
	return *(struct bbr **)inet_csk_ca(sk);
}

/* snd_cwnd accessors (introduced in mainline 5.15) */
static inline u32 tcp_snd_cwnd(const struct tcp_sock *tp)
{
	return tp->snd_cwnd;
}

static inline void tcp_snd_cwnd_set(struct tcp_sock *tp, u32 val)
{
	tp->snd_cwnd = val;
}

/* get_random_u32_below() (introduced in mainline 6.2) */
#define get_random_u32_below(x)		prandom_u32_max(x)

/* Misc macros */
#ifndef __bpf_kfunc
#define __bpf_kfunc
#endif

#ifndef GSO_LEGACY_MAX_SIZE
#define GSO_LEGACY_MAX_SIZE		65536
#endif

#ifndef BITS_PER_TYPE
#define BITS_PER_TYPE(type)		(sizeof(type) * BITS_PER_BYTE)
#endif

#ifndef TCP_ECN_LOW
#define TCP_ECN_LOW			0
#endif

#ifndef CA_EVENT_TLP_RECOVERY
#define CA_EVENT_TLP_RECOVERY		8
#endif

/* struct rate_sample accessors for 5.10 */
#define bbr_rs_lost(rs)			((rs)->losses)
#define bbr_rs_tx_in_flight(rs)		((rs)->prior_in_flight)
#define bbr_rs_is_acking_tlp(rs)	(false)
#define bbr_rs_is_ece(rs)		(false)
#define bbr_rs_delivered_ce(rs)		(0)

/* struct tcp_sock accessors for 5.10 */
#define bbr_tp_delivered_ce(tp)		((tp)->delivered_ce)
#define bbr_tcp_clock_ns(tp)		((tp)->tcp_clock_cache)
#define bbr_is_sack_reneg(tp)		((tp)->is_sack_reneg)
#define bbr_tp_lost(tp)			((tp)->lost)
#define bbr_tlp_orig_data_app_limited(tp) (false)
#define bbr_init_prior_cwnd(tp)		((tp)->prior_cwnd)

/* PLB (Protective Load Balancing; mainline 6.2+) no-op stubs */
struct tcp_plb_state {
	u32	pause_until;
};

static inline void tcp_plb_update_state(const struct sock *sk,
					struct tcp_plb_state *plb,
					const int cong_ratio)
{
}

static inline void tcp_plb_check_rehash(struct sock *sk,
					struct tcp_plb_state *plb)
{
}

static inline void tcp_plb_update_state_upon_rto(struct sock *sk,
						 struct tcp_plb_state *plb)
{
}

#define bbr_sysctl_tcp_plb_enabled(net)	(false)

static inline bool bbr_skb_tx_in_flight_is_suspicious(u32 pcount,
						     u32 sacked_out,
						     u32 tx_in_flight)
{
	return tx_in_flight > pcount + sacked_out;
}

enum tcp_bbr_phase {
	BBR_PHASE_STARTUP,
	BBR_PHASE_DRAIN,
	BBR_PHASE_PROBE_BW_UP,
	BBR_PHASE_PROBE_BW_DOWN,
	BBR_PHASE_PROBE_BW_CRUISE,
	BBR_PHASE_PROBE_BW_REFILL,
	BBR_PHASE_PROBE_RTT,
	BBR_PHASE_INVALID,
};

/* DCTCP-style ECE ACK update */
static inline void bbr_ece_ack_cwr(struct sock *sk, u32 ce_state)
{
	struct tcp_sock *tp = tcp_sk(sk);

	if (ce_state == 1)
		tp->ecn_flags |= TCP_ECN_DEMAND_CWR;
	else
		tp->ecn_flags &= ~TCP_ECN_DEMAND_CWR;
}

static inline void bbr_ece_ack_update(struct sock *sk, enum tcp_ca_event evt,
				      u32 *prior_rcv_nxt, u32 *ce_state)
{
	u32 new_ce_state = (evt == CA_EVENT_ECN_IS_CE) ? 1 : 0;

	if (*ce_state != new_ce_state) {
		if (inet_csk(sk)->icsk_ack.pending & ICSK_ACK_TIMER) {
			bbr_ece_ack_cwr(sk, *ce_state);
			__tcp_send_ack(sk, *prior_rcv_nxt);
		}
		inet_csk(sk)->icsk_ack.pending |= ICSK_ACK_NOW;
	}
	*prior_rcv_nxt = tcp_sk(sk)->rcv_nxt;
	*ce_state = new_ce_state;
	bbr_ece_ack_cwr(sk, new_ce_state);
}

#endif /* _NET_IPV4_TCP_BBR3_COMPAT_H */
