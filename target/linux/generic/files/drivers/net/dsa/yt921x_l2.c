/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Internal split unit for yt921x.c
 *
 * Copyright (c) 2025 David Yang
 * Copyright (c) 2026 zcop <hongson.hn@gmail.com>
 */

#include "yt921x_internal.h"

static u16 yt921x_vlan_fid_for_vid(const struct yt921x_priv *priv, u16 vid)
{
	if (priv->vlan_fid_mode == YT921X_VLAN_FID_MODE_SVL)
		return priv->vlan_svl_fid ? : 1;

	return vid;
}

void
yt921x_dsa_port_mirror_del(struct dsa_switch *ds, int port,
			   struct dsa_mall_mirror_tc_entry *mirror)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct device *dev = yt921x_dev(priv);
	int res;

	mutex_lock(&priv->reg_lock);
	res = yt921x_mirror_del(priv, port, mirror->ingress);
	mutex_unlock(&priv->reg_lock);

	if (res)
		dev_err(dev, "Failed to %s port %d: %i\n", "unmirror",
			port, res);
}

int
yt921x_dsa_port_mirror_add(struct dsa_switch *ds, int port,
			   struct dsa_mall_mirror_tc_entry *mirror,
			   bool ingress, struct netlink_ext_ack *extack)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	int to_port = mirror->to_local_port;
	int res;

	if (!dsa_is_user_port(ds, port)) {
		NL_SET_ERR_MSG_MOD(extack, "Only user ports can be mirrored");
		return -EOPNOTSUPP;
	}
	if (to_port >= ds->num_ports || !dsa_is_user_port(ds, to_port)) {
		NL_SET_ERR_MSG_MOD(extack, "Mirror destination must be a user port");
		return -EOPNOTSUPP;
	}
	if (to_port == port) {
		NL_SET_ERR_MSG_MOD(extack, "Mirror destination must differ from source port");
		return -EINVAL;
	}

	mutex_lock(&priv->reg_lock);
	res = yt921x_mirror_add(priv, port, ingress,
				to_port, extack);
	mutex_unlock(&priv->reg_lock);

	return res;
}

static int yt921x_lag_hash(struct yt921x_priv *priv, u32 ctrl, bool unique_lag,
			   struct netlink_ext_ack *extack)
{
	u32 val;
	int res;

	/* Hash Mode is global. Make sure the same Hash Mode is set to all the
	 * 2 possible lags.
	 * If we are the unique LAG we can set whatever hash mode we want.
	 * To change hash mode it's needed to remove all LAG and change the mode
	 * with the latest.
	 */
	if (unique_lag) {
		res = yt921x_reg_write(priv, YT921X_LAG_HASH, ctrl);
		if (res)
			return res;
	} else {
		res = yt921x_reg_read(priv, YT921X_LAG_HASH, &val);
		if (res)
			return res;

		if (val != ctrl) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Mismatched Hash Mode across different lags is not supported");
			return -EOPNOTSUPP;
		}
	}

	return 0;
}

/* DSA tracks all members. The hardware transmit table must only contain
 * ports with link and distribution enabled, including after LACP changes.
 */
static int yt921x_lag_sync(struct dsa_switch *ds, struct dsa_lag *lag)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct yt921x_reg_backup regs[YT921X_LAG_PORT_NUM + 1];
	unsigned int index = lag->id - 1;
	struct dsa_port *dp;
	unsigned int cnt = 0;
	u32 mask = 0;
	int res;

	dsa_lag_foreach_port(dp, ds->dst, lag)
		if (dp->ds == ds && dp->lag_tx_enabled)
			mask |= BIT(dp->index);

	if (hweight32(mask) > YT921X_LAG_PORT_NUM)
		return -EINVAL;

	for (int i = 0; i < YT921X_LAG_PORT_NUM; i++)
		regs[i].reg = YT921X_LAG_MEMBERnm(index, i);
	regs[YT921X_LAG_PORT_NUM].reg = YT921X_LAG_GROUPn(index);
	res = yt921x_save_regs(priv, regs, ARRAY_SIZE(regs));
	if (res)
		return res;

	for (int port = 0; port < ds->num_ports; port++) {
		if (!(mask & BIT(port)))
			continue;
		res = yt921x_reg_write(priv, YT921X_LAG_MEMBERnm(index, cnt),
				       YT921X_LAG_MEMBER_PORT(port));
		if (res)
			goto rollback;
		cnt++;
	}
	res = yt921x_reg_write(priv, YT921X_LAG_GROUPn(index),
			       YT921X_LAG_GROUP_PORTS(mask) | YT921X_LAG_GROUP_MEMBER_NUM(cnt));
	if (!res)
		return 0;
rollback:
	yt921x_restore_regs(priv, regs, ARRAY_SIZE(regs));
	return res;
}

static int yt921x_lag_update(struct dsa_switch *ds, struct dsa_lag *lag)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	int res;

	if (!lag->id || lag->id > ds->num_lag_ids)
		return 0;
	mutex_lock(&priv->reg_lock);
	res = yt921x_lag_sync(ds, lag);
	mutex_unlock(&priv->reg_lock);

	return res;
}

int yt921x_dsa_port_lag_leave(struct dsa_switch *ds, int port, struct dsa_lag lag)
{
	return yt921x_lag_update(ds, &lag);
}

int yt921x_dsa_port_lag_change(struct dsa_switch *ds, int port)
{
	struct dsa_port *dp = dsa_to_port(ds, port);

	return dp->lag ? yt921x_lag_update(ds, dp->lag) : 0;
}

static int
yt921x_dsa_port_lag_check(struct dsa_switch *ds, int port, struct dsa_lag lag,
			  struct netdev_lag_upper_info *info,
			  struct netlink_ext_ack *extack)
{
	unsigned int members;
	struct dsa_port *dp;

	if (!dsa_is_user_port(ds, port)) {
		NL_SET_ERR_MSG_MOD(extack, "Only user ports can join a LAG");
		return -EOPNOTSUPP;
	}

	if (!lag.id) {
		NL_SET_ERR_MSG_MOD(extack, "No free hardware LAG ID available");
		return -EOPNOTSUPP;
	}

	if (lag.id > ds->num_lag_ids) {
		NL_SET_ERR_MSG_MOD(extack, "LAG ID exceeds hardware capacity");
		return -EOPNOTSUPP;
	}

	members = 0;
	dsa_lag_foreach_port(dp, ds->dst, &lag)
		/* Includes the port joining the LAG */
		members++;

	if (members > YT921X_LAG_PORT_NUM) {
		NL_SET_ERR_MSG_MOD(extack,
				   "Cannot offload more than 4 LAG ports");
		return -EOPNOTSUPP;
	}

	if (info->tx_type != NETDEV_LAG_TX_TYPE_HASH) {
		NL_SET_ERR_MSG_MOD(extack,
				   "Can only offload LAG using hash TX type");
		return -EOPNOTSUPP;
	}

	if (info->hash_type != NETDEV_LAG_HASH_L2 &&
	    info->hash_type != NETDEV_LAG_HASH_L23 &&
	    info->hash_type != NETDEV_LAG_HASH_L34) {
		NL_SET_ERR_MSG_MOD(extack,
				   "Can only offload L2 or L2+L3 or L3+L4 TX hash");
		return -EOPNOTSUPP;
	}

	return 0;
}

static int
yt921x_direct_vlan_join_check(struct yt921x_priv *priv, int port,
			      struct netlink_ext_ack *extack)
{
	int res = 0;

	mutex_lock(&priv->reg_lock);
	if (priv->direct_vlan_count[port]) {
		NL_SET_ERR_MSG_MOD(extack, "Cannot join a bridge or LAG while direct customer VLAN uppers are configured");
		res = -EBUSY;
	}
	mutex_unlock(&priv->reg_lock);

	return res;
}

int
yt921x_dsa_port_lag_join(struct dsa_switch *ds, int port, struct dsa_lag lag,
			 struct netdev_lag_upper_info *info,
			 struct netlink_ext_ack *extack)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	bool unique_lag;
	unsigned int i;
	u32 ctrl;
	int res;

	if (priv->qinq) {
		res = yt921x_direct_vlan_join_check(priv, port, extack);
		if (res)
			return res;
	}

	res = yt921x_dsa_port_lag_check(ds, port, lag, info, extack);
	if (res)
		return res;

	ctrl = 0;
	switch (info->hash_type) {
	case NETDEV_LAG_HASH_L34:
		ctrl |= YT921X_LAG_HASH_IP_DST;
		ctrl |= YT921X_LAG_HASH_IP_SRC;
		ctrl |= YT921X_LAG_HASH_IP_PROTO;

		ctrl |= YT921X_LAG_HASH_L4_DPORT;
		ctrl |= YT921X_LAG_HASH_L4_SPORT;
		break;
	case NETDEV_LAG_HASH_L23:
		ctrl |= YT921X_LAG_HASH_MAC_DA;
		ctrl |= YT921X_LAG_HASH_MAC_SA;

		ctrl |= YT921X_LAG_HASH_IP_DST;
		ctrl |= YT921X_LAG_HASH_IP_SRC;
		ctrl |= YT921X_LAG_HASH_IP_PROTO;
		break;
	case NETDEV_LAG_HASH_L2:
		ctrl |= YT921X_LAG_HASH_MAC_DA;
		ctrl |= YT921X_LAG_HASH_MAC_SA;
		break;
	default:
		return -EOPNOTSUPP;
	}

	/* Check if we are the unique configured LAG */
	unique_lag = true;
	dsa_lags_foreach_id(i, ds->dst)
		if (i != lag.id && dsa_lag_by_id(ds->dst, i)) {
			unique_lag = false;
			break;
		}

	mutex_lock(&priv->reg_lock);
	res = yt921x_lag_hash(priv, ctrl, unique_lag, extack);
	if (!res)
		res = yt921x_lag_sync(ds, &lag);
	mutex_unlock(&priv->reg_lock);

	return res;
}

