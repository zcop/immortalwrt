/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Internal split unit for yt921x.c
 *
 * Copyright (c) 2025 David Yang
 * Copyright (c) 2026 zcop <hongson.hn@gmail.com>
 */

#include <linux/iopoll.h>

#include "yt921x_internal.h"

#define YT921X_SCHED_FLOW_NUM \
	(YT921X_QOS_SCHED_UCAST_FLOWS + YT921X_QOS_SCHED_MCAST_FLOWS)

u32 yt921x_tbf_token_to_rate_kbps(u32 token, unsigned int slot_ns, u8 token_level)
{
	u64 rate_bps;
	int exp;

	if (!token || !slot_ns)
		return 0;

	/* From yt9215rb rate_tran_reg2usr() in BPS mode:
	 * rate = token * 1e9 * 2^(2 * token_level - 11) / slot_ns.
	 */
	exp = 2 * (int)token_level - 11;
	if (exp >= 0)
		rate_bps = div_u64((u64)token * 1000000000ULL << exp, slot_ns);
	else
		rate_bps = div64_u64((u64)token * 1000000000ULL,
				     (u64)slot_ns << -exp);

	return DIV_ROUND_CLOSEST_ULL(rate_bps, 1000);
}

u64 yt921x_tbf_token_to_burst_bytes(u32 token, u8 token_level)
{
	/* From yt9215rb shaping defaults:
	 * token = burst << (14 - 2 * token_level) >> 16
	 * => burst = token << (2 * token_level + 2).
	 */
	return (u64)token << (2 * (u8)token_level + 2);
}

static void yt921x_publish_stats64(struct yt921x_port *pp)
{
	struct rtnl_link_stats64 snapshot = {};
	struct rtnl_link_stats64 *stats = &snapshot;
	const struct yt921x_mib *mib = &pp->mib;
	unsigned long flags;
	u64 rx_fcs_bytes;
	u64 tx_fcs_bytes;

	stats->rx_length_errors = mib->rx_undersize_errors +
				  mib->rx_oversize_errors +
				  mib->rx_fragment_errors;
	/* stats->rx_over_errors */
	stats->rx_crc_errors = mib->rx_crc_errors;
	stats->rx_frame_errors = mib->rx_alignment_errors;
	/* stats->rx_fifo_errors */
	/* stats->rx_missed_errors */

	stats->tx_aborted_errors = mib->tx_aborted_errors;
	/* stats->tx_carrier_errors */
	/* stats->tx_fifo_errors */
	/* stats->tx_heartbeat_errors */
	stats->tx_window_errors = mib->tx_late_collisions;

	stats->rx_packets = pp->rx_frames;
	stats->tx_packets = pp->tx_frames;
	rx_fcs_bytes = ETH_FCS_LEN * stats->rx_packets;
	tx_fcs_bytes = ETH_FCS_LEN * stats->tx_packets;
	stats->rx_bytes = mib->rx_good_bytes;
	if (stats->rx_bytes >= rx_fcs_bytes)
		stats->rx_bytes -= rx_fcs_bytes;
	stats->tx_bytes = mib->tx_good_bytes;
	if (stats->tx_bytes >= tx_fcs_bytes)
		stats->tx_bytes -= tx_fcs_bytes;
	stats->rx_errors = stats->rx_length_errors +
			   stats->rx_crc_errors + stats->rx_frame_errors;
	stats->tx_errors = stats->tx_aborted_errors +
			   mib->tx_undersize_errors + stats->tx_window_errors;
	stats->rx_dropped = mib->rx_dropped;
	/* stats->tx_dropped */
	stats->multicast = mib->rx_multicast;
	stats->collisions = mib->tx_collisions;

	spin_lock_irqsave(&pp->stats_lock, flags);
	pp->stats64 = snapshot;
	spin_unlock_irqrestore(&pp->stats_lock, flags);
}

static int yt921x_read_mib64(struct yt921x_priv *priv, u32 reg, u64 *valp)
{
	u32 lo;
	u32 hi;
	u32 lo2;
	u32 hi2;
	int res;

	res = yt921x_reg_read(priv, reg, &lo);
	if (res)
		return res;
	res = yt921x_reg_read(priv, reg + 4, &hi);
	if (res)
		return res;
	res = yt921x_reg_read(priv, reg, &lo2);
	if (res)
		return res;

	if (lo2 < lo) {
		res = yt921x_reg_read(priv, reg + 4, &hi2);
		if (res)
			return res;
		if (hi2 != hi && hi2 != hi + 1)
			return -EIO;
		hi = hi2;
	}

	*valp = ((u64)hi << 32) | lo2;
	return 0;
}

/* Read and handle overflow of 32bit MIBs. MIB buffer must be zeroed before. */
int yt921x_read_mib(struct yt921x_priv *priv, int port)
{
	struct yt921x_port *pp = &priv->ports[port];
	struct device *dev = yt921x_dev(priv);
	struct yt921x_mib *mib = &pp->mib;
	int res = 0;

	for (size_t i = 0; i < yt921x_mib_descs_count; i++) {
		const struct yt921x_mib_desc *desc = &yt921x_mib_descs[i];
		u32 reg = YT921X_MIBn_DATA0(port) + desc->offset;
		u64 *valp = &((u64 *)mib)[i];
		u32 val0;
		u64 val;

		if (desc->size <= 1) {
			u64 old_val = *valp;

			res = yt921x_reg_read(priv, reg, &val0);
			if (res)
				break;

			val = (old_val & ~(u64)U32_MAX) | val0;
			if (val < old_val)
				val += 1ull << 32;
		} else {
			res = yt921x_read_mib64(priv, reg, &val);
			if (res)
				break;
		}

		WRITE_ONCE(*valp, val);
	}

	pp->rx_frames = mib->rx_64byte + mib->rx_65_127byte +
			mib->rx_128_255byte + mib->rx_256_511byte +
			mib->rx_512_1023byte + mib->rx_1024_1518byte +
			mib->rx_jumbo;
	pp->tx_frames = mib->tx_64byte + mib->tx_65_127byte +
			mib->tx_128_255byte + mib->tx_256_511byte +
			mib->tx_512_1023byte + mib->tx_1024_1518byte +
			mib->tx_jumbo;

	if (res)
		dev_err(dev, "Failed to %s port %d: %i\n", "read stats for",
			port, res);
	else
		yt921x_publish_stats64(pp);
	return res;
}

void yt921x_poll_mib(struct work_struct *work)
{
	struct yt921x_port *pp = container_of_const(work, struct yt921x_port,
						    mib_read.work);
	struct yt921x_priv *priv = pp->priv;
	unsigned long delay = YT921X_STATS_INTERVAL_JIFFIES;
	int port = pp->index;
	int res;

	mutex_lock(&priv->reg_lock);
	res = yt921x_read_mib(priv, port);
	mutex_unlock(&priv->reg_lock);
	if (res)
		delay *= 4;

	if (READ_ONCE(pp->port_up))
		schedule_delayed_work(&pp->mib_read, delay);
}

static const char *const yt921x_qos_stat_names[] = {
	"qos_uc_qid_p0", "qos_uc_qid_p1", "qos_uc_qid_p2", "qos_uc_qid_p3",
	"qos_uc_qid_p4", "qos_uc_qid_p5", "qos_uc_qid_p6", "qos_uc_qid_p7",
	"qos_mc_qid_p0", "qos_mc_qid_p1", "qos_mc_qid_p2", "qos_mc_qid_p3",
	"qos_mc_qid_p4", "qos_mc_qid_p5", "qos_mc_qid_p6", "qos_mc_qid_p7",
	"qos_sp_mask",
	"qos_dwrr_uc_en",
	"qos_dwrr_mc_en",
	"qos_ptbf_en",
	"qos_ptbf_rate_kbps",
	"qos_ptbf_burst_b",
	"qos_qtbf_en_mask",
	"qos_qtbf_rate_q0", "qos_qtbf_rate_q1", "qos_qtbf_rate_q2", "qos_qtbf_rate_q3",
	"qos_qtbf_rate_q4", "qos_qtbf_rate_q5", "qos_qtbf_rate_q6", "qos_qtbf_rate_q7",
	"qos_qtbf_burst_q0", "qos_qtbf_burst_q1", "qos_qtbf_burst_q2", "qos_qtbf_burst_q3",
	"qos_qtbf_burst_q4", "qos_qtbf_burst_q5", "qos_qtbf_burst_q6", "qos_qtbf_burst_q7",
	"qos_policer_en",
	"qos_policer_rate_kbps",
	"qos_policer_burst_b",
	"qos_policer_rate_pps",
	"qos_policer_burst_pkts",
};

static const char *const yt921x_diag_stat_names[] = {
	"drv_err_reg_io",
	"drv_err_reg_timeout",
	"drv_err_acl_parse",
	"drv_err_acl_commit",
	"drv_err_vlan_cfg",
	"drv_err_qos_cfg",
	"drv_err_stp_cfg",
	"drv_latch_stage",
	"drv_latch_err_code",
	"drv_latch_err_line",
	"drv_latch_err_port",
	"drv_latch_jiffies",
	"drv_latch_detail0",
	"drv_latch_detail1",
	"drv_latch_cookie",
};

