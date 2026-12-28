// SPDX-License-Identifier: GPL-2.0-only

#include <linux/dsa/qinq_mcast.h>
#include <linux/dsa/yt921x_qinq.h>
#include <linux/rtnetlink.h>

#include "yt921x_internal.h"

#define YT921X_MC_BLOCK		YT921X_QINQ_MC_ACL_BLOCK
#define YT921X_MC_CPU		8
#define YT921X_MC_NUM_PORTS	3
#define YT921X_MC_PORTS		GENMASK(YT921X_MC_NUM_PORTS - 1, 0)
#define YT921X_MC_SVID		4000
#define YT921X_MC_SLICES	3
#define YT921X_MC_GROUPS		(YT921X_ACL_ENT_PER_BLK / YT921X_MC_SLICES)

static bool qinq_multicast;
module_param(qinq_multicast, bool, 0444);
MODULE_PARM_DESC(qinq_multicast, "Enable experimental routed IPv4 QinQ multicast replication");

struct yt921x_mc_rule {
	__be32 group;
	int ifindex;
	u16 vid;
	u16 cvid;
	u8 ports;
};

struct yt921x_qinq_mc {
	struct yt921x_priv *priv;
	struct notifier_block notifier;
	struct delayed_work work;
	/* Access from ECM and bridge notifications cannot sleep. */
	spinlock_t lock;
	u32 generation;
	struct yt921x_mc_rule requests[YT921X_MC_GROUPS];
	struct yt921x_mc_rule ready[YT921X_MC_GROUPS];
	/* Verified hardware contents, serialized by reg_lock. */
	struct yt921x_mc_rule rules[YT921X_MC_GROUPS];
	struct yt921x_mc_rule pruned[YT921X_MC_NUM_PORTS][YT921X_MC_GROUPS];
	u8 recovering;
};

static bool yt921x_mc_same_rule(const struct yt921x_mc_rule *a,
			      const struct yt921x_mc_rule *b)
{
	return a->group == b->group && a->ifindex == b->ifindex &&
	       a->vid == b->vid && a->cvid == b->cvid && a->ports == b->ports;
}

static void yt921x_mc_slice(const struct yt921x_mc_rule *rule,
			   unsigned int slice, u64 *key, u64 *mask)
{
	u32 value, fields, type;

	switch (slice) {
	case 0:
		type = YT921X_ACL_TYPE_VLAN;
		value = YT921X_ACL_BINa_VLAN_STAG_FMT(2) |
			YT921X_ACL_BINa_VLAN_CTAG_FMT(2) |
			YT921X_ACL_BINa_VLAN_SVID(YT921X_MC_SVID) |
			YT921X_ACL_BINa_VLAN_CVID(rule->cvid);
		fields = YT921X_ACL_BINa_VLAN_STAG_FMT_M |
			 YT921X_ACL_BINa_VLAN_CTAG_FMT_M |
			 YT921X_ACL_BINa_VLAN_SVID_M |
			 YT921X_ACL_BINa_VLAN_CVID_M;
		break;
	case 1:
		type = YT921X_ACL_TYPE_ETH_TYPE;
		value = FIELD_PREP(YT921X_ACL_BINa_ETH_TYPE_ETH_TYPE_M, ETH_P_IP);
		fields = YT921X_ACL_BINa_ETH_TYPE_ETH_TYPE_M;
		break;
	default:
		type = YT921X_ACL_TYPE_IPV4_DA;
		value = ntohl(rule->group);
		fields = U32_MAX;
		break;
	}

	*key = ((u64)(YT921X_ACL_KEYb_SPORTn(YT921X_MC_CPU) |
		      YT921X_ACL_KEYb_TYPE(type)) << 32) | value;
	/* The ingress bitmap and key type are selectors in the key word.
	 * The hardware mask holds only the matching fields.
	 */
	*mask = fields;
}