static int yt921x_fdb_recover_soft_locked(struct yt921x_priv *priv)
{
	struct device *dev = yt921x_dev(priv);
	u32 val;
	int res;

	res = yt921x_reg_write(priv, YT921X_FDB_OP, 0);
	if (res)
		return res;

	val = YT921X_FDB_RESULT_DONE;
	res = yt921x_reg_wait(priv, YT921X_FDB_RESULT, YT921X_FDB_RESULT_DONE,
			      &val);
	if (res) {
		dev_warn(dev, "FDB soft recovery: command latch clear timeout: %d\n",
			 res);
		return res;
	}

	return 0;
}

static int yt921x_fdb_recover_locked(struct yt921x_priv *priv)
{
	struct device *dev = yt921x_dev(priv);
	int res;

	res = yt921x_fdb_recover_soft_locked(priv);
	if (res)
		return res;

	dev_warn(dev, "FDB soft recovery complete (latch cleared, no flush)\n");
	return 0;
}

static int yt921x_fdb_wait(struct yt921x_priv *priv, u32 *valp)
{
	struct device *dev = yt921x_dev(priv);
	u32 val = YT921X_FDB_RESULT_DONE;
	int res;

	res = yt921x_reg_wait(priv, YT921X_FDB_RESULT, YT921X_FDB_RESULT_DONE,
			      &val);
	if (res) {
		int recover_res;

		dev_err(dev, "FDB probably stuck\n");
		recover_res = yt921x_fdb_recover_locked(priv);
		if (recover_res)
			dev_err(dev, "FDB recovery failed: %d\n", recover_res);
		return res;
	}

	*valp = val;
	return 0;
}

static int
yt921x_fdb_in01(struct yt921x_priv *priv, const unsigned char *addr,
		u16 vid, u32 ctrl1)
{
	u32 ctrl;
	int res;

	ctrl = (addr[0] << 24) | (addr[1] << 16) | (addr[2] << 8) | addr[3];
	res = yt921x_reg_write(priv, YT921X_FDB_IN0, ctrl);
	if (res)
		return res;

	ctrl = ctrl1 | YT921X_FDB_IO1_FID(vid) | (addr[4] << 8) | addr[5];
	return yt921x_reg_write(priv, YT921X_FDB_IN1, ctrl);
}

static int
yt921x_fdb_has(struct yt921x_priv *priv, const unsigned char *addr, u16 vid,
	       u16 *indexp)
{
	u32 ctrl;
	u32 val;
	int res;

	res = yt921x_fdb_in01(priv, addr, vid, 0);
	if (res)
		return res;

	ctrl = 0;
	res = yt921x_reg_write(priv, YT921X_FDB_IN2, ctrl);
	if (res)
		return res;

	ctrl = YT921X_FDB_OP_OP_GET_ONE | YT921X_FDB_OP_START;
	res = yt921x_reg_write(priv, YT921X_FDB_OP, ctrl);
	if (res)
		return res;

	res = yt921x_fdb_wait(priv, &val);
	if (res)
		return res;
	if (val & YT921X_FDB_RESULT_NOTFOUND) {
		*indexp = YT921X_FDB_NUM;
		return 0;
	}

	*indexp = FIELD_GET(YT921X_FDB_RESULT_INDEX_M, val);
	return 0;
}

static int
yt921x_fdb_read(struct yt921x_priv *priv, unsigned char *addr, u16 *vidp,
		u16 *ports_maskp, u16 *indexp, u8 *statusp)
{
	struct device *dev = yt921x_dev(priv);
	u16 index;
	u32 data0;
	u32 data1;
	u32 data2;
	u32 val;
	int res;

	res = yt921x_fdb_wait(priv, &val);
	if (res)
		return res;
	if (val & YT921X_FDB_RESULT_NOTFOUND) {
		*ports_maskp = 0;
		return 0;
	}
	index = FIELD_GET(YT921X_FDB_RESULT_INDEX_M, val);

	res = yt921x_reg_read(priv, YT921X_FDB_OUT1, &data1);
	if (res)
		return res;
	if ((data1 & YT921X_FDB_IO1_STATUS_M) ==
	    YT921X_FDB_IO1_STATUS_INVALID) {
		*ports_maskp = 0;
		return 0;
	}

	res = yt921x_reg_read(priv, YT921X_FDB_OUT0, &data0);
	if (res)
		return res;
	res = yt921x_reg_read(priv, YT921X_FDB_OUT2, &data2);
	if (res)
		return res;

	addr[0] = data0 >> 24;
	addr[1] = data0 >> 16;
	addr[2] = data0 >> 8;
	addr[3] = data0;
	addr[4] = data1 >> 8;
	addr[5] = data1;
	*vidp = FIELD_GET(YT921X_FDB_IO1_FID_M, data1);
	*indexp = index;
	*ports_maskp = FIELD_GET(YT921X_FDB_IO2_EGR_PORTS_M, data2);
	*statusp = FIELD_GET(YT921X_FDB_IO1_STATUS_M, data1);

	dev_dbg(dev,
		"%s: index 0x%x, mac %02x:%02x:%02x:%02x:%02x:%02x, vid %d, ports 0x%x, status %d\n",
		__func__, *indexp, addr[0], addr[1], addr[2], addr[3],
		addr[4], addr[5], *vidp, *ports_maskp, *statusp);
	return 0;
}

#if IS_ENABLED(CONFIG_NET_DSA_YT921X_DEBUG)
/* A static row cannot be migrated to a different FID without knowing
 * its original Linux VLAN. Check slot zero and both GET_NEXT classes.
 */
int yt921x_fdb_check_fid_change(struct yt921x_priv *priv)
{
	const u32 types[] = {
		YT921X_FDB_OP_NEXT_TYPE_UCAST, YT921X_FDB_OP_NEXT_TYPE_MCAST,
	};
	u32 base = YT921X_FDB_OP_MODE_INDEX | YT921X_FDB_OP_START;
	unsigned char addr[ETH_ALEN];
	u16 index = 0, fid, ports;
	u8 status;
	int res;

	if (!hlist_empty(&priv->svl_entries))
		return -EBUSY;
	res = yt921x_reg_write(priv, YT921X_FDB_OP, base | YT921X_FDB_OP_OP_GET_ONE);
	if (res)
		return res;
	res = yt921x_fdb_read(priv, addr, &fid, &ports, &index, &status);
	if (res)
		return res;
	if (ports && status == YT921X_FDB_ENTRY_STATUS_STATIC)
		return -EBUSY;

	for (unsigned int i = 0; i < ARRAY_SIZE(types); i++) {
		/* GET_NEXT at the last index hangs this ASIC. */
		index = 0;
		while (index < YT921X_FDB_NUM - 1) {
			u32 cmd = base | types[i] | YT921X_FDB_OP_INDEX(index) |
				  YT921X_FDB_OP_OP_GET_NEXT;
			u16 prev = index;

			res = yt921x_reg_write(priv, YT921X_FDB_OP, cmd);
			if (res)
				return res;
			res = yt921x_fdb_read(priv, addr, &fid, &ports, &index, &status);
			if (res)
				return res;
			if (!ports)
				break;
			if (index <= prev)
				return -EIO;
			if (status == YT921X_FDB_ENTRY_STATUS_STATIC)
				return -EBUSY;
		}
	}
	return 0;
}
#endif

/* Exact diagnostic lookup, including multicast entries omitted by FDB dump.
 * Keep the command and all result words under the same register lock: raw
 * debugfs register accesses can race bridge MDB updates between operations.
 * The FID is the hardware key, not a customer VID to be translated here.
 */
int yt921x_fdb_lookup(struct yt921x_priv *priv, const unsigned char *addr,
		     u16 fid, u16 *index, u32 words[3])
{
	int res, i;

	if (fid >= VLAN_N_VID)
		return -EINVAL;

	mutex_lock(&priv->reg_lock);
	res = yt921x_fdb_has(priv, addr, fid, index);
	if (res)
		goto out;
	if (*index >= YT921X_FDB_NUM) {
		res = -ENOENT;
		goto out;
	}
	for (i = 0; i < 3; i++) {
		res = yt921x_reg_read(priv, YT921X_FDB_OUT0 + i * 4,
				      &words[i]);
		if (res)
			goto out;
	}
out:
	mutex_unlock(&priv->reg_lock);

	return res;
}