static void
yt921x_qos_sched_state(struct yt921x_priv *priv, int port, u32 *sp_mask,
		       unsigned int *uc_dwrr, unsigned int *mc_dwrr)
{
	u8 prio[YT921X_SCHED_FLOW_NUM];
	u8 group_count[YT921X_QOS_SCHED_FLOWS_PER_PORT] = { 0 };
	unsigned int min_prio = YT921X_QOS_SCHED_FLOWS_PER_PORT;
	unsigned int i;
	u32 word;
	int res;

	*sp_mask = 0;
	*uc_dwrr = 0;
	*mc_dwrr = 0;

	if (port < 0 || port >= YT921X_QOS_SCHED_PORTS)
		return;

	/* UC and MC flows share the same hardware priority groups. Refuse to
	 * publish a partial precedence view if any flow is unreadable or has
	 * an invalid/split C/E priority.
	 */
	for (i = 0; i < YT921X_SCHED_FLOW_NUM; i++) {
		bool mcast = i >= YT921X_QOS_SCHED_UCAST_FLOWS;
		u8 qid = mcast ? i - YT921X_QOS_SCHED_UCAST_FLOWS : i;
		u32 idx = YT921X_QOS_QUEUE_FLOW_INDEX(port, qid, mcast);
		u8 c_prio;
		u8 e_prio;

		res = yt921x_reg_read(priv, YT921X_QOS_SCHED_FLOWn(idx), &word);
		if (res)
			goto zero;

		c_prio = FIELD_GET(YT921X_QOS_SCHED_FLOW_CPRIO_M, word);
		e_prio = FIELD_GET(YT921X_QOS_SCHED_FLOW_EPRIO_M, word);
		if (c_prio != e_prio ||
		    c_prio >= YT921X_QOS_SCHED_FLOWS_PER_PORT)
			goto zero;

		prio[i] = c_prio;
		group_count[c_prio]++;
		if (c_prio < min_prio)
			min_prio = c_prio;
	}

	/* Shared groups use DWRR; any UC queue above the lowest group has
	 * strict precedence over it, regardless of how many UC queues share
	 * its own group.
	 */
	for (i = 0; i < YT921X_QOS_SCHED_UCAST_FLOWS; i++) {
		if (group_count[prio[i]] > 1)
			(*uc_dwrr)++;
		if (prio[i] > min_prio)
			*sp_mask |= BIT(i);
	}

	for (i = YT921X_QOS_SCHED_UCAST_FLOWS; i < YT921X_SCHED_FLOW_NUM; i++) {
		if (group_count[prio[i]] > 1)
			(*mc_dwrr)++;
	}

	return;

zero:
	*sp_mask = 0;
	*uc_dwrr = 0;
	*mc_dwrr = 0;
}

static void yt921x_qos_telemetry_fill(struct yt921x_priv *priv, int port, u64 *data)
{
	u32 ucast = 0;
	u32 mcast = 0;
	u32 sp_mask = 0;
	unsigned int uc_dwrr = 0;
	unsigned int mc_dwrr = 0;
	u32 port_ctrl = 0;
	u32 port_ebs_eir = 0;
	u64 *queue_en_mask;
	size_t j = 0;
	u64 rate_kbps;
	int qid;
	int res;

	res = yt921x_reg_read(priv, YT921X_QOS_QUEUE_MAP_UCASTn(port), &ucast);
	if (res)
		ucast = 0;
	res = yt921x_reg_read(priv, YT921X_QOS_QUEUE_MAP_MCASTn(port), &mcast);
	if (res)
		mcast = 0;

	for (qid = 0; qid < YT921X_PRIO_NUM; qid++)
		data[j++] = (ucast & YT921X_QOS_UCAST_QMAP_PRIO_M(qid)) >>
			    YT921X_QOS_UCAST_QMAP_PRIO_SHIFT(qid);

	for (qid = 0; qid < YT921X_PRIO_NUM; qid++)
		data[j++] = (mcast & YT921X_QOS_MCAST_QMAP_PRIO_M(qid)) >>
			    YT921X_QOS_MCAST_QMAP_PRIO_SHIFT(qid);

	yt921x_qos_sched_state(priv, port, &sp_mask, &uc_dwrr, &mc_dwrr);
	data[j++] = sp_mask;
	data[j++] = uc_dwrr;
	data[j++] = mc_dwrr;

	if (port >= 0 && port < YT921X_PSCH_SHP_PORTS) {
		res = yt921x_reg_read(priv, YT921X_PSCH_SHPn_CTRL(port), &port_ctrl);
		if (res)
			port_ctrl = 0;
		res = yt921x_reg_read(priv, YT921X_PSCH_SHPn_EBS_EIR(port), &port_ebs_eir);
		if (res)
			port_ebs_eir = 0;
	}

	data[j++] = !!(port_ctrl & YT921X_PSCH_SHP_EN);
	data[j++] = yt921x_tbf_token_to_rate_kbps(
		FIELD_GET(YT921X_PSCH_SHP_EIR_M, port_ebs_eir),
		priv->port_shape_slot_ns,
		FIELD_GET(YT921X_PSCH_SHP_TOKEN_LEVEL_M, port_ctrl));
	data[j++] = yt921x_tbf_token_to_burst_bytes(
		FIELD_GET(YT921X_PSCH_SHP_EBS_M, port_ebs_eir),
		FIELD_GET(YT921X_PSCH_SHP_TOKEN_LEVEL_M, port_ctrl));

	queue_en_mask = &data[j++];
	*queue_en_mask = 0;
	for (qid = 0; qid < YT921X_QSCH_SHP_QUEUES; qid++) {
		u32 idx = 0;
		u32 w0 = 0;
		u32 w2 = 0;

		data[j + qid] = 0;
		data[j + YT921X_QSCH_SHP_QUEUES + qid] = 0;

		if (port < 0 || port >= YT921X_QSCH_SHP_PORTS)
			continue;

		idx = YT921X_QOS_QUEUE_FLOW_INDEX(port, qid, false);

		res = yt921x_reg_read(priv, YT921X_QSCH_SHP_WORD2(idx), &w2);
		if (res || !(w2 & YT921X_QSCH_SHP_C_SHAPER_EN))
			continue;

		*queue_en_mask |= BIT(qid);

		res = yt921x_reg_read(priv, YT921X_QSCH_SHP_WORD0(idx), &w0);
		if (res)
			continue;

		data[j + qid] = yt921x_tbf_token_to_rate_kbps(
			FIELD_GET(YT921X_QSCH_SHP_CIR_M, w0),
			priv->queue_shape_slot_ns,
			FIELD_GET(YT921X_QSCH_SHP_TOKEN_LEVEL_M, w2));
		data[j + YT921X_QSCH_SHP_QUEUES + qid] =
			yt921x_tbf_token_to_burst_bytes(
				FIELD_GET(YT921X_QSCH_SHP_CBS_M, w0),
				FIELD_GET(YT921X_QSCH_SHP_TOKEN_LEVEL_M, w2));
	}

	j += YT921X_QSCH_SHP_QUEUES;
	j += YT921X_QSCH_SHP_QUEUES;

	data[j++] = !!(priv->policer_ports & BIT(port));
	rate_kbps = DIV_ROUND_UP_ULL(priv->policer_rate_bytes_per_sec[port] * 8, 1000);
	data[j++] = rate_kbps;
	data[j++] = priv->policer_burst[port];
	data[j++] = priv->policer_pps[port];
	data[j++] = priv->policer_burst_pkt[port];
}

static void yt921x_diag_telemetry_fill(struct yt921x_priv *priv, u64 *data)
{
	size_t j = 0;

	data[j++] = atomic64_read(&priv->telemetry.reg_io_errors);
	data[j++] = atomic64_read(&priv->telemetry.reg_poll_timeouts);
	data[j++] = atomic64_read(&priv->telemetry.acl_parse_errors);
	data[j++] = atomic64_read(&priv->telemetry.acl_commit_errors);
	data[j++] = atomic64_read(&priv->telemetry.vlan_config_errors);
	data[j++] = atomic64_read(&priv->telemetry.qos_config_errors);
	data[j++] = atomic64_read(&priv->telemetry.stp_config_errors);

	data[j++] = READ_ONCE(priv->telemetry.last_err_stage);
	data[j++] = READ_ONCE(priv->telemetry.last_err_code);
	data[j++] = READ_ONCE(priv->telemetry.last_err_line);
	data[j++] = READ_ONCE(priv->telemetry.last_err_port);
	data[j++] = READ_ONCE(priv->telemetry.last_err_jiffies);
	data[j++] = READ_ONCE(priv->telemetry.last_err_detail0);
	data[j++] = READ_ONCE(priv->telemetry.last_err_detail1);
	data[j++] = READ_ONCE(priv->telemetry.last_err_cookie);
}

void
yt921x_dsa_get_strings(struct dsa_switch *ds, int port, u32 stringset,
		       uint8_t *data)
{
	if (stringset != ETH_SS_STATS)
		return;

	for (size_t i = 0; i < yt921x_mib_descs_count; i++) {
		const struct yt921x_mib_desc *desc = &yt921x_mib_descs[i];

		if (desc->name)
			ethtool_puts(&data, desc->name);
	}

	for (size_t i = 0; i < ARRAY_SIZE(yt921x_qos_stat_names); i++)
		ethtool_puts(&data, yt921x_qos_stat_names[i]);

	for (size_t i = 0; i < ARRAY_SIZE(yt921x_diag_stat_names); i++)
		ethtool_puts(&data, yt921x_diag_stat_names[i]);
}

void
yt921x_dsa_get_ethtool_stats(struct dsa_switch *ds, int port, uint64_t *data)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct yt921x_port *pp = &priv->ports[port];
	struct yt921x_mib *mib = &pp->mib;
	size_t j;

	mutex_lock(&priv->reg_lock);
	yt921x_read_mib(priv, port);

	j = 0;
	for (size_t i = 0; i < yt921x_mib_descs_count; i++) {
		const struct yt921x_mib_desc *desc = &yt921x_mib_descs[i];

		if (!desc->name)
			continue;

		data[j] = ((u64 *)mib)[i];
		j++;
	}

	yt921x_qos_telemetry_fill(priv, port, &data[j]);
	j += ARRAY_SIZE(yt921x_qos_stat_names);
	yt921x_diag_telemetry_fill(priv, &data[j]);
	j += ARRAY_SIZE(yt921x_diag_stat_names);
	mutex_unlock(&priv->reg_lock);
}

int yt921x_dsa_get_sset_count(struct dsa_switch *ds, int port, int sset)
{
	int cnt = 0;

	if (sset != ETH_SS_STATS)
		return 0;

	for (size_t i = 0; i < yt921x_mib_descs_count; i++) {
		const struct yt921x_mib_desc *desc = &yt921x_mib_descs[i];

		if (desc->name)
			cnt++;
	}

	cnt += ARRAY_SIZE(yt921x_qos_stat_names);
	cnt += ARRAY_SIZE(yt921x_diag_stat_names);

	return cnt;
}