static int yt921x_mc_slot(struct yt921x_priv *priv, unsigned int slot,
			  u64 key, u64 mask, u32 redirect, bool readback)
{
	u32 action[3] = { 0, 0, redirect };
	u32 reg = YT921X_ACLn_ACT(YT921X_MC_BLOCK * YT921X_ACL_ENT_PER_BLK + slot);
	u64 value;
	u32 word;
	int ret, i;

	if (!readback) {
		ret = yt921x_reg64_write(priv, YT921X_ACLn_KEYm(YT921X_MC_BLOCK, slot),
					 key);
		if (!ret)
			ret = yt921x_reg64_write(priv, YT921X_ACLn_MASKm(YT921X_MC_BLOCK, slot),
						 mask);
		if (!ret)
			ret = yt921x_reg96_write(priv, reg, action);
		return ret;
	}

	ret = yt921x_reg64_read(priv, YT921X_ACLn_KEYm(YT921X_MC_BLOCK, slot), &value);
	if (ret)
		return ret;
	if (value != key) {
		dev_err(yt921x_dev(priv), "QinQ multicast ACL slot %u key %016llx expected %016llx\n",
			slot, value, key);
		return -EIO;
	}
	ret = yt921x_reg64_read(priv, YT921X_ACLn_MASKm(YT921X_MC_BLOCK, slot), &value);
	if (ret)
		return ret;
	if (value != mask) {
		dev_err(yt921x_dev(priv), "QinQ multicast ACL slot %u mask %016llx expected %016llx\n",
			slot, value, mask);
		return -EIO;
	}
	for (i = 0; i < ARRAY_SIZE(action); i++) {
		ret = yt921x_reg_read(priv, reg + 4 * i, &word);
		if (ret)
			return ret;
		if (word != action[i]) {
			dev_err(yt921x_dev(priv), "QinQ multicast ACL slot %u action[%d] %08x expected %08x\n",
				slot, i, word, action[i]);
			return -EIO;
		}
	}
	return 0;
}

static int yt921x_mc_program(struct yt921x_priv *priv,
			     const struct yt921x_mc_rule *rules, bool readback)
{
	u32 block = YT921X_ACL_BLK_CMD_BLKID(YT921X_MC_BLOCK);
	u32 ctrl = 0, actual;
	unsigned int i, slice;
	int ret;

	lockdep_assert_held(&priv->reg_lock);
	ret = yt921x_reg_write(priv, YT921X_ACL_BLK_CMD,
			       block | (readback ? 0 : YT921X_ACL_BLK_CMD_MODIFY));
	if (ret)
		return ret;
	if (!readback) {
		ret = yt921x_reg_write(priv, YT921X_ACL_BLK_KEEP, 0);
		if (ret)
			return ret;
	}

	for (i = 0; i < YT921X_MC_GROUPS; i++) {
		unsigned int start = i * YT921X_MC_SLICES;
		u32 redirect;

		if (!rules[i].ports)
			continue;
		redirect = YT921X_ACL_ACTc_REDIR_EN | YT921X_ACL_ACTc_REDIR_STEER |
			   YT921X_ACL_ACTc_REDIR_DPORTS(rules[i].ports);
		for (slice = 0; slice < YT921X_MC_SLICES; slice++) {
			unsigned int slot = start + slice;
			u64 key, mask;

			yt921x_mc_slice(&rules[i], slice, &key, &mask);
			ret = yt921x_mc_slot(priv, slot, key, mask,
					     slice ? 0 : redirect, readback);
			if (ret)
				return ret;
			ctrl |= YT921X_ACL_ENTRY_ENm(slot) |
				YT921X_ACL_ENTRY_GRPIDm(slot, start);
		}
	}

	if (readback) {
		ret = yt921x_reg_read(priv, YT921X_ACLn_ENTRY(YT921X_MC_BLOCK), &actual);
		if (ret)
			return ret;
		if (actual != ctrl) {
			dev_err(yt921x_dev(priv), "QinQ multicast ACL control %08x expected %08x\n",
				actual, ctrl);
			return -EIO;
		}
		return 0;
	}

	ret = yt921x_reg_write(priv, YT921X_ACLn_ENTRY(YT921X_MC_BLOCK), ctrl);
	if (ret)
		return ret;
	return yt921x_reg_write(priv, YT921X_ACL_BLK_CMD, block);
}