static int
yt921x_fdb_dump(struct yt921x_priv *priv, u16 ports_mask,
		dsa_fdb_dump_cb_t *cb, void *data)
{
	struct device *dev = yt921x_dev(priv);
	unsigned char addr[ETH_ALEN];
	u8 status;
	u16 pmask;
	u16 index;
	u32 ctrl;
	u16 vid;
	unsigned int iter = 0;
	int res;

	ctrl = YT921X_FDB_OP_INDEX(0) | YT921X_FDB_OP_MODE_INDEX |
	       YT921X_FDB_OP_OP_GET_ONE | YT921X_FDB_OP_START;
	res = yt921x_reg_write(priv, YT921X_FDB_OP, ctrl);
	if (res)
		return res;
	res = yt921x_fdb_read(priv, addr, &vid, &pmask, &index, &status);
	if (res)
		return res;
	if ((pmask & ports_mask) && !is_multicast_ether_addr(addr)) {
		res = cb(addr, vid,
			 status == YT921X_FDB_ENTRY_STATUS_STATIC, data);
		if (res)
			return res;
	}

	ctrl = YT921X_FDB_IO2_EGR_PORTS(ports_mask);
	res = yt921x_reg_write(priv, YT921X_FDB_IN2, ctrl);
	if (res)
		return res;

	index = 0;
	do {
		u16 prev = index;

		ctrl = YT921X_FDB_OP_INDEX(index) | YT921X_FDB_OP_MODE_INDEX |
		       YT921X_FDB_OP_NEXT_TYPE_UCAST_PORT |
		       YT921X_FDB_OP_OP_GET_NEXT | YT921X_FDB_OP_START;
		res = yt921x_reg_write(priv, YT921X_FDB_OP, ctrl);
		if (res)
			return res;

		res = yt921x_fdb_read(priv, addr, &vid, &pmask, &index,
				      &status);
		if (res)
			return res;
		if (!pmask)
			break;

		if ((pmask & ports_mask) && !is_multicast_ether_addr(addr)) {
			res = cb(addr, vid,
				 status == YT921X_FDB_ENTRY_STATUS_STATIC,
				 data);
			if (res)
				return res;
		}
		if (index <= prev) {
			dev_err(dev, "FDB get-next stalled at index %u\n", index);
			return -EIO;
		}
		if (++iter >= YT921X_FDB_NUM) {
			dev_err(dev, "FDB get-next overflow\n");
			return -EIO;
		}

		/* Never call GET_NEXT with 4095, otherwise it will hang
		 * forever until a reset!
		 */
	} while (index < YT921X_FDB_NUM - 1);

	return 0;
}

/* Called with RTNL held after releasing the register lock. Import only an unambiguous learned
 * source into its current bridge domain; static and pending/auth entries
 * remain under their existing owners. Normal bridge learning sends the ECM
 * move notification and retains Linux's dynamic aging policy.
 */
static bool yt921x_fdb_sync_entry(struct yt921x_priv *priv, const u8 *addr,
				u16 fid, u16 pmask, u8 status)
{
	struct dsa_switch *ds = &priv->ds;
	struct net_device *br, *brport;
	struct dsa_port *dp;
	u16 vid = fid;
	int port;

	if (!is_valid_ether_addr(addr) || !is_power_of_2(pmask) ||
	    (status != YT921X_FDB_ENTRY_STATUS_MIN_TIME &&
	     status != YT921X_FDB_ENTRY_STATUS_MOVE_AGING_MAX_TIME &&
	     status != YT921X_FDB_ENTRY_STATUS_MAX_TIME))
		return false;
	port = __ffs(pmask);
	if (!dsa_is_user_port(ds, port))
		return false;
	dp = dsa_to_port(ds, port);
	br = dsa_port_bridge_dev_get(dp);
	brport = dsa_port_to_bridge_port(dp);
	if (!br || !brport)
		return false;

	if (!br_vlan_enabled(br)) {
		unsigned int num = dsa_port_bridge_num_get(dp);
		u16 bridge_vid;

		if (!num)
			return false;
		bridge_vid = dsa_tag_8021q_bridge_vid(num);

		if (fid != (priv->qinq ? bridge_vid :
			    yt921x_vlan_fid_for_vid(priv, bridge_vid)))
			return false;
		vid = 0;
	} else if (priv->vlan_fid_mode == YT921X_VLAN_FID_MODE_SVL) {
		/* A shared FID alone cannot identify a customer VLAN. */
		return false;
	}

	return br_fdb_update_from_hw(brport, addr, vid);
}

/* Resume a bounded walk instead of holding RTNL across a full 4096-row
 * table. A new event during a walk requests another pass, so index changes
 * behind the cursor cannot permanently hide a move.
 */
struct yt921x_fdb_sync_row {
	u8 addr[ETH_ALEN];
	u16 fid;
	u16 pmask;
	u8 status;
};

static int yt921x_fdb_sync_step(struct yt921x_priv *priv,
			      struct yt921x_fdb_sync_row rows[32],
			      unsigned int *count)
{
	unsigned int budget = 32;

	while (budget--) {
		u16 index = 0, fid, pmask;
		u8 addr[ETH_ALEN], status;
		bool first = priv->fdb_sync_first;
		u32 ctrl;
		int res;

		if (!first && priv->fdb_sync_cursor == YT921X_FDB_NUM - 1)
			return 0; /* GET_NEXT(4095) hangs this ASIC. */
		ctrl = YT921X_FDB_OP_MODE_INDEX | YT921X_FDB_OP_START;
		if (first)
			ctrl |= YT921X_FDB_OP_OP_GET_ONE;
		else
			ctrl |= YT921X_FDB_OP_INDEX(priv->fdb_sync_cursor) |
				YT921X_FDB_OP_NEXT_TYPE_UCAST |
				YT921X_FDB_OP_OP_GET_NEXT;
		res = yt921x_reg_write(priv, YT921X_FDB_OP, ctrl);
		if (res)
			return res;
		res = yt921x_fdb_read(priv, addr, &fid, &pmask, &index,
				      &status);
		if (res)
			return res;
		priv->fdb_sync_first = false;
		if (!first) {
			if (!pmask)
				return 0;
			if (index <= priv->fdb_sync_cursor)
				return -EIO;
			priv->fdb_sync_cursor = index;
		}
		if (pmask) {
			struct yt921x_fdb_sync_row *row = &rows[(*count)++];

			ether_addr_copy(row->addr, addr);
			row->fid = fid;
			row->pmask = pmask;
			row->status = status;
			priv->fdb_sync_rows++;
		}
	}
	return 1;
}

static void yt921x_fdb_sync_workfn(struct work_struct *work)
{
	struct yt921x_priv *priv = container_of(to_delayed_work(work),
					      struct yt921x_priv, fdb_sync_work);
	struct yt921x_fdb_sync_row rows[32];
	unsigned int count = 0, moves = 0, i;
	u32 status;
	int res;

	if (!READ_ONCE(priv->fdb_sync_active))
		return;
	/* Do not consume the event if topology is being changed. This also
	 * avoids cancel_work_sync vs RTNL deadlocks during teardown.
	 */
	if (!rtnl_trylock())
		goto again;
	mutex_lock(&priv->reg_lock);
	res = yt921x_reg_read(priv, YT921X_INTR_STATUS, &status);
	if (res) {
		priv->fdb_sync_errors++;
		priv->fdb_sync_pending = true;
		priv->fdb_sync_restart = true;
	} else {
		priv->fdb_sync_last_status = status;
		if (status & (YT921X_INTR_FDB_MOVE | YT921X_INTR_FDB_CREATE)) {
			priv->fdb_sync_events++;
			if (priv->fdb_sync_pending)
				priv->fdb_sync_restart = true;
			priv->fdb_sync_pending = true;
		}
	}
	if (priv->fdb_sync_pending) {
		res = yt921x_fdb_sync_step(priv, rows, &count);
		if (res < 0) {
			priv->fdb_sync_errors++;
			priv->fdb_sync_cursor = 0;
			priv->fdb_sync_first = true;
		} else if (!res) {
			priv->fdb_sync_pending = priv->fdb_sync_restart;
			priv->fdb_sync_restart = false;
			priv->fdb_sync_cursor = 0;
			priv->fdb_sync_first = true;
		}
	}
	mutex_unlock(&priv->reg_lock);
	/* Bridge/switchdev/ECM notifications run outside the MDIO mutex. */
	for (i = 0; i < count && READ_ONCE(priv->fdb_sync_active); i++)
		moves += yt921x_fdb_sync_entry(priv, rows[i].addr, rows[i].fid,
					    rows[i].pmask, rows[i].status);
	if (moves) {
		mutex_lock(&priv->reg_lock);
		priv->fdb_sync_moves += moves;
		mutex_unlock(&priv->reg_lock);
	}
	rtnl_unlock();
again:
	if (READ_ONCE(priv->fdb_sync_active))
		schedule_delayed_work(&priv->fdb_sync_work, msecs_to_jiffies(100));
}

void yt921x_fdb_sync_init(struct yt921x_priv *priv)
{
	INIT_DELAYED_WORK(&priv->fdb_sync_work, yt921x_fdb_sync_workfn);
}

void yt921x_fdb_sync_start(struct yt921x_priv *priv)
{
	if (!priv->qinq)
		return;
	if (READ_ONCE(priv->fdb_sync_active))
		return;
	priv->fdb_sync_cursor = 0;
	priv->fdb_sync_first = true;
	priv->fdb_sync_pending = true;
	priv->fdb_sync_restart = false;
	WRITE_ONCE(priv->fdb_sync_active, true);
	schedule_delayed_work(&priv->fdb_sync_work, msecs_to_jiffies(100));
}

void yt921x_fdb_sync_stop(struct yt921x_priv *priv)
{
	WRITE_ONCE(priv->fdb_sync_active, false);
	cancel_delayed_work_sync(&priv->fdb_sync_work);
}