void
yt921x_dsa_get_eth_mac_stats(struct dsa_switch *ds, int port,
			     struct ethtool_eth_mac_stats *mac_stats)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct yt921x_port *pp = &priv->ports[port];
	struct yt921x_mib *mib = &pp->mib;

	mutex_lock(&priv->reg_lock);
	yt921x_read_mib(priv, port);

	mac_stats->FramesTransmittedOK = pp->tx_frames;
	mac_stats->SingleCollisionFrames = mib->tx_single_collisions;
	mac_stats->MultipleCollisionFrames = mib->tx_multiple_collisions;
	mac_stats->FramesReceivedOK = pp->rx_frames;
	mac_stats->FrameCheckSequenceErrors = mib->rx_crc_errors;
	mac_stats->AlignmentErrors = mib->rx_alignment_errors;
	mac_stats->OctetsTransmittedOK = mib->tx_good_bytes;
	mac_stats->FramesWithDeferredXmissions = mib->tx_deferred;
	mac_stats->LateCollisions = mib->tx_late_collisions;
	mac_stats->FramesAbortedDueToXSColls = mib->tx_aborted_errors;
	/* mac_stats->FramesLostDueToIntMACXmitError */
	/* mac_stats->CarrierSenseErrors */
	mac_stats->OctetsReceivedOK = mib->rx_good_bytes;
	/* mac_stats->FramesLostDueToIntMACRcvError */
	mac_stats->MulticastFramesXmittedOK = mib->tx_multicast;
	mac_stats->BroadcastFramesXmittedOK = mib->tx_broadcast;
	/* mac_stats->FramesWithExcessiveDeferral */
	mac_stats->MulticastFramesReceivedOK = mib->rx_multicast;
	mac_stats->BroadcastFramesReceivedOK = mib->rx_broadcast;
	/* mac_stats->InRangeLengthErrors */
	/* mac_stats->OutOfRangeLengthField */
	mac_stats->FrameTooLongErrors = mib->rx_oversize_errors;
	mutex_unlock(&priv->reg_lock);
}

void
yt921x_dsa_get_eth_ctrl_stats(struct dsa_switch *ds, int port,
			      struct ethtool_eth_ctrl_stats *ctrl_stats)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct yt921x_port *pp = &priv->ports[port];
	struct yt921x_mib *mib = &pp->mib;

	mutex_lock(&priv->reg_lock);
	yt921x_read_mib(priv, port);

	ctrl_stats->MACControlFramesTransmitted = mib->tx_pause;
	ctrl_stats->MACControlFramesReceived = mib->rx_pause;
	/* ctrl_stats->UnsupportedOpcodesReceived */
	mutex_unlock(&priv->reg_lock);
}

static const struct ethtool_rmon_hist_range yt921x_rmon_ranges[] = {
	{ 0, 64 },
	{ 65, 127 },
	{ 128, 255 },
	{ 256, 511 },
	{ 512, 1023 },
	{ 1024, 1518 },
	{ 1519, YT921X_FRAME_SIZE_MAX },
	{}
};

void
yt921x_dsa_get_rmon_stats(struct dsa_switch *ds, int port,
			  struct ethtool_rmon_stats *rmon_stats,
			  const struct ethtool_rmon_hist_range **ranges)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct yt921x_port *pp = &priv->ports[port];
	struct yt921x_mib *mib = &pp->mib;

	mutex_lock(&priv->reg_lock);
	yt921x_read_mib(priv, port);

	*ranges = yt921x_rmon_ranges;

	rmon_stats->undersize_pkts = mib->rx_undersize_errors;
	rmon_stats->oversize_pkts = mib->rx_oversize_errors;
	rmon_stats->fragments = mib->rx_fragment_errors;
	/* rmon_stats->jabbers */

	rmon_stats->hist[0] = mib->rx_64byte;
	rmon_stats->hist[1] = mib->rx_65_127byte;
	rmon_stats->hist[2] = mib->rx_128_255byte;
	rmon_stats->hist[3] = mib->rx_256_511byte;
	rmon_stats->hist[4] = mib->rx_512_1023byte;
	rmon_stats->hist[5] = mib->rx_1024_1518byte;
	rmon_stats->hist[6] = mib->rx_jumbo;

	rmon_stats->hist_tx[0] = mib->tx_64byte;
	rmon_stats->hist_tx[1] = mib->tx_65_127byte;
	rmon_stats->hist_tx[2] = mib->tx_128_255byte;
	rmon_stats->hist_tx[3] = mib->tx_256_511byte;
	rmon_stats->hist_tx[4] = mib->tx_512_1023byte;
	rmon_stats->hist_tx[5] = mib->tx_1024_1518byte;
	rmon_stats->hist_tx[6] = mib->tx_jumbo;
	mutex_unlock(&priv->reg_lock);
}

void
yt921x_dsa_get_stats64(struct dsa_switch *ds, int port,
		       struct rtnl_link_stats64 *stats)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct yt921x_port *pp = &priv->ports[port];
	unsigned long flags;

	spin_lock_irqsave(&pp->stats_lock, flags);
	*stats = pp->stats64;
	spin_unlock_irqrestore(&pp->stats_lock, flags);
}

void
yt921x_dsa_get_pause_stats(struct dsa_switch *ds, int port,
			   struct ethtool_pause_stats *pause_stats)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct yt921x_port *pp = &priv->ports[port];
	struct yt921x_mib *mib = &pp->mib;

	mutex_lock(&priv->reg_lock);
	yt921x_read_mib(priv, port);

	pause_stats->tx_pause_frames = mib->tx_pause;
	pause_stats->rx_pause_frames = mib->rx_pause;
	mutex_unlock(&priv->reg_lock);
}

static int
yt921x_set_eee(struct yt921x_priv *priv, int port, struct ethtool_keee *e)
{
	/* Poor datasheet for EEE operations; don't ask if you are confused */

	bool enable = e->eee_enabled;
	u16 new_mask;
	int res;

	/* Enable / disable global EEE */
	new_mask = priv->eee_ports_mask;
	new_mask &= ~BIT(port);
	new_mask |= !enable ? 0 : BIT(port);

	if (!!new_mask != !!priv->eee_ports_mask) {
		res = yt921x_reg_toggle_bits(priv, YT921X_PON_STRAP_FUNC,
					     YT921X_PON_STRAP_EEE, !!new_mask);
		if (res)
			return res;
		res = yt921x_reg_toggle_bits(priv, YT921X_PON_STRAP_VAL,
					     YT921X_PON_STRAP_EEE, !!new_mask);
		if (res)
			return res;
	}

	/* Enable / disable port EEE */
	res = yt921x_reg_toggle_bits(priv, YT921X_EEE_CTRL,
				     YT921X_EEE_CTRL_ENn(port), enable);
	if (res)
		return res;
	res = yt921x_reg_toggle_bits(priv, YT921X_EEEn_VAL(port),
				     YT921X_EEE_VAL_DATA, enable);
	if (!res)
		priv->eee_ports_mask = new_mask;
	return res;
}

int
yt921x_dsa_set_mac_eee(struct dsa_switch *ds, int port, struct ethtool_keee *e)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct yt921x_reg_backup regs[] = {
		{ YT921X_PON_STRAP_FUNC }, { YT921X_PON_STRAP_VAL },
		{ YT921X_EEE_CTRL }, { YT921X_EEEn_VAL(port) },
	};
	int res;

	mutex_lock(&priv->reg_lock);
	res = yt921x_save_regs(priv, regs, ARRAY_SIZE(regs));
	if (!res) {
		res = yt921x_set_eee(priv, port, e);
		if (res)
			yt921x_restore_regs(priv, regs, ARRAY_SIZE(regs));
	}
	mutex_unlock(&priv->reg_lock);

	return res;
}

void
yt921x_dsa_get_wol(struct dsa_switch *ds, int port, struct ethtool_wolinfo *w)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	u32 ctrl;
	int res;

	w->supported = WAKE_MAGIC;
	w->wolopts = 0;

	if (!dsa_is_user_port(ds, port))
		return;

	mutex_lock(&priv->reg_lock);
	res = yt921x_reg_read(priv, YT921X_WOL_CTRL, &ctrl);
	mutex_unlock(&priv->reg_lock);
	if (res)
		return;

	if (ctrl & YT921X_WOL_CTRL_EN)
		w->wolopts |= WAKE_MAGIC;
}

int
yt921x_dsa_set_wol(struct dsa_switch *ds, int port, struct ethtool_wolinfo *w)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	u32 ctrl;
	int res;

	if (!dsa_is_user_port(ds, port))
		return -EOPNOTSUPP;

	if (w->wolopts & ~WAKE_MAGIC)
		return -EOPNOTSUPP;

	mutex_lock(&priv->reg_lock);
	res = yt921x_reg_read(priv, YT921X_WOL_CTRL, &ctrl);
	if (!res) {
		if (w->wolopts & WAKE_MAGIC) {
			ctrl |= YT921X_WOL_CTRL_EN;
			if (!FIELD_GET(YT921X_WOL_CTRL_ETHERTYPE_M, ctrl)) {
				/* Magic Packet EtherType */
				const u16 wol_ethertype = 0x0842;

				ctrl &= ~YT921X_WOL_CTRL_ETHERTYPE_M;
				ctrl |= YT921X_WOL_CTRL_ETHERTYPE(wol_ethertype);
			}
		} else {
			ctrl &= ~YT921X_WOL_CTRL_EN;
		}

		res = yt921x_reg_write(priv, YT921X_WOL_CTRL, ctrl);
	}
	mutex_unlock(&priv->reg_lock);

	return res;
}

int
yt921x_dsa_port_change_mtu(struct dsa_switch *ds, int port, int new_mtu)
{
	/* Only serves as packet filter, since the frame size is always set to
	 * maximum after reset
	 */

	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct dsa_port *dp = dsa_to_port(ds, port);
	int frame_size;
	int res;

	frame_size = new_mtu + ETH_HLEN + ETH_FCS_LEN;
	if (!priv->tag_8021q) {
		/* Standard DSA carries customer S+C tags on user ports and the
		 * raw secondary CPU link; only the tagged primary CPU link adds
		 * the private tag.
		 */
		frame_size += 2 * VLAN_HLEN;
		if (dsa_port_is_cpu(dp) &&
		    !yt921x_is_secondary_cpu_port(priv, port))
			frame_size += YT921X_TAG_LEN;
	} else if (dsa_port_is_cpu(dp)) {
		/* A QinQ control frame can carry both the private header and
		 * an in-band customer tag.
		 */
		frame_size += YT921X_TAG_LEN + (priv->qinq ? VLAN_HLEN : 0);
	} else if (priv->qinq) {
		/* User frames may carry a customer C-tag. The CPU allowance
		 * already covers the internal S+C pair.
		 */
		frame_size += VLAN_HLEN;
	}

	mutex_lock(&priv->reg_lock);
	if (!yt921x_police_mtu_ok(priv, port, frame_size - ETH_FCS_LEN)) {
		mutex_unlock(&priv->reg_lock);
		return -EBUSY;
	}
	res = yt921x_reg_update_bits(priv, YT921X_MACn_FRAME(port),
				     YT921X_MAC_FRAME_SIZE_M,
				     YT921X_MAC_FRAME_SIZE(frame_size));
	mutex_unlock(&priv->reg_lock);

	return res;
}