static void yt921x_mc_invalidate(struct yt921x_qinq_mc *mc, __be32 group)
{
	unsigned int i;

	spin_lock_bh(&mc->lock);
	mc->generation++;
	for (i = 0; i < YT921X_MC_GROUPS; i++)
		if (!group || group == mc->ready[i].group)
			mc->ready[i] = (struct yt921x_mc_rule){};
	spin_unlock_bh(&mc->lock);
}

/* Notify ECM only after removing or changing the old hardware destination. */
static void yt921x_mc_commit(struct yt921x_qinq_mc *mc,
			     struct yt921x_mc_rule *rules)
{
	struct yt921x_mc_rule empty[YT921X_MC_GROUPS] = {};
	struct yt921x_priv *priv = mc->priv;
	unsigned int i;
	int ret;

	ret = yt921x_mc_program(priv, rules, false);
	if (!ret)
		ret = yt921x_mc_program(priv, rules, true);
	if (ret) {
		WRITE_ONCE(priv->ds.qinq_ipv4_mc_enabled, false);
		yt921x_mc_invalidate(mc, 0);
		dev_err(yt921x_dev(priv), "QinQ multicast ACL commit failed: %d\n", ret);
		/* The multicast block stays reserved even after an I/O error. */
		ret = yt921x_mc_program(priv, empty, false);
		if (!ret)
			ret = yt921x_mc_program(priv, empty, true);
		if (ret)
			dev_err(yt921x_dev(priv), "QinQ multicast ACL disable failed: %d\n",
				ret);
		memcpy(rules, empty, sizeof(empty));
	}

	for (i = 0; i < YT921X_MC_GROUPS; i++)
		if (mc->rules[i].group && !yt921x_mc_same_rule(&mc->rules[i], &rules[i]))
			br_qinq_mc_notify(BR_QINQ_MC_WITHDRAWN, mc->rules[i].group);
	memcpy(mc->rules, rules, sizeof(mc->rules));
}

/* Called under RCU with the complete receiver list from the bridge. */
static bool yt921x_mc_target(struct yt921x_priv *priv, struct net_device *br,
			     const u32 *ifindices, unsigned int count,
			     struct yt921x_mc_rule *rule)
{
	struct list_head *iter = &br->adj_list.lower;
	struct net_device *lower;

	if (!count || count > YT921X_MC_NUM_PORTS ||
	    (rule->vid && (!dsa_yt921x_qinq_customer_vid_valid(&priv->ds, rule->vid) ||
			  br_mst_enabled(br))))
		return false;

	rule->ports = 0;
	rule->cvid = 0;
	while ((lower = netdev_next_lower_dev_rcu(br, &iter))) {
		struct dsa_port *dp, *cpu;
		unsigned int i;
		u16 cvid;

		if (!dsa_user_dev_check(lower) || netdev_master_upper_dev_get_rcu(lower) != br)
			return false;
		dp = dsa_port_from_netdev(lower);
		if (IS_ERR_OR_NULL(dp) || dp->ds != &priv->ds ||
		    !(BIT(dp->index) & YT921X_MC_PORTS))
			return false;
		cpu = READ_ONCE(dp->cpu_dp);
		if (rule->vid) {
			struct bridge_vlan_info info;

			for (i = 0; i < count; i++)
				if (ifindices[i] == lower->ifindex)
					break;
			if (i == count)
				continue;
			if (!cpu || cpu->index != YT921X_MC_CPU ||
			    !READ_ONCE(priv->bridge_vlan_filtering[dp->index]) ||
			    READ_ONCE(priv->bridge_vlan_fault[dp->index]) ||
			    !netif_running(lower) || !netif_carrier_ok(lower) ||
			    READ_ONCE(dp->stp_state) != BR_STATE_FORWARDING ||
			    br_vlan_get_info_rcu(lower, rule->vid, &info) ||
			    !(info.flags & BRIDGE_VLAN_INFO_UNTAGGED))
				return false;
			rule->cvid = rule->vid;
			rule->ports |= BIT(dp->index);
			continue;
		}
		cvid = READ_ONCE(priv->tag_8021q_pvid[dp->index]);
		if (!cpu || cpu->index != YT921X_MC_CPU || !cvid ||
		    cvid == dsa_tag_8021q_standalone_vid(dp) ||
		    READ_ONCE(priv->bridge_vlan_filtering[dp->index]) ||
		    READ_ONCE(priv->bridge_vlan_fault[dp->index]) ||
		    (rule->cvid && rule->cvid != cvid))
			return false;
		rule->cvid = cvid;
		for (i = 0; i < count; i++) {
			if (ifindices[i] != lower->ifindex)
				continue;
			if (!netif_running(lower) || !netif_carrier_ok(lower) ||
			    READ_ONCE(dp->stp_state) != BR_STATE_FORWARDING)
				return false;
			rule->ports |= BIT(dp->index);
		}
	}
	return hweight8(rule->ports) == count;
}