static int
yt921x_fdb_flush_raw(struct yt921x_priv *priv, u16 ports_mask, u16 vid,
		     bool flush_static)
{
	u32 ctrl;
	u32 val;
	int res;

	if (vid < 4096) {
		ctrl = YT921X_FDB_IO1_FID(vid);
		res = yt921x_reg_write(priv, YT921X_FDB_IN1, ctrl);
		if (res)
			return res;
	}

	ctrl = YT921X_FDB_IO2_EGR_PORTS(ports_mask);
	res = yt921x_reg_write(priv, YT921X_FDB_IN2, ctrl);
	if (res)
		return res;

	ctrl = YT921X_FDB_OP_OP_FLUSH | YT921X_FDB_OP_START;
	if (vid >= 4096)
		ctrl |= YT921X_FDB_OP_FLUSH_PORT;
	else
		ctrl |= YT921X_FDB_OP_FLUSH_PORT_VID;
	if (flush_static)
		ctrl |= YT921X_FDB_OP_FLUSH_STATIC;
	res = yt921x_reg_write(priv, YT921X_FDB_OP, ctrl);
	if (res)
		return res;

	res = yt921x_fdb_wait(priv, &val);
	if (res)
		return res;

	return 0;
}

int
yt921x_fdb_flush_port(struct yt921x_priv *priv, int port, bool flush_static)
{
	return yt921x_fdb_flush_raw(priv, BIT(port), 4096, flush_static);
}

static int
yt921x_l2_fdb_aging_port_en_set(struct yt921x_priv *priv, int port, bool enable)
{
	if (port < 0 || port >= YT921X_PORT_NUM)
		return -EINVAL;

	return yt921x_reg_toggle_bits(priv, YT921X_L2_FDB_AGING_PORT_EN,
				      YT921X_L2_FDB_AGING_PORT_EN_PORTn(port),
				      enable);
}

static int
yt921x_fdb_add_index_in12(struct yt921x_priv *priv, u16 index, u32 ctrl1,
			  u32 ctrl2)
{
	u32 ctrl;
	u32 val;
	int res;

	res = yt921x_reg_write(priv, YT921X_FDB_IN1, ctrl1);
	if (res)
		return res;
	res = yt921x_reg_write(priv, YT921X_FDB_IN2, ctrl2);
	if (res)
		return res;

	ctrl = YT921X_FDB_OP_INDEX(index) | YT921X_FDB_OP_MODE_INDEX |
	       YT921X_FDB_OP_OP_ADD | YT921X_FDB_OP_START;
	res = yt921x_reg_write(priv, YT921X_FDB_OP, ctrl);
	if (res)
		return res;

	return yt921x_fdb_wait(priv, &val);
}

static int
yt921x_fdb_add(struct yt921x_priv *priv, const unsigned char *addr, u16 vid,
	       u16 ports_mask)
{
	u32 ctrl;
	u32 val;
	int res;

	ctrl = YT921X_FDB_IO1_STATUS_STATIC;
	res = yt921x_fdb_in01(priv, addr, vid, ctrl);
	if (res)
		return res;

	ctrl = YT921X_FDB_IO2_EGR_PORTS(ports_mask);
	res = yt921x_reg_write(priv, YT921X_FDB_IN2, ctrl);
	if (res)
		return res;

	ctrl = YT921X_FDB_OP_OP_ADD | YT921X_FDB_OP_START;
	res = yt921x_reg_write(priv, YT921X_FDB_OP, ctrl);
	if (res)
		return res;

	res = yt921x_fdb_wait(priv, &val);
	if (res)
		return res;
	if (val & YT921X_FDB_RESULT_FAILED)
		return val & YT921X_FDB_RESULT_NOTFOUND ? -ENOSPC : -EIO;

	return 0;
}

static int
yt921x_fdb_leave(struct yt921x_priv *priv, const unsigned char *addr,
		 u16 vid, u16 ports_mask)
{
	u16 index;
	u32 ctrl1;
	u32 ctrl2;
	u32 ctrl;
	u32 val2;
	u32 val;
	int res;

	/* Check for presence */
	res = yt921x_fdb_has(priv, addr, vid, &index);
	if (res)
		return res;
	if (index >= YT921X_FDB_NUM)
		return 0;

	/* Check if action required */
	res = yt921x_reg_read(priv, YT921X_FDB_OUT2, &val2);
	if (res)
		return res;

	ctrl2 = val2 & ~YT921X_FDB_IO2_EGR_PORTS(ports_mask);
	if (ctrl2 == val2)
		return 0;
	if (!(ctrl2 & YT921X_FDB_IO2_EGR_PORTS_M)) {
		ctrl = YT921X_FDB_OP_OP_DEL | YT921X_FDB_OP_START;
		res = yt921x_reg_write(priv, YT921X_FDB_OP, ctrl);
		if (res)
			return res;

		return yt921x_fdb_wait(priv, &val);
	}

	res = yt921x_reg_read(priv, YT921X_FDB_OUT1, &ctrl1);
	if (res)
		return res;

	return yt921x_fdb_add_index_in12(priv, index, ctrl1, ctrl2);
}

static int
yt921x_fdb_join(struct yt921x_priv *priv, const unsigned char *addr, u16 vid,
		u16 ports_mask)
{
	u16 index;
	u32 ctrl1;
	u32 ctrl2;
	u32 val1;
	u32 val2;
	int res;

	/* Check for presence */
	res = yt921x_fdb_has(priv, addr, vid, &index);
	if (res)
		return res;
	if (index >= YT921X_FDB_NUM)
		return yt921x_fdb_add(priv, addr, vid, ports_mask);

	/* Check if action required */
	res = yt921x_reg_read(priv, YT921X_FDB_OUT1, &val1);
	if (res)
		return res;
	res = yt921x_reg_read(priv, YT921X_FDB_OUT2, &val2);
	if (res)
		return res;

	ctrl1 = val1 & ~YT921X_FDB_IO1_STATUS_M;
	ctrl1 |= YT921X_FDB_IO1_STATUS_STATIC;
	/* A bridge MAC move may arrive as ADD alone. Only multicast
	 * memberships and independently installed CPU copies accumulate.
	 */
	ctrl2 = val2;
	if (!is_multicast_ether_addr(addr) && (ports_mask & ~priv->cpu_ports_mask))
		ctrl2 &= ~YT921X_FDB_IO2_EGR_PORTS(~priv->cpu_ports_mask);
	ctrl2 |= YT921X_FDB_IO2_EGR_PORTS(ports_mask);
	if (ctrl1 == val1 && ctrl2 == val2)
		return 0;

	return yt921x_fdb_add_index_in12(priv, index, ctrl1, ctrl2);
}

int
yt921x_dsa_port_fdb_dump(struct dsa_switch *ds, int port,
			 dsa_fdb_dump_cb_t *cb, void *data)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	int res;

	mutex_lock(&priv->reg_lock);
	/* Hardware FDB is shared for fdb and mdb, "bridge fdb show"
	 * only wants to see unicast
	 */
	res = yt921x_fdb_dump(priv, BIT(port), cb, data);
	mutex_unlock(&priv->reg_lock);

	return res;
}

void yt921x_dsa_port_fast_age(struct dsa_switch *ds, int port)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct device *dev = yt921x_dev(priv);
	int res;

	mutex_lock(&priv->reg_lock);
	res = yt921x_fdb_flush_port(priv, port, false);
	mutex_unlock(&priv->reg_lock);

	if (res)
		dev_err(dev, "Failed to %s port %d: %i\n", "clear FDB for",
			port, res);
}

int
yt921x_dsa_port_vlan_fast_age(struct dsa_switch *ds, int port, u16 vid)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	u16 fid;
	int res;

	if (port < 0 || port >= ds->num_ports || !vid ||
	    vid >= YT921X_VID_UNAWARE)
		return -EINVAL;

	mutex_lock(&priv->reg_lock);
	fid = yt921x_vlan_fid_for_vid(priv, vid);
	res = yt921x_fdb_flush_raw(priv, BIT(port), fid, false);
	mutex_unlock(&priv->reg_lock);

	return res;
}

int
yt921x_dsa_set_ageing_time(struct dsa_switch *ds, unsigned int msecs)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	u32 ctrl;
	int res;

	/* AGEING reg is set in 5s step */
	ctrl = clamp(msecs / 5000, 1, U16_MAX);

	mutex_lock(&priv->reg_lock);
	res = yt921x_reg_write(priv, YT921X_AGEING, ctrl);
	mutex_unlock(&priv->reg_lock);

	return res;
}

/* DSA uses VID 0 for VLAN-unaware databases. Resolve it in the database,
 * not the callback port, which can be a CPU port for host addresses.
 * Enhanced mode classifies unaware ingress into YT921X_VID_UNAWARE;
 * tag_8021q uses its bridge or standalone VID instead. The DSA core zeroes
 * db.bridge.num without FDB isolation, so recover it from a member port.
 */
static u16 yt921x_db_vid(struct yt921x_priv *priv, struct dsa_db db, u16 vid)
{
	struct dsa_switch *ds = &priv->ds;
	struct dsa_port *dp;

	if (vid)
		return vid;

	if (!priv->tag_8021q) {
		switch (db.type) {
		case DSA_DB_BRIDGE:
			return br_vlan_enabled(db.bridge.dev) ? vid :
				YT921X_VID_UNAWARE;
		case DSA_DB_PORT:
			if (!dsa_is_user_port(ds, db.dp->index))
				return vid;
			return dsa_port_is_vlan_filtering(db.dp) ? vid :
				YT921X_VID_UNAWARE;
		default:
			return vid;
		}
	}

	switch (db.type) {
	case DSA_DB_BRIDGE:
		if (db.bridge.num)
			return dsa_tag_8021q_bridge_vid(db.bridge.num);
		dsa_switch_for_each_user_port(dp, ds)
			if (dsa_port_offloads_bridge_dev(dp, db.bridge.dev))
				return dsa_tag_8021q_bridge_vid(dp->bridge->num);
		return vid;
	case DSA_DB_PORT:
		if (!dsa_is_user_port(ds, db.dp->index))
			return vid;
		return dsa_tag_8021q_standalone_vid(db.dp);
	default:
		return vid;
	}
}