int yt921x_dsa_port_max_mtu(struct dsa_switch *ds, int port)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);

	/* Only called for user ports, exclude tag len here. Standard DSA must
	 * also reserve the customer S+C pair and the private primary-CPU tag.
	 */
	if (!priv->tag_8021q)
		return YT921X_FRAME_SIZE_MAX - ETH_HLEN - ETH_FCS_LEN -
		       2 * VLAN_HLEN - YT921X_TAG_LEN;

	return YT921X_FRAME_SIZE_MAX - ETH_HLEN - ETH_FCS_LEN - YT921X_TAG_LEN -
	       (priv->qinq ? VLAN_HLEN : 0);
}

static int yt921x_mtu_fetch(struct yt921x_priv *priv, int port)
{
	struct dsa_port *dp = dsa_to_port(&priv->ds, port);

	return dp->user ? READ_ONCE(dp->user->mtu) : ETH_DATA_LEN;
}

/* v * 2^e */
static u64 ldexpu64(u64 v, int e)
{
	return e >= 0 ? v << e : v >> -e;
}

/* slot (ns) * rate (/s) / 10^9 (ns/s) = 2^C * token * 4^unit */
static u64 rate2token(u64 rate, unsigned int slot_ns, int unit, int C)
{
	int e = 2 * unit + C + YT921X_TOKEN_RATE_C;

	return div_u64(ldexpu64(slot_ns * rate, -e), 1000000000);
}

static u64 token2rate(u32 token, unsigned int slot_ns, int unit, int C)
{
	int e = 2 * unit + C + YT921X_TOKEN_RATE_C;

	return div_u64(ldexpu64(mul_u32_u32(1000000000, token), e), slot_ns);
}

/* burst = 2^C * token * 4^unit */
static u32 burst2token(u64 burst, int unit, int C)
{
	return ldexpu64(burst, -(2 * unit + C));
}

static u64 token2burst(u32 token, int unit, int C)
{
	return ldexpu64(token, 2 * unit + C);
}

int
yt921x_meter_tfm(struct yt921x_priv *priv, int port, unsigned int slot_ns,
		 u64 rate, u64 burst, unsigned int flags,
		 u32 cir_max, u32 cbs_max, int unit_max,
		 struct yt921x_meter *meterp)
{
	const int C = flags & YT921X_METER_PKT_MODE ? YT921X_TOKEN_PKT_C :
		      YT921X_TOKEN_BYTE_C;
	struct device *dev = yt921x_dev(priv);
	struct yt921x_meter meter;
	u64 burst_est;
	u64 burst_sug;
	u64 burst_max;
	u64 rate_max;

	if (!slot_ns)
		return -EINVAL;
	if (rate > div_u64(U64_MAX, slot_ns))
		return -ERANGE;

	meter.unit = unit_max;
	rate_max = token2rate(cir_max, slot_ns, meter.unit, C);
	burst_max = token2burst(cbs_max, meter.unit, C);
	if (rate > rate_max || burst > burst_max)
		return -ERANGE;

	burst_est = div_u64(slot_ns * rate, 1000000000);
	burst_sug = burst_est;
	if (flags & YT921X_METER_PKT_MODE)
		burst_sug++;
	else
		burst_sug += ETH_HLEN + yt921x_mtu_fetch(priv, port) + ETH_FCS_LEN;
	if (burst_sug > burst)
		dev_warn(dev, "Consider burst at least %llu to match rate %llu\n",
			 burst_sug, rate);

	for (; meter.unit > 0; meter.unit--) {
		if (rate > (rate_max >> 2) || burst > (burst_max >> 2))
			break;
		rate_max >>= 2;
		burst_max >>= 2;
	}

	meter.cir = rate2token(rate, slot_ns, meter.unit, C);
	if (!meter.cir)
		meter.cir = 1;
	else if (WARN_ON(meter.cir > cir_max))
		meter.cir = cir_max;
	meter.cbs = burst2token(burst, meter.unit, C);
	if (!meter.cbs)
		meter.cbs = 1;
	else if (WARN_ON(meter.cbs > cbs_max))
		meter.cbs = cbs_max;

	meter.ebs = 0;
	if (!(flags & YT921X_METER_SINGLE_BUCKET)) {
		if (flags & YT921X_METER_PKT_MODE)
			burst_est++;
		else
			burst_est += YT921X_FRAME_SIZE_MAX;

		if (burst_est < burst) {
			u32 pbs = meter.cbs;

			meter.cbs = burst2token(burst_est, meter.unit, C);
			if (!meter.cbs)
				meter.cbs = 1;
			else if (meter.cbs > cbs_max)
				meter.cbs = cbs_max;

			if (pbs > meter.cbs)
				meter.ebs = pbs - meter.cbs;
		}
	}

	dev_dbg(dev,
		"slot %u ns, rate %llu, burst %llu -> unit %d, cir %u, cbs %u, ebs %u\n",
		slot_ns, rate, burst, meter.unit, meter.cir, meter.cbs, meter.ebs);

	*meterp = meter;
	return 0;
}

static bool yt921x_tbf_supported_port(struct dsa_switch *ds, int port)
{
	/* PSCH table has 5 entries and maps to MAC0..MAC4 on YT9215. */
	return dsa_is_user_port(ds, port) && port >= 0 &&
	       port < YT921X_PSCH_SHP_PORTS;
}

static bool yt921x_mqprio_supported_port(struct dsa_switch *ds, int port)
{
	return dsa_is_user_port(ds, port);
}

static int yt921x_tbf_rate_to_token(u64 rate_bytes_ps, unsigned int slot_ns,
				    u8 token_level, u32 *tokenp)
{
	u64 rate_bps;
	u64 token;
	int shift = -(2 * token_level + 4 + YT921X_TOKEN_RATE_C);
	u64 limit = shift > 0 ? U64_MAX >> shift : U64_MAX;

	if (!rate_bytes_ps || !slot_ns)
		return -EINVAL;

	if (rate_bytes_ps > U64_MAX / 8)
		return -EOPNOTSUPP;

	rate_bps = rate_bytes_ps * 8ULL;
	if (rate_bps > div_u64(limit, slot_ns))
		return -EOPNOTSUPP;

	token = rate2token(rate_bps, slot_ns, token_level, 4);
	if (!token || token > YT921X_PSCH_EIR_MAX)
		return -EOPNOTSUPP;

	*tokenp = token;
	return 0;
}

static int yt921x_tbf_burst_to_token(u32 max_size, u8 token_level, u32 *tokenp)
{
	u32 token;

	if (!max_size)
		return -EINVAL;

	token = burst2token(max_size, token_level, 2);
	if (!token || token > YT921X_PSCH_EBS_MAX)
		return -EOPNOTSUPP;

	*tokenp = token;
	return 0;
}

/* Use the finest common unit. A zero token at every level means we
 * cannot enforce the request, even with an otherwise valid burst.
 */
static int yt921x_tbf_tokens(u64 rate, u32 burst, unsigned int slot_ns,
			    u8 *level, u32 *cir, u32 *cbs)
{
	int res;

	for (*level = 0; *level <= 7; (*level)++) {
		res = yt921x_tbf_rate_to_token(rate, slot_ns, *level, cir);
		if (!res)
			res = yt921x_tbf_burst_to_token(burst, *level, cbs);
		if (res != -EOPNOTSUPP)
			return res;
	}
	return -EOPNOTSUPP;
}

static int yt921x_tbf_del(struct yt921x_priv *priv, int port)
{
	u32 old_ctrl;
	int res;

	res = yt921x_reg_read(priv, YT921X_PSCH_SHPn_CTRL(port), &old_ctrl);
	if (res)
		return res;

	/* Hard-clear both words to avoid stale EIR/EBS retention across
	 * qdisc teardown/recreate cycles.
	 */
	res = yt921x_reg_write(priv, YT921X_PSCH_SHPn_CTRL(port), 0);
	if (res)
		return res;

	res = yt921x_reg_write(priv, YT921X_PSCH_SHPn_EBS_EIR(port), 0);
	if (res)
		yt921x_reg_write(priv, YT921X_PSCH_SHPn_CTRL(port), old_ctrl);

	return res;
}

static int
yt921x_tbf_add(struct yt921x_priv *priv, int port, struct tc_tbf_qopt_offload *qopt)
{
	const struct tc_tbf_qopt_offload_replace_params *params = &qopt->replace_params;
	u8 token_level;
	u32 old_ctrl;
	u32 old_ebs_eir;
	u32 cir;
	u32 cbs;
	int res;

	res = yt921x_reg_read(priv, YT921X_PSCH_SHPn_CTRL(port), &old_ctrl);
	if (res)
		return res;
	res = yt921x_reg_read(priv, YT921X_PSCH_SHPn_EBS_EIR(port), &old_ebs_eir);
	if (res)
		return res;

	res = yt921x_tbf_tokens(params->rate.rate_bytes_ps, params->max_size,
				priv->port_shape_slot_ns, &token_level, &cir, &cbs);
	if (res)
		return res;

	/* Some chips only latch EBS/EIR while shaper is disabled.
	 * Use hard writes to avoid carrying stale state between qdisc sessions.
	 */
	res = yt921x_reg_write(priv, YT921X_PSCH_SHPn_CTRL(port), 0);
	if (res)
		return res;

	res = yt921x_reg_write(priv, YT921X_PSCH_SHPn_EBS_EIR(port),
			       YT921X_PSCH_SHP_EIR(cir) |
			       YT921X_PSCH_SHP_EBS(cbs));
	if (res) {
		yt921x_reg_write(priv, YT921X_PSCH_SHPn_CTRL(port), old_ctrl);
		return res;
	}

	res = yt921x_reg_write(priv, YT921X_PSCH_SHPn_CTRL(port),
			       YT921X_PSCH_SHP_EN |
			       YT921X_PSCH_SHP_TOKEN_LEVEL(token_level));
	if (res) {
		yt921x_reg_write(priv, YT921X_PSCH_SHPn_EBS_EIR(port), old_ebs_eir);
		yt921x_reg_write(priv, YT921X_PSCH_SHPn_CTRL(port), old_ctrl);
	}

	return res;
}