bool yt921x_qinq_mc_path(struct dsa_switch *ds, struct net_device *out,
			__be32 group, const u32 *ifindices, unsigned int count,
			struct dsa_qinq_ipv4_mc_path *path)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct yt921x_mc_rule rule = { .group = group, .ifindex = out->ifindex };
	struct yt921x_qinq_mc *mc = READ_ONCE(priv->qinq_mc);
	struct net_device *br;
	struct dsa_port *cpu;
	unsigned int i;
	int free = -1;

	if (!mc || !READ_ONCE(ds->qinq_ipv4_mc_enabled))
		return false;
	br = dsa_qinq_ipv4_mc_output_bridge(out, &rule.vid);
	if (!br || !yt921x_mc_target(priv, br, ifindices, count, &rule))
		return false;

	spin_lock_bh(&mc->lock);
	for (i = 0; i < YT921X_MC_GROUPS; i++) {
		if (yt921x_mc_same_rule(&mc->ready[i], &rule)) {
			cpu = dsa_to_port(ds, YT921X_MC_CPU);
			path->conduit = READ_ONCE(cpu->conduit);
			path->vlan[0] = (ETH_P_8021AD << 16) | YT921X_MC_SVID;
			path->vlan[1] = (ETH_P_8021Q << 16) | rule.cvid;
			spin_unlock_bh(&mc->lock);
			return true;
		}
		if (!mc->requests[i].group && free < 0)
			free = i;
		if (mc->requests[i].group == group && mc->requests[i].ifindex == out->ifindex)
			free = i;
	}
	if (free >= 0)
		mc->requests[free] = rule;
	spin_unlock_bh(&mc->lock);
	if (free >= 0)
		queue_delayed_work(system_wq, &mc->work, 0);
	return false;
}

static bool yt921x_mc_resolve(struct yt921x_priv *priv, struct yt921x_mc_rule *rule)
{
	struct net_device *out, *br;
	u32 ifindices[YT921X_MC_NUM_PORTS];
	u16 vid;
	u64 vlan;
	int count;
	bool ok = false;
	u32 members;

	rcu_read_lock();
	out = dev_get_by_index_rcu(&init_net, rule->ifindex);
	br = out ? dsa_qinq_ipv4_mc_output_bridge(out, &vid) : NULL;
	if (br && rule->vid == vid) {
		count = br_qinq_ipv4_mc_members_vlan(br, rule->group, vid, ifindices,
						    ARRAY_SIZE(ifindices));
		if (count > 0)
			ok = yt921x_mc_target(priv, br, ifindices, count, rule);
	}
	rcu_read_unlock();
	if (!ok || yt921x_reg64_read(priv, YT921X_VLANn_CTRL(rule->cvid), &vlan))
		return false;
	/* The routed VLAN must also be installed on the CPU conduit. */
	members = rule->ports | (rule->vid ? BIT(YT921X_MC_CPU) : 0);
	return (FIELD_GET(YT921X_VLAN_CTRL_PORTS_M, vlan) & members) == members &&
	       (FIELD_GET(YT921X_VLAN_CTRL_UNTAG_PORTS_M, vlan) & rule->ports) == rule->ports;
}