/* SVL merges several Linux VLAN databases into a single hardware key.
 * Track each VID's membership so a delete cannot remove another owner's
 * copy. A unicast key still has only one possible user destination.
 */
struct yt921x_svl_entry {
	struct hlist_node node;
	u8 addr[ETH_ALEN];
	u16 vid;
	u16 ports;
};

static int
yt921x_svl_update(struct yt921x_priv *priv, const unsigned char *addr, u16 vid,
		   int port, bool add)
{
	struct yt921x_svl_entry *entry, *owner = NULL;
	u16 fid = yt921x_vlan_fid_for_vid(priv, vid);
	u16 bit = BIT(port), others = 0;
	int res;

	hlist_for_each_entry(entry, &priv->svl_entries, node) {
		if (!ether_addr_equal(entry->addr, addr))
			continue;
		if (entry->vid == vid)
			owner = entry;
		else
			others |= entry->ports;
	}

	if (!add) {
		if (!owner || !(owner->ports & bit))
			return 0;
		if (!(others & bit)) {
			res = yt921x_fdb_leave(priv, addr, fid, bit);
			if (res)
				return res;
		}
		owner->ports &= ~bit;
		if (!owner->ports) {
			hlist_del(&owner->node);
			devm_kfree(yt921x_dev(priv), owner);
		}
		return 0;
	}

	if (!is_multicast_ether_addr(addr) && !(bit & priv->cpu_ports_mask) &&
	    (others & ~(priv->cpu_ports_mask | bit)))
		return -EOPNOTSUPP;

	if (!owner) {
		owner = devm_kzalloc(yt921x_dev(priv), sizeof(*owner), GFP_KERNEL);
		if (!owner)
			return -ENOMEM;
		ether_addr_copy(owner->addr, addr);
		owner->vid = vid;
	}
	res = yt921x_fdb_join(priv, addr, fid, bit);
	if (res) {
		if (!owner->ports)
			devm_kfree(yt921x_dev(priv), owner);
		return res;
	}
	if (!owner->ports)
		hlist_add_head(&owner->node, &priv->svl_entries);
	if (!is_multicast_ether_addr(addr) && !(bit & priv->cpu_ports_mask))
		owner->ports &= priv->cpu_ports_mask;
	owner->ports |= bit;
	return 0;
}

static int
yt921x_db_update(struct yt921x_priv *priv, int port, struct dsa_db db,
		  const unsigned char *addr, u16 vid, bool add)
{
	u16 domain = yt921x_db_vid(priv, db, vid);
	/* Native QinQ uses the bridge FID directly for an unaware DB. */
	bool native = priv->qinq && !vid && db.type == DSA_DB_BRIDGE;
	int res;

	mutex_lock(&priv->reg_lock);
	if (!native && domain && domain < YT921X_VID_UNAWARE &&
	    priv->vlan_fid_mode == YT921X_VLAN_FID_MODE_SVL)
		res = yt921x_svl_update(priv, addr, domain, port, add);
	else if (add)
		res = yt921x_fdb_join(priv, addr, domain, BIT(port));
	else
		res = yt921x_fdb_leave(priv, addr, domain, BIT(port));
	mutex_unlock(&priv->reg_lock);
	return res;
}

int
yt921x_dsa_port_fdb_del(struct dsa_switch *ds, int port,
			const unsigned char *addr, u16 vid, struct dsa_db db)
{
	return yt921x_db_update(yt921x_to_priv(ds), port, db, addr, vid, false);
}

int
yt921x_dsa_port_fdb_add(struct dsa_switch *ds, int port,
			const unsigned char *addr, u16 vid, struct dsa_db db)
{
	return yt921x_db_update(yt921x_to_priv(ds), port, db, addr, vid, true);
}

static u16 yt921x_mdb_resolve_vid(struct yt921x_priv *priv, int port, u16 vid)
{
	struct dsa_port *dp;
	struct net_device *bdev;
	u16 pvid = 0;

	if (vid || priv->tag_8021q)
		return vid;

	dp = dsa_to_port(&priv->ds, port);
	if (!dsa_port_is_vlan_filtering(dp))
		return YT921X_VID_UNAWARE;

	bdev = dsa_port_bridge_dev_get(dp);
	if (bdev && !br_vlan_get_pvid(bdev, &pvid) && pvid)
		return pvid;

	return 0;
}

int
yt921x_dsa_port_mdb_del(struct dsa_switch *ds, int port,
			const struct switchdev_obj_port_mdb *mdb,
			struct dsa_db db)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	u16 vid = yt921x_mdb_resolve_vid(priv, port, mdb->vid);

	return yt921x_db_update(priv, port, db, mdb->addr, vid, false);
}

int
yt921x_dsa_port_mdb_add(struct dsa_switch *ds, int port,
			const struct switchdev_obj_port_mdb *mdb,
			struct dsa_db db)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	u16 vid = yt921x_mdb_resolve_vid(priv, port, mdb->vid);

	return yt921x_db_update(priv, port, db, mdb->addr, vid, true);
}

int
yt921x_vlan_aware_set(struct yt921x_priv *priv, int port, bool vlan_aware)
{
	u32 ctrl;

	/* S-tag parsing and PCP classification do not require shared VLAN
	 * learning.
	 */
	if (priv->qinq) {
		/* Both tag layers stay parseable for the whole port lifetime:
		 * profile 1 is the 0x88a8 outer tag, profile 0 the 0x8100
		 * customer tag. The field is a profile mask, so the bridge
		 * VLAN-filtering state must not narrow it.
		 */
		ctrl = YT921X_PORT_IGR_TPIDn_STAG(YT921X_QINQ_SVID_PROFILE) |
		       YT921X_PORT_IGR_TPIDn_CTAG(0);
	} else if (!vlan_aware) {
		ctrl = YT921X_PORT_IGR_TPIDn_STAG(0);
	} else {
		ctrl = YT921X_PORT_IGR_TPIDn_CTAG(0);
	}
	return yt921x_reg_write(priv, YT921X_PORTn_IGR_TPID(port), ctrl);
}

int
yt921x_port_set_pvid(struct yt921x_priv *priv, int port, u16 vid)
{
	u32 mask;
	u32 ctrl;

	mask = YT921X_PORT_VLAN_CTRL_CVID_M;
	ctrl = YT921X_PORT_VLAN_CTRL_CVID(vid);
	return yt921x_reg_update_bits(priv, YT921X_PORTn_VLAN_CTRL(port),
				      mask, ctrl);
}

static int
yt921x_vlan_filtering(struct yt921x_priv *priv, int port, bool vlan_filtering)
{
	struct dsa_port *dp = dsa_to_port(&priv->ds, port);
	struct net_device *bdev;
	u16 pvid = 0;
	u32 mask;
	u32 ctrl;
	int res;

	bdev = dsa_port_bridge_dev_get(dp);

	if (!bdev || !vlan_filtering)
		pvid = YT921X_VID_UNAWARE;
	else if (br_vlan_get_pvid(dp->user, &pvid))
		pvid = 0;
	res = yt921x_port_set_pvid(priv, port, pvid);
	if (res)
		return res;

	mask = YT921X_PORT_VLAN_CTRL1_CVLAN_DROP_TAGGED |
	       YT921X_PORT_VLAN_CTRL1_CVLAN_DROP_UNTAGGED;
	ctrl = 0;
	/* Do not drop tagged frames here; let VLAN_IGR_FILTER do it */
	if (vlan_filtering && !pvid)
		ctrl |= YT921X_PORT_VLAN_CTRL1_CVLAN_DROP_UNTAGGED;
	res = yt921x_reg_update_bits(priv, YT921X_PORTn_VLAN_CTRL1(port),
				     mask, ctrl);
	if (res)
		return res;

	res = yt921x_reg_toggle_bits(priv, YT921X_VLAN_IGR_FILTER,
				     YT921X_VLAN_IGR_FILTER_PORTn(port),
				     vlan_filtering);
	if (res)
		return res;

	res = yt921x_vlan_aware_set(priv, port, vlan_filtering);
	if (res)
		return res;

	if (bdev && vlan_filtering)
		priv->bridge_pvid[port] = pvid;

	return 0;
}

int
yt921x_vlan_del(struct yt921x_priv *priv, int port, u16 vid)
{
	u64 ctrl64;
	int res;

	res = yt921x_reg64_read(priv, YT921X_VLANn_CTRL(vid), &ctrl64);
	if (res)
		return res;

	ctrl64 &= ~YT921X_VLAN_CTRL_PORTn(port);
	ctrl64 &= ~YT921X_VLAN_CTRL_UNTAG_PORTn(port);

	/* Keep VID=FID mapping tidy when the last member leaves VLAN X.
	 * Keep VID 0 untouched for priority-tagged traffic semantics.
	 */
	if (vid && !(ctrl64 & YT921X_VLAN_CTRL_PORTS_M))
		ctrl64 &= ~(YT921X_VLAN_CTRL_FID_M |
			    YT921X_VLAN_CTRL_SVL_EN);

	return yt921x_reg64_write(priv, YT921X_VLANn_CTRL(vid), ctrl64);
}