static int yt921x_qsch_queue_from_parent(u32 parent, u8 *qidp)
{
	u32 classid = parent;
	u32 qid;

	if (classid == TC_H_ROOT)
		return -EINVAL;

	qid = TC_H_MIN(classid);
	if (!qid || qid > YT921X_QSCH_SHP_QUEUES)
		return -EOPNOTSUPP;

	*qidp = qid - 1;
	return 0;
}

static int yt921x_qsch_flow_index(int port, u8 qid, u32 *idxp)
{
	if (port < 0 || port >= YT921X_QSCH_SHP_PORTS)
		return -ERANGE;
	if (qid >= YT921X_QSCH_SHP_QUEUES)
		return -ERANGE;

	*idxp = YT921X_QOS_QUEUE_FLOW_INDEX(port, qid, false);
	if (*idxp >= YT921X_QSCH_SHP_ENTRIES)
		return -ERANGE;

	return 0;
}

static int yt921x_qsch_slot_time_ensure(struct yt921x_priv *priv)
{
	u32 slot;
	int res;

	res = yt921x_reg_read(priv, YT921X_QSCH_SHP_SLOT_TIME, &slot);
	if (res)
		return res;

	if (FIELD_GET(YT921X_QSCH_SHP_SLOT_TIME_M, slot))
		return 0;

	return yt921x_reg_update_bits(priv, YT921X_QSCH_SHP_SLOT_TIME,
				      YT921X_QSCH_SHP_SLOT_TIME_M,
				      YT921X_QSCH_SHP_SLOT_TIME_VAL(
					      YT921X_QSCH_SLOT_TIME_DEFAULT));
}

static int yt921x_qsch_tbf_del(struct yt921x_priv *priv, int port, u8 qid)
{
	u32 old_meter;
	u32 old_w0;
	u32 old_w1;
	u32 old_w2;
	u32 idx;
	int res;

	res = yt921x_qsch_flow_index(port, qid, &idx);
	if (res)
		return res;

	res = yt921x_reg_read(priv, YT921X_QSCH_METER_WORD0(idx), &old_meter);
	if (res)
		return res;
	res = yt921x_reg_read(priv, YT921X_QSCH_SHP_WORD2(idx), &old_w2);
	if (res)
		return res;
	res = yt921x_reg_read(priv, YT921X_QSCH_SHP_WORD1(idx), &old_w1);
	if (res)
		return res;
	res = yt921x_reg_read(priv, YT921X_QSCH_SHP_WORD0(idx), &old_w0);
	if (res)
		return res;

	res = yt921x_reg_update_bits(priv, YT921X_QSCH_METER_WORD0(idx),
				     YT921X_QSCH_METER_TOKEN_M,
				     YT921X_QSCH_METER_TOKEN(
					     YT921X_QSCH_METER_TOKEN_DEFAULT));
	if (res)
		goto rollback;

	res = yt921x_reg_write(priv, YT921X_QSCH_SHP_WORD2(idx), 0);
	if (res)
		goto rollback;
	res = yt921x_reg_write(priv, YT921X_QSCH_SHP_WORD1(idx), 0);
	if (res)
		goto rollback;

	res = yt921x_reg_write(priv, YT921X_QSCH_SHP_WORD0(idx), 0);
	if (res)
		goto rollback;

	return 0;

rollback:
	yt921x_reg_write(priv, YT921X_QSCH_METER_WORD0(idx), old_meter);
	yt921x_reg_write(priv, YT921X_QSCH_SHP_WORD0(idx), old_w0);
	yt921x_reg_write(priv, YT921X_QSCH_SHP_WORD1(idx), old_w1);
	yt921x_reg_write(priv, YT921X_QSCH_SHP_WORD2(idx), old_w2);

	return res;
}

static int
yt921x_qsch_tbf_apply_raw(struct yt921x_priv *priv, int port, u8 qid,
			  u64 rate_bytes_ps, u32 burst_bytes)
{
	u8 token_level;
	u32 old_meter;
	u32 old_w0;
	u32 old_w1;
	u32 old_w2;
	u32 cir;
	u32 cbs;
	u32 idx;
	int res;

	res = yt921x_qsch_flow_index(port, qid, &idx);
	if (res)
		return res;

	res = yt921x_reg_read(priv, YT921X_QSCH_METER_WORD0(idx), &old_meter);
	if (res)
		return res;
	res = yt921x_reg_read(priv, YT921X_QSCH_SHP_WORD2(idx), &old_w2);
	if (res)
		return res;
	res = yt921x_reg_read(priv, YT921X_QSCH_SHP_WORD1(idx), &old_w1);
	if (res)
		return res;
	res = yt921x_reg_read(priv, YT921X_QSCH_SHP_WORD0(idx), &old_w0);
	if (res)
		return res;

	res = yt921x_qsch_slot_time_ensure(priv);
	if (res)
		return res;

	res = yt921x_tbf_tokens(rate_bytes_ps, burst_bytes, priv->queue_shape_slot_ns,
				&token_level, &cir, &cbs);
	if (res)
		return res;

	/* Single-rate TBF: keep both C/E gates enabled but zero the excess
	 * budget, otherwise EIR/EBS admits about twice the requested rate.
	 * Preserve the existing meter settings.
	 */
	res = yt921x_reg_write(priv, YT921X_QSCH_SHP_WORD2(idx), 0);
	if (res)
		goto rollback;
	res = yt921x_reg_write(priv, YT921X_QSCH_SHP_WORD1(idx), 0);
	if (res)
		goto rollback;
	res = yt921x_reg_write(priv, YT921X_QSCH_SHP_WORD0(idx),
			       YT921X_QSCH_SHP_CIR(cir) |
			       YT921X_QSCH_SHP_CBS(cbs));
	if (res)
		goto rollback;

	res = yt921x_reg_update_bits(priv, YT921X_QSCH_METER_WORD0(idx),
				     YT921X_QSCH_METER_TOKEN_M,
				     YT921X_QSCH_METER_TOKEN(
					     YT921X_QSCH_METER_TOKEN_DEFAULT));
	if (res)
		goto rollback;

	res = yt921x_reg_write(priv, YT921X_QSCH_SHP_WORD2(idx),
			       YT921X_QSCH_SHP_C_SHAPER_EN |
			       YT921X_QSCH_SHP_E_SHAPER_EN |
			       YT921X_QSCH_SHP_TOKEN_LEVEL(token_level));
	if (res)
		goto rollback;

	return 0;

rollback:
	yt921x_reg_write(priv, YT921X_QSCH_METER_WORD0(idx), old_meter);
	yt921x_reg_write(priv, YT921X_QSCH_SHP_WORD0(idx), old_w0);
	yt921x_reg_write(priv, YT921X_QSCH_SHP_WORD1(idx), old_w1);
	yt921x_reg_write(priv, YT921X_QSCH_SHP_WORD2(idx), old_w2);

	return res;
}

static int
yt921x_qsch_tbf_add(struct yt921x_priv *priv, int port, u8 qid,
		    struct tc_tbf_qopt_offload *qopt)
{
	const struct tc_tbf_qopt_offload_replace_params *params = &qopt->replace_params;

	return yt921x_qsch_tbf_apply_raw(priv, port, qid,
					 params->rate.rate_bytes_ps,
					 params->max_size);
}

int yt921x_trap_copp_default_apply(struct yt921x_priv *priv)
{
	unsigned long cpu_ports_mask = priv->cpu_ports_mask;
	u8 prio = YT921X_TRAP_COPP_DEFAULT_PRIO;
	u8 qid = YT921X_TRAP_COPP_DEFAULT_QID;
	int port;

	for_each_set_bit(port, &cpu_ports_mask, YT921X_PORT_NUM) {
		u32 ucast;
		u32 mcast;
		int res;

		res = yt921x_reg_read(priv, YT921X_QOS_QUEUE_MAP_UCASTn(port),
				      &ucast);
		if (res)
			return res;

		res = yt921x_reg_read(priv, YT921X_QOS_QUEUE_MAP_MCASTn(port),
				      &mcast);
		if (res)
			return res;

		ucast &= ~YT921X_QOS_UCAST_QMAP_PRIO_M(prio);
		ucast |= YT921X_QOS_UCAST_QMAP_PRIO(prio, qid);
		mcast &= ~YT921X_QOS_MCAST_QMAP_PRIO_M(prio);
		mcast |= YT921X_QOS_MCAST_QMAP_PRIO(prio, min_t(u8, qid, 3));

		res = yt921x_reg_write(priv, YT921X_QOS_QUEUE_MAP_UCASTn(port),
				       ucast);
		if (res)
			return res;

		res = yt921x_reg_write(priv, YT921X_QOS_QUEUE_MAP_MCASTn(port),
				       mcast);
		if (res)
			return res;

		/* Keep trap queue mapping, but do not install a default
		 * hardware queue shaper on CPU ports. This avoids capping
		 * CPU-bound dataplane traffic when dual-conduit is active.
		 */
		res = yt921x_qsch_tbf_del(priv, port, qid);
		if (res)
			return res;
	}

	return 0;
}

static int
yt921x_mqprio_build_prio_qid_map(struct tc_mqprio_qopt_offload *mqprio,
				 u8 map[YT921X_PRIO_NUM])
{
	u8 num_tc = mqprio->qopt.num_tc;
	int i;

	if (!num_tc) {
		for (i = 0; i < YT921X_PRIO_NUM; i++)
			map[i] = i;
		return 0;
	}

	if (num_tc > YT921X_PRIO_NUM || mqprio->preemptible_tcs)
		return -EOPNOTSUPP;
	for (i = 0; i < num_tc; i++) {
		if (mqprio->qopt.count[i] != 1 ||
		    mqprio->qopt.offset[i] >= YT921X_PRIO_NUM)
			return -EOPNOTSUPP;
		for (int j = 0; j < i; j++)
			if (mqprio->qopt.offset[i] == mqprio->qopt.offset[j])
				return -EINVAL;
	}

	for (i = 0; i <= TC_PRIO_MAX; i++) {
		u8 tc = mqprio->qopt.prio_tc_map[i];

		if (tc >= num_tc)
			return -EINVAL;
		if (i < YT921X_PRIO_NUM)
			map[i] = mqprio->qopt.offset[tc];
	}

	return 0;
}