static void yt921x_mc_reconcile(struct work_struct *work)
{
	struct yt921x_qinq_mc *mc = container_of(to_delayed_work(work),
					       struct yt921x_qinq_mc, work);
	struct yt921x_mc_rule requests[YT921X_MC_GROUPS * (1 + YT921X_MC_NUM_PORTS)];
	struct yt921x_mc_rule rules[YT921X_MC_GROUPS];
	unsigned int n = YT921X_MC_GROUPS;
	struct yt921x_priv *priv = mc->priv;
	u32 generation;
	unsigned int i, j;
	bool changed = false;

	if (!READ_ONCE(priv->ds.qinq_ipv4_mc_enabled))
		return;
	/* Teardown can wait for this worker while holding RTNL. */
	if (!rtnl_trylock()) {
		queue_delayed_work(system_wq, &mc->work, 1);
		return;
	}

	mutex_lock(&priv->reg_lock);
	if (!READ_ONCE(priv->ds.qinq_ipv4_mc_enabled))
		goto unlock;
	spin_lock_bh(&mc->lock);
	generation = mc->generation;
	memcpy(requests, mc->requests, sizeof(mc->requests));
	memset(mc->requests, 0, sizeof(mc->requests));
	spin_unlock_bh(&mc->lock);

	for (i = 0; i < YT921X_MC_NUM_PORTS; i++) {
		if (!(mc->recovering & BIT(i)))
			continue;
		memcpy(&requests[n], mc->pruned[i], sizeof(mc->pruned[i]));
		n += YT921X_MC_GROUPS;
		memset(mc->pruned[i], 0, sizeof(mc->pruned[i]));
	}
	mc->recovering = 0;
	memcpy(rules, mc->rules, sizeof(rules));
	for (i = 0; i < ARRAY_SIZE(rules); i++)
		if (rules[i].group && !yt921x_mc_resolve(priv, &rules[i]))
			rules[i] = (struct yt921x_mc_rule){};
	for (i = 0; i < n; i++) {
		struct yt921x_mc_rule *req = &requests[i];
		int free = -1;

		if (!req->group || !yt921x_mc_resolve(priv, req))
			continue;
		for (j = 0; j < ARRAY_SIZE(rules); j++) {
			if (!rules[j].group && free < 0)
				free = j;
			if (rules[j].group == req->group && rules[j].cvid == req->cvid)
				break;
		}
		if (j == ARRAY_SIZE(rules) && free >= 0)
			rules[free] = *req;
	}

	spin_lock_bh(&mc->lock);
	for (i = 0; i < ARRAY_SIZE(rules); i++) {
		if (yt921x_mc_same_rule(&mc->rules[i], &rules[i]))
			continue;
		mc->ready[i] = (struct yt921x_mc_rule){};
		changed = true;
	}
	spin_unlock_bh(&mc->lock);
	if (changed)
		yt921x_mc_commit(mc, rules);

	spin_lock_bh(&mc->lock);
	if (generation == mc->generation && READ_ONCE(priv->ds.qinq_ipv4_mc_enabled))
		memcpy(mc->ready, mc->rules, sizeof(mc->ready));
	spin_unlock_bh(&mc->lock);
unlock:
	mutex_unlock(&priv->reg_lock);
	rtnl_unlock();
}

static int yt921x_mc_event(struct notifier_block *nb, unsigned long event, void *data)
{
	struct yt921x_qinq_mc *mc = container_of(nb, struct yt921x_qinq_mc, notifier);

	if (event == BR_QINQ_MC_POLICY && READ_ONCE(mc->priv->ds.qinq_ipv4_mc_enabled)) {
		yt921x_mc_invalidate(mc, *(__be32 *)data);
		queue_delayed_work(system_wq, &mc->work, 0);
	}
	return NOTIFY_DONE;
}

static void yt921x_mc_prune(struct yt921x_priv *priv, u32 ports, u16 vid)
{
	struct yt921x_qinq_mc *mc = priv->qinq_mc;
	struct yt921x_mc_rule rules[YT921X_MC_GROUPS];
	bool changed = false;
	unsigned int i;

	if (!mc)
		return;
	lockdep_assert_held(&priv->reg_lock);
	memcpy(rules, mc->rules, sizeof(rules));
	for (i = 0; i < ARRAY_SIZE(rules); i++) {
		if (!(rules[i].ports & ports) || (vid && rules[i].vid != vid))
			continue;
		yt921x_mc_invalidate(mc, rules[i].group);
		rules[i] = (struct yt921x_mc_rule){};
		changed = true;
	}
	if (changed)
		yt921x_mc_commit(mc, rules);
}