int
yt921x_vlan_add(struct yt921x_priv *priv, int port, u16 vid, bool untagged)
{
	u64 mask64;
	u64 ctrl64;

	mask64 = YT921X_VLAN_CTRL_PORTn(port);
	ctrl64 = mask64;

	mask64 |= YT921X_VLAN_CTRL_UNTAG_PORTn(port);
	if (untagged)
		ctrl64 |= YT921X_VLAN_CTRL_UNTAG_PORTn(port);

	/* Program VID=FID for IVL behavior expected by vlan_filtering
	 * bridges. Leave VID 0 unchanged.
	 */
	if (vid) {
		mask64 |= YT921X_VLAN_CTRL_FID_M | YT921X_VLAN_CTRL_SVL_EN;
		ctrl64 |= YT921X_VLAN_CTRL_FID(yt921x_vlan_fid_for_vid(priv,
									vid));
		if (priv->vlan_fid_mode == YT921X_VLAN_FID_MODE_SVL)
			ctrl64 |= YT921X_VLAN_CTRL_SVL_EN;
	}

	return yt921x_reg64_update_bits(priv, YT921X_VLANn_CTRL(vid),
					mask64, ctrl64);
}

static int
yt921x_pvid_clear(struct yt921x_priv *priv, int port)
{
	struct dsa_port *dp = dsa_to_port(&priv->ds, port);
	bool vlan_filtering;
	u32 mask;
	int res;

	vlan_filtering = dsa_port_is_vlan_filtering(dp);

	res = yt921x_port_set_pvid(priv, port,
				   vlan_filtering ? 0 : YT921X_VID_UNAWARE);
	if (res)
		return res;

	if (vlan_filtering) {
		mask = YT921X_PORT_VLAN_CTRL1_CVLAN_DROP_UNTAGGED;
		res = yt921x_reg_set_bits(priv, YT921X_PORTn_VLAN_CTRL1(port),
					  mask);
		if (res)
			return res;
	}

	return 0;
}

static int
yt921x_pvid_set(struct yt921x_priv *priv, int port, u16 vid)
{
	struct dsa_port *dp = dsa_to_port(&priv->ds, port);
	bool vlan_filtering;
	u32 mask;
	int res;

	vlan_filtering = dsa_port_is_vlan_filtering(dp);

	if (vlan_filtering) {
		res = yt921x_port_set_pvid(priv, port, vid);
		if (res)
			return res;
	}

	mask = YT921X_PORT_VLAN_CTRL1_CVLAN_DROP_UNTAGGED;
	res = yt921x_reg_clear_bits(priv, YT921X_PORTn_VLAN_CTRL1(port), mask);
	if (res)
		return res;

	return 0;
}

int
yt921x_dsa_port_vlan_filtering(struct dsa_switch *ds, int port,
			       bool vlan_filtering,
			       struct netlink_ext_ack *extack)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	const u32 regs[] = {
		YT921X_PORTn_VLAN_CTRL(port), YT921X_PORTn_VLAN_CTRL1(port),
		YT921X_VLAN_IGR_FILTER, YT921X_PORTn_IGR_TPID(port),
	};
	u32 saved[ARRAY_SIZE(regs)];
	u16 old_pvid;
	bool restore_failed = false;
	unsigned int i;
	int res;

	if (dsa_is_cpu_port(ds, port))
		return 0;

	mutex_lock(&priv->reg_lock);
	if (vlan_filtering)
		yt921x_qinq_mc_prune_port(priv, port);
	do {
		if (priv->tag_8021q) {
			res = yt921x_8021q_filtering(priv, port, vlan_filtering,
						     extack);
			if (res && res != -EBUSY)
				yt921x_8021q_fault(priv, port);
			break;
		}
		if (priv->bridge_vlan_fault[port]) {
			res = -EIO;
			break;
		}

		for (i = 0; i < ARRAY_SIZE(regs); i++) {
			res = yt921x_reg_read(priv, regs[i], &saved[i]);
			if (res)
				break;
		}
		if (res)
			break;

		old_pvid = priv->bridge_pvid[port];
		res = yt921x_vlan_filtering(priv, port, vlan_filtering);
		if (!res)
			res = yt921x_fdb_flush_port(priv, port, false);
		if (res) {
			priv->bridge_pvid[port] = old_pvid;
			for (i = ARRAY_SIZE(regs); i-- > 0; )
				if (yt921x_reg_write(priv, regs[i], saved[i]))
					restore_failed = true;
			if (restore_failed)
				yt921x_8021q_fault(priv, port);
		}
	} while (0);
	mutex_unlock(&priv->reg_lock);
	if (res)
		YT921X_RECORD_ERR(priv, vlan_config_errors,
				  YT921X_TELEM_STAGE_VLAN_CFG, res, port,
				  vlan_filtering, 0, 0);

	return res;
}

static int
yt921x_standard_vlan_update(struct yt921x_priv *priv, int port,
			    const struct switchdev_obj_port_vlan *vlan, bool add)
{
	struct dsa_port *dp = dsa_to_port(&priv->ds, port);
	u16 vid = vlan->vid;
	struct yt921x_reg_backup regs[] = {
		{ YT921X_VLANn_CTRL(vid) },
		{ YT921X_VLANn_CTRL(vid) + 4 },
		{ YT921X_PORTn_VLAN_CTRL(port) },
		{ YT921X_PORTn_VLAN_CTRL1(port) },
	};
	bool pvid = add && (vlan->flags & BRIDGE_VLAN_INFO_PVID);
	bool update_pvid = dsa_is_user_port(&priv->ds, port) &&
			   (!add || dsa_port_bridge_dev_get(dp)) &&
			   (pvid || priv->bridge_pvid[port] == vid);
	unsigned int count = update_pvid ? ARRAY_SIZE(regs) : 2;
	int res;

	if (priv->bridge_vlan_fault[port])
		return -EIO;
	res = yt921x_save_regs(priv, regs, count);
	if (res)
		return res;

	if (add)
		res = yt921x_vlan_add(priv, port, vid,
				      vlan->flags & BRIDGE_VLAN_INFO_UNTAGGED);
	else
		res = yt921x_vlan_del(priv, port, vid);
	if (!res && update_pvid) {
		res = pvid ? yt921x_pvid_set(priv, port, vid) :
			     yt921x_pvid_clear(priv, port);
		if (!res)
			priv->bridge_pvid[port] = pvid ? vid : 0;
	}
	if (res && yt921x_restore_regs(priv, regs, count))
		yt921x_8021q_fault(priv, port);

	return res;
}

static int
yt921x_dsa_vlan_update(struct dsa_switch *ds, int port,
		       const struct switchdev_obj_port_vlan *vlan, bool add,
		       struct netlink_ext_ack *extack)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	int res;

	if (priv->tag_8021q)
		return yt921x_8021q_bridge_vlan(priv, port, vlan, add, extack);

	mutex_lock(&priv->reg_lock);
	res = yt921x_standard_vlan_update(priv, port, vlan, add);
	mutex_unlock(&priv->reg_lock);
	if (res)
		YT921X_RECORD_ERR(priv, vlan_config_errors,
				  YT921X_TELEM_STAGE_VLAN_CFG, res, port,
				  vlan->vid, add ? vlan->flags : 0, 0);
	return res;
}

int
yt921x_dsa_port_vlan_del(struct dsa_switch *ds, int port,
			 const struct switchdev_obj_port_vlan *vlan)
{
	return yt921x_dsa_vlan_update(ds, port, vlan, false, NULL);
}

int
yt921x_dsa_port_vlan_add(struct dsa_switch *ds, int port,
			 const struct switchdev_obj_port_vlan *vlan,
			 struct netlink_ext_ack *extack)
{
	return yt921x_dsa_vlan_update(ds, port, vlan, true, extack);
}

u32 yt921x_non_cpu_port_mask(const struct yt921x_priv *priv)
{
	return GENMASK(YT921X_PORT_NUM - 1, 0) & ~priv->cpu_ports_mask;
}

int
yt921x_port_isolation_set(struct yt921x_priv *priv, int port, u32 blocked_mask)
{
	u32 mask;

	mask = yt921x_non_cpu_port_mask(priv);

	return yt921x_reg_update_bits(priv, YT921X_PORTn_ISOLATION(port),
				      mask, blocked_mask & mask);
}

int
yt921x_userport_cpu_isolation_set(struct yt921x_priv *priv, int port, int cpu_port)
{
	u32 mask = priv->cpu_ports_mask;
	u32 blocked_mask;

	blocked_mask = mask & ~BIT(cpu_port);

	return yt921x_reg_update_bits(priv, YT921X_PORTn_ISOLATION(port),
				      mask, blocked_mask);
}

int
yt921x_userport_current_cpu_port_get(struct yt921x_priv *priv, int port, int *cpu_port)
{
	u32 allowed_mask;
	u32 val;
	int res;

	res = yt921x_reg_read(priv, YT921X_PORTn_ISOLATION(port), &val);
	if (res)
		return res;

	allowed_mask = priv->cpu_ports_mask & ~val;
	if (hweight16(allowed_mask) != 1)
		return -ENOENT;

	*cpu_port = __ffs(allowed_mask);

	return 0;
}