static int
yt921x_mqprio_apply(struct yt921x_priv *priv, int port, const u8 map[YT921X_PRIO_NUM])
{
	u32 ucast;
	u32 mcast;
	int res;
	int i;

	res = yt921x_reg_read(priv, YT921X_QOS_QUEUE_MAP_UCASTn(port), &ucast);
	if (res)
		return res;

	res = yt921x_reg_read(priv, YT921X_QOS_QUEUE_MAP_MCASTn(port), &mcast);
	if (res)
		return res;

	for (i = 0; i < YT921X_PRIO_NUM; i++) {
		u32 qid = map[i] & GENMASK(2, 0);

		ucast &= ~YT921X_QOS_UCAST_QMAP_PRIO_M(i);
		ucast |= YT921X_QOS_UCAST_QMAP_PRIO(i, qid);

		/* Stock mcast map field is 2-bit wide; keep best-effort map. */
		mcast &= ~YT921X_QOS_MCAST_QMAP_PRIO_M(i);
		mcast |= YT921X_QOS_MCAST_QMAP_PRIO(i, min_t(u32, qid, 3));
	}

	res = yt921x_reg_write(priv, YT921X_QOS_QUEUE_MAP_UCASTn(port), ucast);
	if (res)
		return res;

	return yt921x_reg_write(priv, YT921X_QOS_QUEUE_MAP_MCASTn(port), mcast);
}

struct yt921x_sched_flow_plan {
	bool write;
	u8 priority;
	u16 weight;
};

struct yt921x_sched_plan {
	struct yt921x_sched_flow_plan flows[YT921X_SCHED_FLOW_NUM];
};

static unsigned int yt921x_sched_plan_flow_index(int port, unsigned int flow)
{
	bool mcast = flow >= YT921X_QOS_SCHED_UCAST_FLOWS;
	u8 qid = mcast ? flow - YT921X_QOS_SCHED_UCAST_FLOWS : flow;

	return YT921X_QOS_QUEUE_FLOW_INDEX(port, qid, mcast);
}

static int yt921x_sched_plan_validate(int port,
				      const struct yt921x_sched_plan *plan)
{
	unsigned int i;

	if (port < 0 || port >= YT921X_QOS_SCHED_PORTS)
		return -ERANGE;

	for (i = 0; i < YT921X_SCHED_FLOW_NUM; i++) {
		if (!plan->flows[i].write)
			continue;
		if (plan->flows[i].priority >= YT921X_QOS_SCHED_FLOWS_PER_PORT)
			return -ERANGE;
		if (!plan->flows[i].weight ||
		    plan->flows[i].weight > YT921X_QOS_SCHED_FLOW_WEIGHT_MAX)
			return -ERANGE;
	}

	return 0;
}

/* Plain mqprio and ETS teardown use one fair priority group: every UC and
 * MC flow gets priority 0, unit weight 1, and byte-based DWRR.
 */
static void yt921x_sched_plan_fair(struct yt921x_sched_plan *plan)
{
	unsigned int i;

	memset(plan, 0, sizeof(*plan));
	for (i = 0; i < YT921X_SCHED_FLOW_NUM; i++) {
		plan->flows[i].write = true;
		plan->flows[i].priority = 0;
		plan->flows[i].weight = 1;
	}
}

static u32 yt921x_qos_flush_read(struct yt921x_priv *priv, int *errp)
{
	u32 status = 0;
	int res;

	res = yt921x_reg_read(priv, YT921X_QOS_FLUSH_CFG, &status);
	if (res)
		*errp = res;

	return status;
}

static int yt921x_qos_flush_wait(struct yt921x_priv *priv)
{
	u32 status = 0;
	int err = 0;
	int res;

	res = read_poll_timeout(yt921x_qos_flush_read, status,
				err || (status & YT921X_QOS_FLUSH_DONE),
				YT921X_QOS_FLUSH_POLL_US,
				YT921X_QOS_FLUSH_TIMEOUT_US, false,
				priv, &err);
	if (err)
		return err;
	if (res)
		return res;
	if (!(status & YT921X_QOS_FLUSH_DONE))
		return -ETIMEDOUT;

	return 0;
}

struct yt921x_sched_flow_state {
	unsigned int plan_idx;
	u32 flow_idx;
	u32 flow_old;
	u32 enq_old;
	bool priority_change;
};

struct yt921x_sched_group_state {
	u8 priority;
	u32 c_old;
	u32 e_old;
};

static int yt921x_port_sched_apply(struct yt921x_priv *priv, int port,
				   const struct yt921x_sched_plan *plan)
{
	struct yt921x_sched_flow_state flows[YT921X_SCHED_FLOW_NUM];
	struct yt921x_sched_group_state groups[YT921X_QOS_SCHED_FLOWS_PER_PORT];
	unsigned int nflows = 0;
	unsigned int ngroups = 0;
	int first_err;
	unsigned int i;
	unsigned int j;
	int res;

	res = yt921x_sched_plan_validate(port, plan);
	if (res)
		return res;

	memset(flows, 0, sizeof(flows));
	memset(groups, 0, sizeof(groups));

	/* Snapshot every word this transaction may change before the first
	 * write. A failed snapshot leaves the hardware untouched.
	 */
	for (i = 0; i < YT921X_SCHED_FLOW_NUM; i++) {
		struct yt921x_sched_flow_state *st;

		if (!plan->flows[i].write)
			continue;

		st = &flows[nflows];
		st->plan_idx = i;
		st->flow_idx = yt921x_sched_plan_flow_index(port, i);

		res = yt921x_reg_read(priv,
				      YT921X_QOS_SCHED_FLOWn(st->flow_idx),
				      &st->flow_old);
		if (res)
			return res;
		res = yt921x_reg_read(priv,
				      YT921X_QOS_ENQ_DISn(st->flow_idx),
				      &st->enq_old);
		if (res)
			return res;

		st->priority_change =
			FIELD_GET(YT921X_QOS_SCHED_FLOW_CPRIO_M,
				  st->flow_old) != plan->flows[i].priority ||
			FIELD_GET(YT921X_QOS_SCHED_FLOW_EPRIO_M,
				  st->flow_old) != plan->flows[i].priority;
		nflows++;
	}

	for (i = 0; i < nflows; i++) {
		u8 prio = plan->flows[flows[i].plan_idx].priority;
		u32 idx = YT921X_QOS_SCHED_GROUP_INDEX(port, prio);

		for (j = 0; j < ngroups; j++) {
			if (groups[j].priority == prio)
				break;
		}
		if (j < ngroups)
			continue;

		groups[ngroups].priority = prio;
		res = yt921x_reg_read(priv,
				      YT921X_QOS_SCHED_GROUP_UNIT_Cn(idx),
				      &groups[ngroups].c_old);
		if (res)
			return res;
		res = yt921x_reg_read(priv,
				      YT921X_QOS_SCHED_GROUP_UNIT_En(idx),
				      &groups[ngroups].e_old);
		if (res)
			return res;
		ngroups++;
	}

	/* Keep group updates in priority order so the transaction is
	 * deterministic regardless of which queue reported a priority first.
	 */
	for (i = 1; i < ngroups; i++) {
		struct yt921x_sched_group_state tmp = groups[i];

		for (j = i; j > 0 && groups[j - 1].priority > tmp.priority; j--)
			groups[j] = groups[j - 1];
		groups[j] = tmp;
	}

	/* Vendor order: disable enqueue, flush changed priorities, then
	 * rewrite the flow and group-unit words.
	 */
	for (i = 0; i < nflows; i++) {
		res = yt921x_reg_write(priv,
				       YT921X_QOS_ENQ_DISn(flows[i].flow_idx),
				       flows[i].enq_old | YT921X_QOS_ENQ_DIS_BIT);
		if (res) {
			first_err = res;
			goto restore;
		}
	}

	for (i = 0; i < nflows; i++) {
		if (!flows[i].priority_change)
			continue;

		res = yt921x_reg_write(priv, YT921X_QOS_FLUSH_CFG,
				       YT921X_QOS_FLUSH_REQ |
				       YT921X_QOS_FLUSH_QID(flows[i].flow_idx));
		if (!res)
			res = yt921x_qos_flush_wait(priv);
		if (res) {
			first_err = res;
			goto restore;
		}
	}

	for (i = 0; i < nflows; i++) {
		const struct yt921x_sched_flow_plan *fp;
		u32 word;

		fp = &plan->flows[flows[i].plan_idx];
		word = flows[i].flow_old &
		       ~YT921X_QOS_SCHED_FLOW_PRIO_WEIGHT_M;
		word |= YT921X_QOS_SCHED_FLOW_EWEIGHT(fp->weight) |
			YT921X_QOS_SCHED_FLOW_CWEIGHT(fp->weight) |
			YT921X_QOS_SCHED_FLOW_EPRIO(fp->priority) |
			YT921X_QOS_SCHED_FLOW_CPRIO(fp->priority);

		res = yt921x_reg_write(priv,
				       YT921X_QOS_SCHED_FLOWn(flows[i].flow_idx),
				       word);
		if (res) {
			first_err = res;
			goto restore;
		}
	}

	/* Affected groups run byte-based DWRR. Group units are shared, so an
	 * MC flow with the same priority sees the unit change even though its
	 * own priority/weight word is preserved.
	 */
	for (i = 0; i < ngroups; i++) {
		u32 idx = YT921X_QOS_SCHED_GROUP_INDEX(port,
						       groups[i].priority);

		res = yt921x_reg_write(priv,
				       YT921X_QOS_SCHED_GROUP_UNIT_Cn(idx),
				       groups[i].c_old &
				       ~YT921X_QOS_SCHED_GROUP_UNIT_M);
		if (!res)
			res = yt921x_reg_write(priv,
					       YT921X_QOS_SCHED_GROUP_UNIT_En(idx),
					       groups[i].e_old &
					       ~YT921X_QOS_SCHED_GROUP_UNIT_M);
		if (res) {
			first_err = res;
			goto restore;
		}
	}

	for (i = 0; i < nflows; i++) {
		res = yt921x_reg_write(priv,
				       YT921X_QOS_ENQ_DISn(flows[i].flow_idx),
				       flows[i].enq_old);
		if (res) {
			first_err = res;
			goto restore;
		}
	}

	return 0;

restore:
	/* A failed enqueue restore may have left earlier queues live, so
	 * re-quiesce every target before touching any word again.
	 */
	for (i = 0; i < nflows; i++)
		yt921x_reg_write(priv, YT921X_QOS_ENQ_DISn(flows[i].flow_idx),
				 flows[i].enq_old | YT921X_QOS_ENQ_DIS_BIT);

	/* Drain queues whose priority was changed while they are still
	 * quiesced; FLUSH is a command and is re-issued for cleanup rather
	 * than restored as register state.
	 */
	for (i = 0; i < nflows; i++) {
		if (!flows[i].priority_change)
			continue;

		if (yt921x_reg_write(priv, YT921X_QOS_FLUSH_CFG,
				     YT921X_QOS_FLUSH_REQ |
				     YT921X_QOS_FLUSH_QID(flows[i].flow_idx)))
			continue;
		yt921x_qos_flush_wait(priv);
	}

	for (i = 0; i < nflows; i++)
		yt921x_reg_write(priv, YT921X_QOS_SCHED_FLOWn(flows[i].flow_idx),
				 flows[i].flow_old);
	for (i = 0; i < ngroups; i++) {
		u32 idx = YT921X_QOS_SCHED_GROUP_INDEX(port,
						       groups[i].priority);

		yt921x_reg_write(priv, YT921X_QOS_SCHED_GROUP_UNIT_Cn(idx),
				 groups[i].c_old);
		yt921x_reg_write(priv, YT921X_QOS_SCHED_GROUP_UNIT_En(idx),
				 groups[i].e_old);
	}
	for (i = 0; i < nflows; i++)
		yt921x_reg_write(priv, YT921X_QOS_ENQ_DISn(flows[i].flow_idx),
				 flows[i].enq_old);

	return first_err;
}