void yt921x_qinq_mc_prune_port(struct yt921x_priv *priv, int port)
{
	yt921x_mc_prune(priv, BIT(port), 0);
}

void yt921x_qinq_mc_prune_vlan(struct yt921x_priv *priv, u16 vid)
{
	yt921x_mc_prune(priv, YT921X_MC_PORTS, vid);
}

/* RTNL serializes reconciliation with DSA publishing dp->stp_state after
 * this callback. Retain identities only. Both reduced and withdrawn groups
 * must be resolved against the live MDB when the port forwards again.
 */
void yt921x_qinq_mc_stp(struct yt921x_priv *priv, int port, bool forwarding)
{
	struct yt921x_qinq_mc *mc = priv->qinq_mc;

	lockdep_assert_held(&priv->reg_lock);
	if (!mc || port < 0 || port >= YT921X_MC_NUM_PORTS ||
	    !READ_ONCE(priv->ds.qinq_ipv4_mc_enabled))
		return;

	if (!forwarding) {
		mc->recovering &= ~BIT(port);
		for (int i = 0; i < YT921X_MC_GROUPS; i++) {
			const struct yt921x_mc_rule *r = &mc->rules[i];

			if (r->ports & BIT(port))
				mc->pruned[port][i] = (struct yt921x_mc_rule){
					.group = r->group, .ifindex = r->ifindex, .vid = r->vid,
				};
		}
		yt921x_qinq_mc_prune_port(priv, port);
		return;
	}

	mc->recovering |= BIT(port);
	yt921x_mc_invalidate(mc, 0);
	mod_delayed_work(system_wq, &mc->work, 0);
}

void yt921x_qinq_mc_start(struct yt921x_priv *priv)
{
	struct yt921x_qinq_mc *mc;
	u32 ctrl;
	int ret;

	if (!priv->qinq || !qinq_multicast)
		return;
	mutex_lock(&priv->reg_lock);
	ret = yt921x_reg_read(priv, YT921X_ACLn_ENTRY(YT921X_MC_BLOCK), &ctrl);
	mutex_unlock(&priv->reg_lock);
	if (ret || ctrl) {
		dev_warn(yt921x_dev(priv), "QinQ multicast ACL block unavailable\n");
		return;
	}
	mc = devm_kzalloc(yt921x_dev(priv), sizeof(*mc), GFP_KERNEL);
	if (!mc)
		return;
	mc->priv = priv;
	spin_lock_init(&mc->lock);
	INIT_DELAYED_WORK(&mc->work, yt921x_mc_reconcile);
	mc->notifier.notifier_call = yt921x_mc_event;
	ret = br_qinq_mc_register(&mc->notifier);
	if (ret) {
		dev_warn(yt921x_dev(priv), "QinQ multicast notifier unavailable: %d\n", ret);
		devm_kfree(yt921x_dev(priv), mc);
		return;
	}
	WRITE_ONCE(priv->qinq_mc, mc);
	/* Publish the initialized backend before the DSA RCU lookup can use it. */
	smp_store_release(&priv->ds.qinq_ipv4_mc_enabled, true);
}

void yt921x_qinq_mc_stop(struct yt921x_priv *priv)
{
	struct yt921x_mc_rule empty[YT921X_MC_GROUPS] = {};
	struct yt921x_qinq_mc *mc = priv->qinq_mc;

	if (!mc)
		return;
	mutex_lock(&priv->reg_lock);
	WRITE_ONCE(priv->ds.qinq_ipv4_mc_enabled, false);
	mutex_unlock(&priv->reg_lock);
	br_qinq_mc_unregister(&mc->notifier);
	synchronize_rcu();
	cancel_delayed_work_sync(&mc->work);
	mutex_lock(&priv->reg_lock);
	yt921x_mc_commit(mc, empty);
	WRITE_ONCE(priv->qinq_mc, NULL);
	mutex_unlock(&priv->reg_lock);
	devm_kfree(yt921x_dev(priv), mc);
}