int yt921x_secondary_cpu_isolation_sync(struct yt921x_priv *priv,
					       int cpu_port)
{
	struct dsa_switch *ds = &priv->ds;
	struct dsa_port *dp;
	u32 blocked_mask;
	u32 allowed_mask;
	int upstream_port;
	int res;

	if (!dsa_is_cpu_port(ds, cpu_port) ||
	    yt921x_is_primary_cpu_port(priv, cpu_port))
		return 0;

#if IS_ENABLED(CONFIG_NET_DSA_YT921X_CR881X)
	if (priv->dt_secondary_conduit_user_mask_valid) {
		allowed_mask = priv->dt_secondary_conduit_user_mask &
			       yt921x_non_cpu_port_mask(priv);
		blocked_mask = yt921x_non_cpu_port_mask(priv) & ~allowed_mask;

		return yt921x_port_isolation_set(priv, cpu_port, blocked_mask);
	}
#endif

	blocked_mask = yt921x_non_cpu_port_mask(priv);
	dsa_switch_for_each_user_port(dp, ds) {
		res = yt921x_userport_current_cpu_port_get(priv, dp->index,
							  &upstream_port);
		if (!res) {
			if (upstream_port == cpu_port)
				blocked_mask &= ~BIT(dp->index);
			continue;
		}
		if (res != -ENOENT)
			return res;

		if (dsa_upstream_port(ds, dp->index) == cpu_port)
			blocked_mask &= ~BIT(dp->index);
	}

	return yt921x_port_isolation_set(priv, cpu_port, blocked_mask);
}

int
yt921x_dsa_conduit_to_cpu_port(struct dsa_switch *ds, struct net_device *conduit,
			       struct netlink_ext_ack *extack)
{
	struct dsa_port *cpu_dp;

	if (!conduit) {
		NL_SET_ERR_MSG_MOD(extack, "Missing conduit device");
		return -EINVAL;
	}

	if (netif_is_lag_master(conduit)) {
		NL_SET_ERR_MSG_MOD(extack, "CPU LAG conduit is not supported");
		return -EOPNOTSUPP;
	}

	cpu_dp = conduit->dsa_ptr;
	if (!cpu_dp || !dsa_port_is_cpu(cpu_dp) || cpu_dp->ds != ds) {
		NL_SET_ERR_MSG_MOD(extack,
				   "Conduit does not map to a local CPU port");
		return -EINVAL;
	}

	return cpu_dp->index;
}

int
yt921x_conduit_fdb_retarget(struct yt921x_priv *priv, int user_port,
			    int old_cpu_port, int new_cpu_port)
{
	int res;

	if (old_cpu_port == new_cpu_port)
		return 0;

	/* Conduit switch can leave stale dynamic CPU-directed entries.
	 * Keep static entries intact to avoid disrupting unrelated user ports.
	 */
	res = yt921x_fdb_flush_port(priv, user_port, false);
	if (res)
		return res;

	res = yt921x_fdb_flush_port(priv, old_cpu_port, false);
	if (res)
		return res;

	return yt921x_fdb_flush_port(priv, new_cpu_port, false);
}

static u32
yt921x_bridge_block_mask(struct yt921x_priv *priv, int port, u16 ports_mask,
			 u32 isolated_mask)
{
	struct yt921x_port *pp = &priv->ports[port];
	u32 blocked_mask;

	/* PORTn_ISOLATION keeps unrelated upper bits. Only the non-CPU
	 * destination field was proven by live register tests.
	 */
	blocked_mask = yt921x_non_cpu_port_mask(priv) & ~ports_mask;

	if (pp->isolated)
		blocked_mask |= isolated_mask;

	if (!pp->hairpin)
		blocked_mask |= BIT(port);
	else
		blocked_mask &= ~BIT(port);

	return blocked_mask;
}

int yt921x_userport_standalone(struct yt921x_priv *priv, int port)
{
	u32 mask;
	u32 blocked_mask;
	int res;

	blocked_mask = yt921x_non_cpu_port_mask(priv);
	res = yt921x_port_isolation_set(priv, port, blocked_mask);
	if (res)
		return res;

	/* Turn off FDB learning to prevent FDB pollution */
	mask = YT921X_PORT_LEARN_DIS;
	res = yt921x_reg_set_bits(priv, YT921X_PORTn_LEARN(port), mask);
	if (res)
		return res;

	/* Turn off VLAN awareness */
	res = yt921x_vlan_aware_set(priv, port, false);
	if (res)
		return res;

	/* Unrelated since learning is off and all packets are trapped;
	 * set it anyway
	 */
	res = yt921x_port_set_pvid(priv, port, YT921X_VID_UNAWARE);
	if (res)
		return res;

	return 0;
}

static int yt921x_userport_bridge(struct yt921x_priv *priv, int port)
{
	u32 mask;
	int res;

	mask = YT921X_PORT_LEARN_DIS;
	res = yt921x_reg_clear_bits(priv, YT921X_PORTn_LEARN(port), mask);
	if (res)
		return res;

	return 0;
}

static int yt921x_isolate(struct yt921x_priv *priv, int port)
{
	u32 mask;
	int res;

	mask = BIT(port);
	for (int i = 0; i < YT921X_PORT_NUM; i++) {
		if ((BIT(i) & priv->cpu_ports_mask) || i == port)
			continue;

		res = yt921x_reg_set_bits(priv, YT921X_PORTn_ISOLATION(i),
					  mask);
		if (res)
			return res;
	}

	return 0;
}

/* Make sure to include the CPU port in ports_mask, or your bridge will
 * not have it.
 */
static int yt921x_bridge(struct yt921x_priv *priv, u16 ports_mask)
{
	unsigned long targets_mask = ports_mask & ~priv->cpu_ports_mask;
	u32 isolated_mask;
	u32 blocked_mask;
	int port;
	int res;

	isolated_mask = 0;
	for_each_set_bit(port, &targets_mask, YT921X_PORT_NUM) {
		struct yt921x_port *pp = &priv->ports[port];

		if (pp->isolated)
			isolated_mask |= BIT(port);
	}

	/* Block from non-cpu bridge ports ... */
	for_each_set_bit(port, &targets_mask, YT921X_PORT_NUM) {
		blocked_mask = yt921x_bridge_block_mask(priv, port, ports_mask,
							isolated_mask);

		res = yt921x_port_isolation_set(priv, port, blocked_mask);
		if (res)
			return res;
	}

	return 0;
}

static int yt921x_bridge_leave(struct yt921x_priv *priv, int port)
{
	int res;

	res = yt921x_userport_standalone(priv, port);
	if (res)
		return res;

	res = yt921x_isolate(priv, port);
	if (res)
		return res;

	return 0;
}

static int
yt921x_bridge_join(struct yt921x_priv *priv, int port, u16 ports_mask)
{
	int res;

	res = yt921x_userport_bridge(priv, port);
	if (res)
		return res;

	res = yt921x_bridge(priv, ports_mask);
	if (res)
		return res;

	return 0;
}

static u32
yt921x_dsa_bridge_ports(struct dsa_switch *ds, const struct net_device *bdev)
{
	struct dsa_port *dp;
	u32 mask = 0;

	dsa_switch_for_each_user_port(dp, ds)
		if (dsa_port_offloads_bridge_dev(dp, bdev))
			mask |= BIT(dp->index);

	return mask;
}

static int yt921x_sync_mrouter_masks_locked(struct yt921x_priv *priv)
{
	struct dsa_switch *ds = &priv->ds;
	struct dsa_port *dp;
	u32 router_mask;
	int res;

	router_mask = priv->cpu_ports_mask & YT921X_MCAST_STATIC_ROUTER_PORT_M;

	dsa_switch_for_each_user_port(dp, ds) {
		if (priv->ports[dp->index].mrouter &&
		    dsa_port_bridge_dev_get(dp))
			router_mask |= BIT(dp->index);
	}

	res = yt921x_reg_update_bits(priv, YT921X_MCAST_STATIC_ROUTER_PORT,
				     YT921X_MCAST_STATIC_ROUTER_PORT_M,
				     router_mask);
	if (res)
		return res;

	/* Dynamic learning is independent devlink policy. The bridge owns
	 * static routers and their exceptions to unknown multicast flooding.
	 */
	return yt921x_refresh_flood_masks_locked(priv);
}

struct yt921x_bridge_backup {
	struct yt921x_reg_backup regs[YT921X_PORT_NUM + 6];
	unsigned int count;
	bool isolated, hairpin;
	bool ucast, mcast, bcast;
	u16 ucast_base, mcast_base, bcast_base;
};

static int
yt921x_bridge_save(struct yt921x_priv *priv, int port, unsigned long flags,
		    u16 peers, struct yt921x_bridge_backup *old)
{
	struct yt921x_port *pp = &priv->ports[port];
	struct yt921x_reg_backup *regs = old->regs;
	unsigned int n = 0;

	if (priv->bridge_vlan_fault[port])
		return -EIO;
	old->isolated = pp->isolated;
	old->hairpin = pp->hairpin;
	old->ucast = pp->ucast_flood;
	old->mcast = pp->mcast_flood;
	old->bcast = pp->bcast_flood;
	old->ucast_base = priv->flood_unk_ucast_base_mask;
	old->mcast_base = priv->flood_mcast_base_mask;
	old->bcast_base = priv->flood_bcast_base_mask;

	if (flags & BR_LEARNING) {
		regs[n++].reg = YT921X_PORTn_LEARN(port);
		regs[n++].reg = YT921X_L2_FDB_AGING_PORT_EN;
	}
	for (int i = 0; i < YT921X_PORT_NUM; i++)
		if (peers & ~priv->cpu_ports_mask & BIT(i))
			regs[n++].reg = YT921X_PORTn_ISOLATION(i);
	if (flags & (BR_FLOOD | BR_MCAST_FLOOD | BR_BCAST_FLOOD)) {
		regs[n++].reg = YT921X_FILTER_UNK_UCAST;
		regs[n++].reg = YT921X_FILTER_UNK_MCAST;
		regs[n++].reg = YT921X_FILTER_MCAST;
		regs[n++].reg = YT921X_FILTER_BCAST;
	}
	old->count = n;
	return yt921x_save_regs(priv, regs, n);
}