static int yt921x_mqprio_sched_apply(struct yt921x_priv *priv, int port)
{
	struct yt921x_sched_plan plan;

	yt921x_sched_plan_fair(&plan);
	return yt921x_port_sched_apply(priv, port, &plan);
}

static int yt921x_ets_supported_port(struct dsa_switch *ds, int port)
{
	return dsa_is_user_port(ds, port) &&
	       port < YT921X_QOS_SCHED_PORTS;
}

static int
yt921x_ets_band_weight(const struct tc_ets_qopt_offload_replace_params *p,
		       int band, u32 *weight)
{
	u32 quanta = p->quanta[band];
	u32 wb = p->weights[band];

	if (!quanta && !wb) {
		*weight = 0;
		return 0;
	}

	/* Prefer quanta when present, fall back to weights. */
	*weight = quanta ? quanta : wb;
	if (!*weight)
		return -EINVAL;

	return 0;
}

static int
yt921x_ets_validate(struct tc_ets_qopt_offload *qopt)
{
	struct tc_ets_qopt_offload_replace_params *p = &qopt->replace_params;
	int band;
	int i;

	if (qopt->parent != TC_H_ROOT)
		return -EOPNOTSUPP;

	if (!qopt->handle)
		return -EINVAL;
	if (qopt->command == TC_ETS_DESTROY || qopt->command == TC_ETS_STATS ||
	    qopt->command == TC_ETS_GRAFT)
		return 0;

	if (qopt->command != TC_ETS_REPLACE)
		return -EOPNOTSUPP;

	if (!p->bands || p->bands > YT921X_PRIO_NUM)
		return -EOPNOTSUPP;

	for (i = 0; i <= TC_PRIO_MAX; i++) {
		if (p->priomap[i] >= p->bands)
			return -EINVAL;
	}

	for (band = 0; band < p->bands; band++) {
		u32 weight;
		int res;

		res = yt921x_ets_band_weight(p, band, &weight);
		if (res)
			return res;
	}

	return 0;
}

static int
yt921x_qos_read_ucast_prio_qid_map(struct yt921x_priv *priv, int port,
				   u8 map[YT921X_PRIO_NUM])
{
	u32 ucast;
	int i;
	int res;

	res = yt921x_reg_read(priv, YT921X_QOS_QUEUE_MAP_UCASTn(port), &ucast);
	if (res)
		return res;

	for (i = 0; i < YT921X_PRIO_NUM; i++)
		map[i] = (ucast >> YT921X_QOS_UCAST_QMAP_PRIO_SHIFT(i)) &
			 GENMASK(2, 0);

	return 0;
}

static int
yt921x_ets_build_qid_band_map(const struct tc_ets_qopt_offload_replace_params *p,
			      const u8 prio_qid_map[YT921X_PRIO_NUM],
			      s8 qid_band[YT921X_PRIO_NUM])
{
	int prio;

	memset(qid_band, -1, sizeof(s8) * YT921X_PRIO_NUM);

	/* ETS priomap has 16 entries, while queue-map is defined on priorities
	 * 0..7. Build queue ownership from priorities 0..7 only.
	 */
	for (prio = 0; prio < YT921X_PRIO_NUM; prio++) {
		u8 qid = prio_qid_map[prio] & GENMASK(2, 0);
		u8 band = p->priomap[prio];

		if (band >= p->bands)
			continue;

		if (qid_band[qid] >= 0 && qid_band[qid] != band)
			return -EOPNOTSUPP;

		qid_band[qid] = band;
	}

	return 0;
}

static int
yt921x_ets_plan(const struct tc_ets_qopt_offload_replace_params *p,
		const u8 prio_qid_map[YT921X_PRIO_NUM],
		struct yt921x_sched_plan *plan)
{
	u32 weights[YT921X_PRIO_NUM] = { 0 };
	u8 hw_prio[YT921X_PRIO_NUM] = { 0 };
	s8 qid_band[YT921X_PRIO_NUM];
	unsigned int max_weight = 0;
	unsigned int nstrict = 0;
	unsigned int strict_seen = 0;
	int band;
	int qid;
	int res;

	res = yt921x_ets_build_qid_band_map(p, prio_qid_map, qid_band);
	if (res)
		return res;

	memset(plan, 0, sizeof(*plan));

	for (band = 0; band < p->bands; band++) {
		res = yt921x_ets_band_weight(p, band, &weights[band]);
		if (res)
			return res;
		if (!weights[band])
			nstrict++;
		else
			max_weight = max(max_weight, weights[band]);
	}

	/* Normalize the maximum to the 10-bit hardware field with rounding;
	 * this preserves band ratios instead of clipping each band.
	 */
	if (max_weight > YT921X_QOS_SCHED_FLOW_WEIGHT_MAX) {
		for (band = 0; band < p->bands; band++) {
			u64 scaled;

			if (!weights[band])
				continue;
			scaled = div_u64((u64)weights[band] *
					 YT921X_QOS_SCHED_FLOW_WEIGHT_MAX +
					 max_weight / 2, max_weight);
			weights[band] = max_t(u32, 1, (u32)scaled);
		}
	}

	if (nstrict == p->bands) {
		/* All strict: earlier bands take the higher numeric priority. */
		for (band = 0; band < p->bands; band++)
			hw_prio[band] = p->bands - 1 - band;
	} else {
		for (band = 0; band < p->bands; band++) {
			if (weights[band]) {
				/* Weighted bands share the DWRR group at 0. */
				hw_prio[band] = 0;
			} else {
				/* Strict bands precede the weighted group. */
				hw_prio[band] = nstrict - strict_seen;
				strict_seen++;
			}
		}
	}

	for (qid = 0; qid < YT921X_PRIO_NUM; qid++) {
		plan->flows[qid].write = true;
		if (qid_band[qid] < 0) {
			/* Best effort for queues no priority maps to. */
			plan->flows[qid].priority = 0;
			plan->flows[qid].weight = 1;
			continue;
		}

		band = qid_band[qid];
		plan->flows[qid].priority = hw_prio[band];
		/* Strict groups have distinct priorities, so the weight only
		 * needs to be a valid positive unit value.
		 */
		plan->flows[qid].weight = weights[band] ? weights[band] : 1;
	}

	/* Multicast flow priorities and weights stay untouched; only shared
	 * group unit words may change.
	 */

	return 0;
}

static int
yt921x_ets_apply(struct yt921x_priv *priv, int port,
		 const struct tc_ets_qopt_offload_replace_params *p)
{
	struct yt921x_sched_plan plan;
	u8 prio_qid_map[YT921X_PRIO_NUM];
	int res;

	res = yt921x_qos_read_ucast_prio_qid_map(priv, port, prio_qid_map);
	if (res)
		return res;

	res = yt921x_ets_plan(p, prio_qid_map, &plan);
	if (res)
		return res;

	res = yt921x_port_sched_apply(priv, port, &plan);
	if (!res) {
		u8 *queues = priv->ports[port].ets_band_queues;

		memset(queues, 0, YT921X_PRIO_NUM);
		for (int i = 0; i < YT921X_PRIO_NUM; i++)
			queues[p->priomap[i]] |= BIT(prio_qid_map[i]);
	}
	return res;
}

static int
yt921x_ets_destroy(struct yt921x_priv *priv, int port)
{
	return yt921x_mqprio_sched_apply(priv, port);
}

static int yt921x_setup_mqprio(struct yt921x_priv *priv, int port,
			       struct tc_mqprio_qopt_offload *mqprio)
{
	struct net_device *dev = dsa_to_port(&priv->ds, port)->user;
	struct yt921x_port *pp = &priv->ports[port];
	struct yt921x_reg_backup regs[] = {
		{ YT921X_QOS_QUEUE_MAP_UCASTn(port) },
		{ YT921X_QOS_QUEUE_MAP_MCASTn(port) },
	};
	const struct tc_mqprio_qopt *q = &mqprio->qopt;
	u8 map[YT921X_PRIO_NUM];
	int res;