static void
yt921x_bridge_restore(struct yt921x_priv *priv, int port,
		       const struct yt921x_bridge_backup *old)
{
	struct yt921x_port *pp = &priv->ports[port];

	pp->isolated = old->isolated;
	pp->hairpin = old->hairpin;
	pp->ucast_flood = old->ucast;
	pp->mcast_flood = old->mcast;
	pp->bcast_flood = old->bcast;
	priv->flood_unk_ucast_base_mask = old->ucast_base;
	priv->flood_mcast_base_mask = old->mcast_base;
	priv->flood_bcast_base_mask = old->bcast_base;
	if (yt921x_restore_regs(priv, old->regs, old->count))
		yt921x_8021q_fault(priv, port);
}

static int
yt921x_bridge_flags(struct yt921x_priv *priv, int port,
		    struct switchdev_brport_flags flags, u16 peers)
{
	struct yt921x_port *pp = &priv->ports[port];
	u32 mask;
	int res;

	if (flags.mask & BR_LEARNING) {
		bool learning = flags.val & BR_LEARNING;

		mask = YT921X_PORT_LEARN_DIS;
		res = yt921x_reg_toggle_bits(priv, YT921X_PORTn_LEARN(port),
					     mask, !learning);
		if (res)
			return res;

		res = yt921x_l2_fdb_aging_port_en_set(priv, port, learning);
		if (res)
			return res;

		if (!learning) {
			res = yt921x_fdb_flush_port(priv, port, false);
			if (res)
				return res;
		}
	}

	if (flags.mask & BR_HAIRPIN_MODE)
		pp->hairpin = flags.val & BR_HAIRPIN_MODE;
	if (flags.mask & BR_ISOLATED) {
		if (flags.val & BR_ISOLATED)
			yt921x_qinq_mc_prune_port(priv, port);
		pp->isolated = flags.val & BR_ISOLATED;
	}
	if (peers) {
		res = yt921x_bridge(priv, peers | priv->cpu_ports_mask);
		if (res)
			return res;
	}

	if (flags.mask & (BR_FLOOD | BR_MCAST_FLOOD | BR_BCAST_FLOOD)) {
		if (flags.mask & BR_FLOOD)
			pp->ucast_flood = flags.val & BR_FLOOD;
		if (flags.mask & BR_MCAST_FLOOD)
			pp->mcast_flood = flags.val & BR_MCAST_FLOOD;
		if (flags.mask & BR_BCAST_FLOOD)
			pp->bcast_flood = flags.val & BR_BCAST_FLOOD;

		return yt921x_refresh_flood_masks_locked(priv);
	}

	return 0;
}

int
yt921x_dsa_port_pre_bridge_flags(struct dsa_switch *ds, int port,
				 struct switchdev_brport_flags flags,
				 struct netlink_ext_ack *extack)
{
	(void)extack;

	if (flags.mask & ~(BR_HAIRPIN_MODE | BR_LEARNING |
			   BR_FLOOD | BR_MCAST_FLOOD | BR_BCAST_FLOOD |
			   BR_ISOLATED))
		return -EINVAL;
	return 0;
}

int
yt921x_dsa_port_bridge_flags(struct dsa_switch *ds, int port,
			     struct switchdev_brport_flags flags,
			     struct netlink_ext_ack *extack)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct yt921x_bridge_backup old;
	struct net_device *bdev;
	u16 peers = 0;
	int res;

	if (dsa_is_cpu_port(ds, port))
		return 0;

	bdev = dsa_port_bridge_dev_get(dsa_to_port(ds, port));
	if (bdev && (flags.mask & (BR_HAIRPIN_MODE | BR_ISOLATED)))
		peers = yt921x_dsa_bridge_ports(ds, bdev);

	mutex_lock(&priv->reg_lock);
	res = yt921x_bridge_save(priv, port, flags.mask, peers, &old);
	if (!res) {
		res = yt921x_bridge_flags(priv, port, flags, peers);
		if (res)
			yt921x_bridge_restore(priv, port, &old);
	}
	mutex_unlock(&priv->reg_lock);

	return res;
}

int yt921x_dsa_port_mrouter(struct dsa_switch *ds, int port, bool mrouter)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	bool old_mrouter;
	int res;

	if (dsa_is_cpu_port(ds, port))
		return 0;

	mutex_lock(&priv->reg_lock);
	old_mrouter = priv->ports[port].mrouter;
	priv->ports[port].mrouter = mrouter;
	res = yt921x_sync_mrouter_masks_locked(priv);
	if (res) {
		priv->ports[port].mrouter = old_mrouter;
		if (yt921x_sync_mrouter_masks_locked(priv))
			dev_err(yt921x_dev(priv), "Failed to restore router policy\n");
	}
	mutex_unlock(&priv->reg_lock);

	return res;
}

void
yt921x_dsa_port_bridge_leave(struct dsa_switch *ds, int port,
			     struct dsa_bridge bridge)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct device *dev = yt921x_dev(priv);
	int res;

	if (dsa_is_cpu_port(ds, port))
		return;

	mutex_lock(&priv->reg_lock);
	yt921x_qinq_mc_prune_port(priv, port);
	mutex_unlock(&priv->reg_lock);

	if (priv->tag_8021q)
		dsa_tag_8021q_bridge_leave(ds, port, bridge);

	mutex_lock(&priv->reg_lock);
	if (priv->tag_8021q)
		res = yt921x_8021q_standalone(priv, port);
	else
		res = yt921x_bridge_leave(priv, port);
	/* Standalone closes this port's outgoing matrix. Also remove it as
	 * a destination from its former peers before another bridge can use
	 * it; QinQ unaware domains rely on this ingress isolation too.
	 */
	if (!res && priv->tag_8021q)
		res = yt921x_isolate(priv, port);
	if (!res) {
		priv->ports[port].mrouter = false;
		res = yt921x_sync_mrouter_masks_locked(priv);
	}
	if (res)
		yt921x_8021q_fault(priv, port);
	mutex_unlock(&priv->reg_lock);

	if (res)
		dev_err(dev, "Failed to %s port %d: %i\n", "unbridge",
			port, res);
}

int
yt921x_dsa_port_bridge_join(struct dsa_switch *ds, int port,
			    struct dsa_bridge bridge, bool *tx_fwd_offload,
			    struct netlink_ext_ack *extack)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct yt921x_bridge_backup old;
	struct net_device *brport;
	u16 ports_mask;
	int res;

	if (dsa_is_cpu_port(ds, port))
		return 0;

	if (priv->qinq) {
		res = yt921x_direct_vlan_join_check(priv, port, extack);
		if (res)
			return res;
	}

	if (priv->tag_8021q) {
		struct dsa_port *dp = dsa_to_port(ds, port), *other;

		/* A shared bridge VID cannot encode which conduit owns the copy. */
		if (!priv->qinq) {
			dsa_switch_for_each_user_port(other, ds) {
				if (other != dp &&
				    dsa_port_offloads_bridge_dev(other, bridge.dev) &&
				    other->cpu_dp != dp->cpu_dp) {
					NL_SET_ERR_MSG_MOD(extack, "Experimental transport cannot bridge across CPU conduits");
					return -EOPNOTSUPP;
				}
			}
		}
		res = dsa_tag_8021q_bridge_join(ds, port, bridge,
					      tx_fwd_offload, extack);
		if (res)
			return res;

		/* The QinQ tagger replicates CPU-originated bridge traffic in
		 * Linux and rejects frames marked as hardware-forwarded.
		 */
		if (priv->qinq)
			*tx_fwd_offload = false;
	}

	ports_mask = yt921x_dsa_bridge_ports(ds, bridge.dev);
	ports_mask |= priv->cpu_ports_mask;

	brport = dsa_port_to_bridge_port(dsa_to_port(ds, port));
	mutex_lock(&priv->reg_lock);
	res = yt921x_bridge_save(priv, port, BR_LEARNING | BR_FLOOD, ports_mask, &old);
	if (res)
		goto out;

	priv->ports[port].isolated = br_port_flag_is_set(brport, BR_ISOLATED);
	priv->ports[port].hairpin = br_port_flag_is_set(brport, BR_HAIRPIN_MODE);
	if (priv->qinq)
		res = yt921x_qinq_restore_standalone(priv, port);
	else
		res = 0;
	if (!res)
		res = yt921x_bridge_join(priv, port, ports_mask);
	/* Standalone QinQ ports already have DSA filtering enabled. Joining
	 * an aware bridge can therefore skip port_vlan_filtering(), although
	 * our customer-VLAN state still needs to follow the new bridge.
	 */
	if (!res && priv->qinq)
		res = yt921x_8021q_filtering(priv, port,
					   br_vlan_enabled(bridge.dev), extack);
	if (!res)
		res = yt921x_refresh_flood_masks_locked(priv);
	if (res)
		yt921x_bridge_restore(priv, port, &old);
out:
	if (res && priv->tag_8021q && !priv->bridge_vlan_fault[port])
		yt921x_8021q_fault(priv, port);
	mutex_unlock(&priv->reg_lock);
	if (res && priv->tag_8021q)
		dsa_tag_8021q_bridge_leave(ds, port, bridge);

	return res;
}