	if (!dev || ((mqprio->flags & TC_MQPRIO_F_MODE) &&
		     mqprio->mode != TC_MQPRIO_MODE_DCB) ||
	    (mqprio->flags & (TC_MQPRIO_F_SHAPER | TC_MQPRIO_F_MIN_RATE |
			      TC_MQPRIO_F_MAX_RATE)))
		return -EOPNOTSUPP;

	res = yt921x_mqprio_build_prio_qid_map(mqprio, map);
	if (res)
		return res;
	for (int i = 0; i < q->num_tc; i++)
		if (q->offset[i] >= dev->real_num_tx_queues)
			return -EINVAL;

	/* sch_mqprio sends no handle on teardown. A successful replacement
	 * arrives before the old instance's zero-class disable request.
	 */
	if (!q->num_tc) {
		if (!pp->mqprio_users || --pp->mqprio_users)
			return 0;
		netdev_reset_tc(dev);
		if (pp->ets_handle)
			return 0;
	}

	res = yt921x_save_regs(priv, regs, ARRAY_SIZE(regs));
	if (res)
		return res;
	res = yt921x_mqprio_apply(priv, port, map);
	if (!res)
		res = yt921x_mqprio_sched_apply(priv, port);
	if (res) {
		yt921x_restore_regs(priv, regs, ARRAY_SIZE(regs));
		return res;
	}

	if (q->num_tc) {
		/* The full layout was checked above. These helpers only reject
		 * an out-of-range class count or index. sch_mqprio sets prio_tc_map.
		 */
		netdev_set_num_tc(dev, q->num_tc);
		for (int i = 0; i < q->num_tc; i++)
			netdev_set_tc_queue(dev, i, q->count[i], q->offset[i]);
		pp->mqprio_users++;
		pp->ets_handle = 0;
		mqprio->qopt.hw = TC_MQPRIO_HW_OFFLOAD_TCS;
	}
	return 0;
}

static int yt921x_tbf_remove(struct yt921x_priv *priv, int port,
			      struct yt921x_tbf_owner *owner, u8 qid)
{
	int res;

	res = owner->parent == TC_H_ROOT ? yt921x_tbf_del(priv, port) :
					   yt921x_qsch_tbf_del(priv, port, qid);
	if (res) {
		/* Retain the identity for a later destroy, but stop claiming
		 * this shaper matches the current software configuration.
		 */
		owner->stale = true;
		dev_warn(yt921x_dev(priv), "Failed to disable TBF %#x on port %d: %d\n",
			 owner->handle, port, res);
	} else {
		*owner = (struct yt921x_tbf_owner){};
	}
	return res;
}

static int yt921x_ets_prune_tbf(struct yt921x_priv *priv, int port, u32 handle)
{
	struct yt921x_port *pp = &priv->ports[port];
	int err = 0;

	/* An in-place ETS change can move or split a band without sending
	 * a REPLACE for its TBF child. Let software shape such children.
	 */
	for (u8 qid = 0; qid < ARRAY_SIZE(pp->queue_tbf); qid++) {
		struct yt921x_tbf_owner *owner = &pp->queue_tbf[qid];
		u8 band;
		int res;

		if (!owner->handle || TC_H_MAJ(owner->parent) != handle)
			continue;
		if (pp->ets_handle == handle &&
		    !yt921x_qsch_queue_from_parent(owner->parent, &band) &&
		    pp->ets_band_queues[band] == BIT(qid))
			continue;
		res = yt921x_tbf_remove(priv, port, owner, qid);
		if (res)
			err = res;
	}
	return err;
}

static int yt921x_setup_ets(struct yt921x_priv *priv, int port,
			    struct tc_ets_qopt_offload *ets)
{
	struct yt921x_port *pp = &priv->ports[port];
	struct yt921x_reg_backup regs[] = {
		{ YT921X_QOS_QUEUE_MAP_UCASTn(port) },
		{ YT921X_QOS_QUEUE_MAP_MCASTn(port) },
	};
	int res;

	res = yt921x_ets_validate(ets);
	if (res)
		goto failed;
	if (ets->command != TC_ETS_REPLACE && ets->handle != pp->ets_handle)
		return ets->command == TC_ETS_DESTROY ? 0 : -EOPNOTSUPP;

	switch (ets->command) {
	case TC_ETS_REPLACE:
		if (pp->mqprio_users) {
			u8 map[YT921X_PRIO_NUM];

			/* The outgoing mqprio mapping must not define ETS bands. */
			for (int i = 0; i < YT921X_PRIO_NUM; i++)
				map[i] = i;
			res = yt921x_save_regs(priv, regs, ARRAY_SIZE(regs));
			if (res)
				return res;
			res = yt921x_mqprio_apply(priv, port, map);
		}
		if (!res)
			res = yt921x_ets_apply(priv, port, &ets->replace_params);
		if (res) {
			if (pp->mqprio_users)
				yt921x_restore_regs(priv, regs, ARRAY_SIZE(regs));
			goto failed;
		}
		pp->ets_handle = ets->handle;
		return yt921x_ets_prune_tbf(priv, port, ets->handle);
	case TC_ETS_DESTROY:
		res = yt921x_ets_destroy(priv, port);
		if (res)
			return res;
		pp->ets_handle = 0;
		return yt921x_ets_prune_tbf(priv, port, ets->handle);
	case TC_ETS_STATS:
	case TC_ETS_GRAFT:
		return 0;
	default:
		return -EOPNOTSUPP;
	}

failed:
	/* sch_ets keeps its new software parameters even when offload
	 * fails. A different replacement handle still owns its own teardown.
	 */
	if (ets->command == TC_ETS_REPLACE && ets->parent == TC_H_ROOT &&
	    ets->handle && ets->handle == pp->ets_handle) {
		pp->ets_handle = 0;
		yt921x_ets_prune_tbf(priv, port, ets->handle);
		if (yt921x_ets_destroy(priv, port))
			dev_warn(yt921x_dev(priv), "Failed to reset ETS on port %d\n", port);
	}
	return res;
}

static int yt921x_tbf_queue(struct yt921x_port *pp, struct net_device *dev,
			   u32 parent, u8 *qid)
{
	struct Qdisc *root = rtnl_dereference(dev->qdisc);
	u8 queues;
	int res;

	if (!root || !root->handle || TC_H_MAJ(parent) != root->handle)
		return -EOPNOTSUPP;
	res = yt921x_qsch_queue_from_parent(parent, qid);
	if (res)
		return res;

	/* MQPRIO class minors enumerate TX queues. ETS minors name bands,
	 * which can select zero, one or many physical queues.
	 */
	if (pp->mqprio_users && !strcmp(root->ops->id, "mqprio"))
		return *qid < dev->real_num_tx_queues ? 0 : -EINVAL;
	if (root->handle != pp->ets_handle || strcmp(root->ops->id, "ets"))
		return -EOPNOTSUPP;
	queues = pp->ets_band_queues[*qid];
	if (hweight8(queues) != 1)
		return -EOPNOTSUPP;
	*qid = __ffs(queues);
	return 0;
}

static int yt921x_setup_tbf(struct yt921x_priv *priv, int port,
			    struct tc_tbf_qopt_offload *qopt)
{
	struct yt921x_port *pp = &priv->ports[port];
	struct yt921x_tbf_owner *owner = &pp->root_tbf;
	bool root = qopt->parent == TC_H_ROOT;
	u8 qid = 0;
	int res;

	if (!qopt->handle)
		return -EINVAL;
	if (qopt->command == TC_TBF_REPLACE) {
		if (root) {
			res = yt921x_tbf_add(priv, port, qopt);
		} else {
			struct net_device *dev = dsa_to_port(&priv->ds, port)->user;

			if (!dev)
				return -ENODEV;
			res = yt921x_tbf_queue(pp, dev, qopt->parent, &qid);
			if (res)
				return res;
			owner = &pp->queue_tbf[qid];
			res = yt921x_qsch_tbf_add(priv, port, qid, qopt);
		}
		if (!res) {
			owner->handle = qopt->handle;
			owner->parent = qopt->parent;
			owner->stale = false;
		} else if (owner->handle == qopt->handle && owner->parent == qopt->parent) {
			/* sch_tbf has already accepted the software change. */
			yt921x_tbf_remove(priv, port, owner, qid);
		}
		return res;
	}

	/* A delayed destroy can arrive after the parent has disappeared. */
	if (!root) {
		for (qid = 0; qid < ARRAY_SIZE(pp->queue_tbf); qid++) {
			owner = &pp->queue_tbf[qid];
			if (owner->handle == qopt->handle && owner->parent == qopt->parent)
				break;
		}
	}
	if (owner->handle != qopt->handle || owner->parent != qopt->parent)
		return qopt->command == TC_TBF_DESTROY ? 0 : -EOPNOTSUPP;
	switch (qopt->command) {
	case TC_TBF_DESTROY:
		return yt921x_tbf_remove(priv, port, owner, qid);
	case TC_TBF_GRAFT:
	case TC_TBF_STATS:
		return owner->stale ? -EOPNOTSUPP : 0;
	default:
		return -EOPNOTSUPP;
	}
}

int
yt921x_dsa_port_setup_tc(struct dsa_switch *ds, int port,
			 enum tc_setup_type type, void *type_data)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	int res = -EOPNOTSUPP;

	if (!dsa_is_user_port(ds, port))
		return -EOPNOTSUPP;

	mutex_lock(&priv->reg_lock);
	switch (type) {
	case TC_SETUP_QDISC_MQPRIO:
		if (yt921x_mqprio_supported_port(ds, port))
			res = yt921x_setup_mqprio(priv, port, type_data);
		break;
	case TC_SETUP_QDISC_ETS:
		if (yt921x_ets_supported_port(ds, port))
			res = yt921x_setup_ets(priv, port, type_data);
		break;
	case TC_SETUP_QDISC_TBF:
		if (yt921x_tbf_supported_port(ds, port))
			res = yt921x_setup_tbf(priv, port, type_data);
		break;
	default:
		mutex_unlock(&priv->reg_lock);
		return -EOPNOTSUPP;
	}
	mutex_unlock(&priv->reg_lock);

	if (res)
		YT921X_RECORD_ERR(priv, qos_config_errors,
				  YT921X_TELEM_STAGE_QOS_CFG, res, port,
				  type, 0, 0);

	return res;
}
