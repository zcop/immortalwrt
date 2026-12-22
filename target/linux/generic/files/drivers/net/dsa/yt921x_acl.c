/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Internal split unit for yt921x.c
 *
 * Copyright (c) 2025 David Yang
 * Copyright (c) 2026 zcop <hongson.hn@gmail.com>
 */

#include "yt921x_internal.h"

#define YT921X_ACL_METER_ID_INVALID	U8_MAX
#define YT921X_ACL_FLOW_STATS_ID_INVALID	U8_MAX
#define YT921X_ACL_TAG_FMT_UNTAGGED	0
#define YT921X_ACL_TAG_FMT_PRIO_TAGGED	1
#define YT921X_ACL_TAG_FMT_TAGGED	2

static int yt921x_acl_meter_alloc(struct yt921x_priv *priv, u32 *meter_idp)
{
	unsigned long meter_id;

	meter_id = find_first_zero_bit(priv->acl_meter_map, YT921X_METER_NUM);
	if (meter_id >= (unsigned long)YT921X_METER_NUM)
		return -ENOSPC;

	__set_bit(meter_id, priv->acl_meter_map);
	*meter_idp = meter_id;

	return 0;
}

static void yt921x_acl_meter_free(struct yt921x_priv *priv, u32 meter_id)
{
	if (meter_id >= YT921X_METER_NUM)
		return;

	__clear_bit(meter_id, priv->acl_meter_map);
}

static int yt921x_acl_meter_clear_hw(struct yt921x_priv *priv, u32 meter_id)
{
	u32 ctrls[3] = {};

	return yt921x_reg96_write(priv, YT921X_METERn_CTRL(meter_id), ctrls);
}

static int
yt921x_acl_flow_stats_alloc(struct yt921x_priv *priv, u32 *flow_stats_idp)
{
	unsigned long flow_stats_id;

	flow_stats_id = find_first_zero_bit(priv->acl_flow_stats_map,
					     YT921X_FLOWSTAT_NUM);
	if (flow_stats_id >= (unsigned long)YT921X_FLOWSTAT_NUM)
		return -ENOSPC;

	__set_bit(flow_stats_id, priv->acl_flow_stats_map);
	*flow_stats_idp = flow_stats_id;

	return 0;
}

static void
yt921x_acl_flow_stats_free(struct yt921x_priv *priv, u32 flow_stats_id)
{
	if (flow_stats_id >= YT921X_FLOWSTAT_NUM)
		return;

	__clear_bit(flow_stats_id, priv->acl_flow_stats_map);
}

static int
yt921x_acl_flow_stats_clear_hw(struct yt921x_priv *priv, u8 flow_stats_id)
{
	int res;

	res = yt921x_reg_write(priv, YT921X_FLOWSTATn_CTRL(flow_stats_id), 0);
	if (res)
		return res;

	return yt921x_reg64_write(priv, YT921X_FLOWSTATn_STAT(flow_stats_id), 0);
}

static int
yt921x_acl_remap_udf(struct yt921x_priv *priv, const u32 *udfs,
		     unsigned int cnt, struct netlink_ext_ack *extack,
		     u8 *remap)
{
	u32 ctrls[YT921X_UDF_NUM];
	unsigned long used = 0;
	unsigned int i;

	if (!cnt)
		return 0;
	if (cnt > YT921X_UDF_NUM) {
		NL_SET_ERR_MSG_MOD(extack, "Too many UDF selectors");
		return -EOPNOTSUPP;
	}

	memcpy(ctrls, priv->udfs_ctrl, sizeof(ctrls));
	for (i = 0; i < YT921X_UDF_NUM; i++)
		if (priv->udfs_refcnt[i])
			used |= BIT(i);

	for (i = 0; i < cnt; i++) {
		unsigned int j;

		for (j = 0; j < YT921X_UDF_NUM; j++)
			if ((used & BIT(j)) && ctrls[j] == udfs[i])
				break;

		if (j >= YT921X_UDF_NUM) {
			j = find_first_zero_bit(&used, YT921X_UDF_NUM);
			if (j >= (unsigned int)YT921X_UDF_NUM) {
				NL_SET_ERR_MSG_MOD(extack, "UDF entry limit reached");
				return -EOPNOTSUPP;
			}

			used |= BIT(j);
			ctrls[j] = udfs[i];
		}

		remap[i] = j;
	}

	return 0;
}

static int
yt921x_acl_meter_apply(struct yt921x_priv *priv, int port, u32 meter_id,
		       const struct flow_action_entry *act,
		       struct netlink_ext_ack *extack)
{
	struct yt921x_meter meter;
	bool pkt_mode;
	u32 ctrls[3];
	u64 burst;
	u64 rate;
	int res;

	if (meter_id >= YT921X_METER_NUM) {
		NL_SET_ERR_MSG_MOD(extack, "ACL meter id out of range");
		return -EINVAL;
	}

	pkt_mode = !!act->police.rate_pkt_ps;
	rate = pkt_mode ? act->police.rate_pkt_ps : act->police.rate_bytes_ps;
	burst = pkt_mode ? act->police.burst_pkt : act->police.burst;
	if (!rate || !burst) {
		NL_SET_ERR_MSG_MOD(extack, "police rate/burst cannot be zero");
		return -EOPNOTSUPP;
	}

	res = yt921x_meter_tfm(priv, port, priv->meter_slot_ns, rate, burst,
			       pkt_mode ? YT921X_METER_PKT_MODE : 0,
			       YT921X_METER_RATE_MAX, YT921X_METER_BURST_MAX,
			       YT921X_METER_UNIT_MAX, &meter);
	if (res) {
		if (res == -EINVAL)
			NL_SET_ERR_MSG_MOD(extack, "Invalid meter time slot configuration");
		else
			NL_SET_ERR_MSG_MOD(extack, "Unexpected tremendous rate");
		return res;
	}

	ctrls[0] = 0;
	ctrls[1] = YT921X_METER_CTRLb_CIR(meter.cir);
	ctrls[2] = YT921X_METER_CTRLc_UNIT(meter.unit) |
		   YT921X_METER_CTRLc_DROP_R |
		   YT921X_METER_CTRLc_TOKEN_OVERFLOW_EN |
		   YT921X_METER_CTRLc_METER_EN;
	if (pkt_mode)
		ctrls[2] |= YT921X_METER_CTRLc_PKT_MODE;

	u32p_replace_bits_unaligned(&ctrls[0], &ctrls[1],
				    YT921X_METER_CTRLab_EBS(meter.ebs),
				    YT921X_METER_CTRLab_EBS_M);
	u32p_replace_bits_unaligned(&ctrls[1], &ctrls[2],
				    YT921X_METER_CTRLbc_CBS(meter.cbs),
				    YT921X_METER_CTRLbc_CBS_M);

	return yt921x_reg96_write(priv, YT921X_METERn_CTRL(meter_id), ctrls);
}

/* ACL: 48 blocks * 8 entries
 *
 * One rule can span multiple entries, but within a block.
 */
static void
yt921x_acl_entry_set(struct yt921x_acl_entry *entry, unsigned int offset,
		     u32 flags, bool value)
{
	if (value)
		entry->key[offset] |= flags;
	else
		entry->key[offset] &= ~flags;
	entry->mask[offset] |= flags;
}

static unsigned int
yt921x_acl_append_first_frag(struct yt921x_acl_entry *group, unsigned int size,
			   bool value)
{
	unsigned int i;

	for (i = 0; i < size; i++)
		switch (FIELD_GET(YT921X_ACL_KEYb_TYPE_M, group[i].key[1])) {
		case YT921X_ACL_TYPE_IPV6_DA2:
		case YT921X_ACL_TYPE_IPV6_SA2:
			yt921x_acl_entry_set(&group[i], 1,
					     YT921X_ACL_BINb_IPV6_xA2_FIRST_FRAG, value);
			return size;
		case YT921X_ACL_TYPE_MISC:
			yt921x_acl_entry_set(&group[i], 0,
					     YT921X_ACL_BINa_MISC_FIRST_FRAG, value);
			return size;
		default:
			break;
		}

	if (size >= YT921X_ACL_ENT_PER_BLK)
		return 0;

	group[i] = (typeof(*group)){};
	group[i].meter_id = YT921X_ACL_METER_ID_INVALID;
	group[i].key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_MISC);
	yt921x_acl_entry_set(&group[i], 0, YT921X_ACL_BINa_MISC_FIRST_FRAG, value);

	return size + 1;
}

static unsigned int
yt921x_acl_append_frag(struct yt921x_acl_entry *group, unsigned int size,
			   bool value)
{
	unsigned int i;

	for (i = 0; i < size; i++)
		switch (FIELD_GET(YT921X_ACL_KEYb_TYPE_M, group[i].key[1])) {
		case YT921X_ACL_TYPE_IPV4_DA:
		case YT921X_ACL_TYPE_IPV4_SA:
			yt921x_acl_entry_set(&group[i], 1,
					     YT921X_ACL_BINb_IPV4_FRAG, value);
			return size;
		case YT921X_ACL_TYPE_IPV6_DA3:
		case YT921X_ACL_TYPE_IPV6_SA3:
			yt921x_acl_entry_set(&group[i], 1,
					     YT921X_ACL_BINb_IPV6_xA3_FRAG, value);
			return size;
		case YT921X_ACL_TYPE_MISC:
			yt921x_acl_entry_set(&group[i], 1,
					     YT921X_ACL_BINb_MISC_FRAG, value);
			return size;
		case YT921X_ACL_TYPE_L4:
			yt921x_acl_entry_set(&group[i], 1,
					     YT921X_ACL_BINb_L4_FRAG, value);
			return size;
		default:
			break;
		}

	if (size >= YT921X_ACL_ENT_PER_BLK)
		return 0;

	group[i] = (typeof(*group)){};
	group[i].meter_id = YT921X_ACL_METER_ID_INVALID;
	group[i].key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_MISC);
	yt921x_acl_entry_set(&group[i], 1, YT921X_ACL_BINb_MISC_FRAG, value);

	return size + 1;
}

static struct yt921x_acl_entry *
yt921x_acl_find_misc(struct yt921x_acl_entry *group, unsigned int size)
{
	for (unsigned int i = 0; i < size; i++)
		if (FIELD_GET(YT921X_ACL_KEYb_TYPE_M, group[i].key[1]) ==
		    YT921X_ACL_TYPE_MISC)
			return &group[i];

	return NULL;
}

static unsigned int
yt921x_acl_parse_key(struct yt921x_priv *priv,
		     struct yt921x_acl_entry *group, u16 ports_mask,
		     u32 *udfs_ctrl, unsigned int *udfs_cntp,
		     struct flow_cls_offload *cls, bool ingress)
{
	const struct flow_rule *rule = flow_cls_offload_flow_rule(cls);
	struct netlink_ext_ack *extack = cls->common.extack;
	const struct flow_dissector *dissector;
	struct flow_match_control ctrl_match = {};
	bool have_basic;
	bool have_ip;
	bool have_ipv4;
	bool have_ipv6;
	bool have_ports;
	bool have_ports_range;
	bool have_vlan;
	bool have_cvlan;
	bool have_num_of_vlans;
	bool have_pppoe;
	bool have_meta;
	bool have_eth;
	bool have_ctrl;
	bool have_tcp;
	bool want_tcp_flags = false;
	bool n_proto_is_ipv4 = false;
	bool n_proto_is_ipv6 = false;
	bool want_n_proto = false;
	bool want_ip_proto = false;
	u8 num_of_vlans = 0;
	u16 addr_type = 0;
	__be16 cls_protocol = cls->common.protocol;
	__be16 inner_vlan_tpid = 0;
	bool inner_vlan_tpid_valid = false;
	__be16 n_proto = 0;
	__be16 n_proto_mask = 0;
	u8 ip_proto = 0;
	u8 ip_proto_mask = 0;
	struct yt921x_acl_entry *entry;
	unsigned int too_complex_entries = 0;
#if IS_ENABLED(CONFIG_NET_DSA_YT921X_DEBUG)
	u32 chain_mask = READ_ONCE(priv->acl_chain_key_mask);
#else
	u32 chain_mask = 0;
#endif
	unsigned int size = 0;

	dissector = rule->match.dissector;
	have_basic = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_BASIC);
	have_ip = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_IP);
	have_ipv4 = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_IPV4_ADDRS);
	have_ipv6 = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_IPV6_ADDRS);
	have_ports = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_PORTS);
	have_ports_range = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_PORTS_RANGE);
	have_vlan = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_VLAN);
	have_cvlan = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_CVLAN);
	have_num_of_vlans = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_NUM_OF_VLANS);
	have_pppoe = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_PPPOE);
	have_meta = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_META);
	have_eth = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_ETH_ADDRS);
	have_ctrl = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_CONTROL);
	have_tcp = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_TCP);

	if (have_ctrl) {
		flow_rule_match_control(rule, &ctrl_match);
		addr_type = ctrl_match.key->addr_type;
	}

	if (have_tcp) {
		struct flow_match_tcp match;

		flow_rule_match_tcp(rule, &match);
		if (ntohs(match.mask->flags) & ~U8_MAX) {
			NL_SET_ERR_MSG_MOD(extack, "Only the low eight TCP flags can be matched");
			return 0;
		}
		want_tcp_flags = !!match.mask->flags;
	}

	if (dissector->used_keys &
	    ~(BIT_ULL(FLOW_DISSECTOR_KEY_CONTROL) |
	      BIT_ULL(FLOW_DISSECTOR_KEY_BASIC) |
	      BIT_ULL(FLOW_DISSECTOR_KEY_IP) |
	      BIT_ULL(FLOW_DISSECTOR_KEY_IPV4_ADDRS) |
	      BIT_ULL(FLOW_DISSECTOR_KEY_IPV6_ADDRS) |
	      BIT_ULL(FLOW_DISSECTOR_KEY_PORTS) |
	      BIT_ULL(FLOW_DISSECTOR_KEY_PORTS_RANGE) |
	      BIT_ULL(FLOW_DISSECTOR_KEY_VLAN) |
	      BIT_ULL(FLOW_DISSECTOR_KEY_CVLAN) |
	      BIT_ULL(FLOW_DISSECTOR_KEY_NUM_OF_VLANS) |
	      BIT_ULL(FLOW_DISSECTOR_KEY_PPPOE) |
	      BIT_ULL(FLOW_DISSECTOR_KEY_META) |
	      BIT_ULL(FLOW_DISSECTOR_KEY_ETH_ADDRS) |
	      BIT_ULL(FLOW_DISSECTOR_KEY_TCP) |
	      BIT_ULL(FLOW_DISSECTOR_KEY_ICMP))) {
		NL_SET_ERR_MSG_FMT_MOD(extack,
				       "Unsupported keys used: 0x%016llx",
				       dissector->used_keys);
		return 0;
	}

	if (have_basic) {
		struct flow_match_basic match;

		flow_rule_match_basic(rule, &match);
		n_proto_mask = match.mask->n_proto;
		if (n_proto_mask) {
			if (n_proto_mask != htons(0xffff)) {
				NL_SET_ERR_MSG_MOD(extack,
						   "Only exact n_proto mask is supported");
				return 0;
			}
			want_n_proto = true;
			n_proto = match.key->n_proto;
			n_proto_is_ipv4 = n_proto == htons(ETH_P_IP);
			n_proto_is_ipv6 = n_proto == htons(ETH_P_IPV6);
		}

		ip_proto_mask = match.mask->ip_proto;
		if (ip_proto_mask) {
			if (ip_proto_mask != 0xff) {
				NL_SET_ERR_MSG_MOD(extack,
						   "Only exact ip_proto mask is supported");
				return 0;
			}
			want_ip_proto = true;
			ip_proto = match.key->ip_proto;
		}
	}

	if (!want_n_proto && cls_protocol && cls_protocol != htons(ETH_P_ALL)) {
		want_n_proto = true;
		n_proto = cls_protocol;
		n_proto_mask = htons(0xffff);
		n_proto_is_ipv4 = n_proto == htons(ETH_P_IP);
		n_proto_is_ipv6 = n_proto == htons(ETH_P_IPV6);
	}

	/* Tiger ACL uses fixed key-template reductions, not a dynamic parser.
	 * Reject ambiguous key mixes up-front so unsupported shapes never report
	 * false hardware offload.
	 */
	/* cls_flower stores IPv4/IPv6 address masks in a union and may set both
	 * used_keys bits for an IPv4 or IPv6 rule. Use control.addr_type as the
	 * authoritative family selector for address matches.
	 */
	if (addr_type == FLOW_DISSECTOR_KEY_IPV4_ADDRS)
		have_ipv6 = false;
	else if (addr_type == FLOW_DISSECTOR_KEY_IPV6_ADDRS)
		have_ipv4 = false;
	else if (have_ipv4 && have_ipv6 && n_proto_is_ipv4)
		have_ipv6 = false;
	else if (have_ipv4 && have_ipv6 && n_proto_is_ipv6)
		have_ipv4 = false;

	if (have_ipv4 && have_ipv6) {
		NL_SET_ERR_MSG_MOD(extack,
				   "IPv4 and IPv6 address matches cannot be combined");
		return 0;
	}

	if ((have_ipv4 || have_ipv6 || have_ip || have_ports ||
	     have_ports_range || want_tcp_flags) &&
	    !want_n_proto) {
		NL_SET_ERR_MSG_MOD(extack,
				   "IP/L4 matches require exact protocol ip or ipv6");
		return 0;
	}

	if (have_ipv4 && !n_proto_is_ipv4) {
		NL_SET_ERR_MSG_MOD(extack,
				   "IPv4 address match requires protocol ip");
		return 0;
	}

	if (have_ipv6 && !n_proto_is_ipv6) {
		NL_SET_ERR_MSG_MOD(extack,
				   "IPv6 address match requires protocol ipv6");
		return 0;
	}

	if (have_ports || have_ports_range || want_tcp_flags) {
		if (!want_ip_proto) {
			NL_SET_ERR_MSG_MOD(extack,
					   "L4 keys require exact ip_proto");
			return 0;
		}

		if (want_tcp_flags && ip_proto != IPPROTO_TCP) {
			NL_SET_ERR_MSG_MOD(extack,
					   "tcp_flags match requires ip_proto tcp");
			return 0;
		}

		if ((have_ports || have_ports_range) &&
		    ip_proto != IPPROTO_TCP && ip_proto != IPPROTO_UDP) {
			NL_SET_ERR_MSG_MOD(extack,
					   "L4 port match supports only TCP/UDP");
			return 0;
		}
	}

	if (have_meta) {
		struct flow_match_meta match;
		struct dsa_port *dp;
		int port;

		flow_rule_match_meta(rule, &match);

		if (match.mask->l2_miss) {
			NL_SET_ERR_MSG_MOD(extack, "l2_miss match is not supported");
			return 0;
		}

		if (match.mask->ingress_iftype) {
			NL_SET_ERR_MSG_MOD(extack,
					   "ingress_iftype match is not supported");
			return 0;
		}

		if (!match.mask->ingress_ifindex)
			goto meta_done;

		if (match.mask->ingress_ifindex != 0xffffffff) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Only exact ingress_ifindex mask is supported");
			return 0;
		}

		port = ports_mask ? __ffs(ports_mask) : -1;
		if (port < 0) {
			NL_SET_ERR_MSG_MOD(extack,
					   "ingress_ifindex match requires a bound user port");
			return 0;
		}

		dp = dsa_to_port(&priv->ds, port);
		if (!dp || !dp->user) {
			NL_SET_ERR_MSG_MOD(extack,
					   "ingress_ifindex match requires a user port netdev");
			return 0;
		}

		if (match.key->ingress_ifindex != dp->user->ifindex) {
			NL_SET_ERR_MSG_MOD(extack,
					   "ingress_ifindex must match the bound user port");
			return 0;
		}
	}
meta_done:

	if (have_num_of_vlans) {
		const struct flow_match *m = &rule->match;
		struct flow_dissector *d = m->dissector;
		const struct flow_dissector_key_num_of_vlans *key, *mask;

		key = skb_flow_dissector_target(d, FLOW_DISSECTOR_KEY_NUM_OF_VLANS,
						m->key);
		mask = skb_flow_dissector_target(d, FLOW_DISSECTOR_KEY_NUM_OF_VLANS,
						 m->mask);

		if (mask->num_of_vlans != 0xff) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Only exact num_of_vlans is supported");
			return 0;
		}

		num_of_vlans = key->num_of_vlans;

		if (have_cvlan) {
			if (!have_vlan || num_of_vlans != 2) {
				NL_SET_ERR_MSG_MOD(extack,
						   "Inner VLAN match requires exact outer VLAN plus exact num_of_vlans 2");
				return 0;
			}
		} else if (have_vlan) {
			if (num_of_vlans == 2) {
				NL_SET_ERR_MSG_MOD(extack,
						   "num_of_vlans 2 requires exact inner VLAN keys");
				return 0;
			}

			if (num_of_vlans != 1) {
				NL_SET_ERR_MSG_MOD(extack,
						   "Outer VLAN match supports only exact num_of_vlans 1");
				return 0;
			}
		} else if (num_of_vlans != 0) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Standalone num_of_vlans 1/2 is not exact without VLAN keys");
			return 0;
		}
	}

	if (have_pppoe) {
		struct flow_match_pppoe match;

		flow_rule_match_pppoe(rule, &match);

		if (!want_n_proto || n_proto != htons(ETH_P_PPP_SES)) {
			NL_SET_ERR_MSG_MOD(extack,
					   "PPPoE match requires exact protocol ppp_ses");
			return 0;
		}

		if (match.mask->type != htons(0xffff) ||
		    match.key->type != htons(ETH_P_PPP_SES)) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Only exact PPPoE session ethertype is supported");
			return 0;
		}

		if (match.mask->session_id) {
			NL_SET_ERR_MSG_MOD(extack,
					   "PPPoE session_id match is not supported");
			return 0;
		}

		if (match.mask->ppp_proto) {
			NL_SET_ERR_MSG_MOD(extack,
					   "PPPoE inner PPP protocol match is not supported");
			return 0;
		}
	}

#define entry_prepare() \
	if (size >= YT921X_ACL_ENT_PER_BLK) { \
		too_complex_entries = size + 1; \
		goto too_complex; \
	} \
	entry = &group[size]; \
	*entry = (typeof(*entry)){}; \
	entry->meter_id = YT921X_ACL_METER_ID_INVALID; \
	size++;

	if (want_n_proto) {
		entry_prepare();
		entry->key[0] = FIELD_PREP(YT921X_ACL_BINa_ETH_TYPE_ETH_TYPE_M,
					   ntohs(n_proto));
		entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_ETH_TYPE);
		entry->mask[0] = FIELD_PREP(YT921X_ACL_BINa_ETH_TYPE_ETH_TYPE_M,
					    ntohs(n_proto_mask));
	}

	if (want_ip_proto) {
		if (!n_proto_is_ipv4 && !n_proto_is_ipv6) {
			NL_SET_ERR_MSG_MOD(extack,
					   "ip_proto match requires exact protocol ip/ipv6");
			return 0;
		}

		entry = yt921x_acl_find_misc(group, size);
		if (!entry) {
			entry_prepare();
			entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_MISC);
		}

		entry->key[0] |= YT921X_ACL_BINa_MISC_IP_PROTO(ip_proto);
		entry->mask[0] |= YT921X_ACL_BINa_MISC_IP_PROTO(ip_proto_mask);
	}

	if (have_ipv4) {
		struct flow_match_ipv4_addrs match;
		bool want_dst;
		bool want_src;

		flow_rule_match_ipv4_addrs(rule, &match);
		want_dst = !!match.mask->dst;
		want_src = !!match.mask->src;
		if (!ingress && want_src) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Egress source IPv4 match is not supported");
			return 0;
		}

		if (want_dst) {
			entry_prepare();
			entry->key[0] = ntohl(match.key->dst);
			entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_IPV4_DA);
			entry->mask[0] = ntohl(match.mask->dst);
		}
		if (want_src) {
			entry_prepare();
			entry->key[0] = ntohl(match.key->src);
			entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_IPV4_SA);
			entry->mask[0] = ntohl(match.mask->src);
		}
	}

	if (have_ipv6) {
		struct flow_match_ipv6_addrs match;

		flow_rule_match_ipv6_addrs(rule, &match);
		for (unsigned int i = 0; i < 4; i++) {
			if (!match.mask->dst.s6_addr32[i])
				continue;
			entry_prepare();
			entry->key[0] = ntohl(match.key->dst.s6_addr32[i]);
			entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_IPV6_DA0 + i);
			entry->mask[0] = ntohl(match.mask->dst.s6_addr32[i]);
		}
		for (unsigned int i = 0; i < 4; i++) {
			if (!match.mask->src.s6_addr32[i])
				continue;
			if (!ingress) {
				NL_SET_ERR_MSG_MOD(extack, "Egress source IPv6 match is not supported");
				return 0;
			}
			entry_prepare();
			entry->key[0] = ntohl(match.key->src.s6_addr32[i]);
			entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_IPV6_SA0 + i);
			entry->mask[0] = ntohl(match.mask->src.s6_addr32[i]);
		}
	}

	if (have_ports || have_ports_range) {
		entry_prepare();
		entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_L4);
		if (have_ports) {
			struct flow_match_ports match;

			flow_rule_match_ports(rule, &match);
			entry->mask[0] = ((u32)ntohs(match.mask->dst) << 16) |
					 ntohs(match.mask->src);
			entry->key[0] = (((u32)ntohs(match.key->dst) << 16) |
					 ntohs(match.key->src)) & entry->mask[0];
		}
		if (have_ports_range) {
			struct flow_match_ports_range range;

			flow_rule_match_ports_range(rule, &range);
			if (range.mask->tp_min.ports != range.mask->tp_max.ports ||
			    !range.mask->tp_min.ports ||
			    (range.mask->tp_min.dst && (entry->mask[0] & YT921X_ACL_BINa_L4_DPORT_M)) ||
			    (range.mask->tp_min.src && (entry->mask[0] & YT921X_ACL_BINa_L4_SPORT_M))) {
				NL_SET_ERR_MSG_MOD(extack, "Require one mask or range per L4 port");
				return 0;
			}
			/* cls_flower checks that each upper bound exceeds its lower bound. */
			if (range.mask->tp_min.dst) {
				entry->key[1] |= YT921X_ACL_KEYb_L4_DPORT_RANGE_EN;
				entry->key[0] |= (u32)ntohs(range.key->tp_min.dst) << 16;
				entry->mask[0] |= (u32)ntohs(range.key->tp_max.dst) << 16;
			}
			if (range.mask->tp_min.src) {
				entry->key[1] |= YT921X_ACL_KEYb_L4_SPORT_RANGE_EN;
				entry->key[0] |= ntohs(range.key->tp_min.src);
				entry->mask[0] |= ntohs(range.key->tp_max.src);
			}
		}
	}

	if (have_vlan) {
		struct flow_match_vlan match;
		u16 vlan_id_mask, vlan_id;
		u8 vlan_prio_mask, vlan_prio;
		__be16 vlan_tpid = 0, vlan_tpid_mask = 0;
		__be16 vlan_eth_type = 0, vlan_eth_type_mask = 0;
		u32 tag_fmt;
		bool is_stag;

		flow_rule_match_vlan(rule, &match);
		vlan_id_mask = match.mask->vlan_id;
		vlan_prio_mask = match.mask->vlan_priority;
		vlan_tpid = match.key->vlan_tpid;
		vlan_tpid_mask = match.mask->vlan_tpid;
		vlan_eth_type = match.key->vlan_eth_type;
		vlan_eth_type_mask = match.mask->vlan_eth_type;

		if (match.mask->vlan_dei) {
			NL_SET_ERR_MSG_MOD(extack,
					   "vlan_dei match is not supported");
			return 0;
		}

		if (vlan_eth_type_mask) {
			if (!have_cvlan) {
				NL_SET_ERR_MSG_MOD(extack,
						   "vlan_eth_type match is supported only with inner VLAN keys");
				return 0;
			}

			if (vlan_eth_type_mask != htons(0xffff)) {
				NL_SET_ERR_MSG_MOD(extack,
						   "Only exact vlan_eth_type mask is supported");
				return 0;
			}

			if (vlan_eth_type != htons(ETH_P_8021Q) &&
			    vlan_eth_type != htons(ETH_P_8021AD)) {
				NL_SET_ERR_MSG_MOD(extack,
						   "Only 802.1Q and 802.1AD inner VLAN ethertypes are supported");
				return 0;
			}

			inner_vlan_tpid = vlan_eth_type;
			inner_vlan_tpid_valid = true;
		}

		if (vlan_id_mask && vlan_id_mask != VLAN_VID_MASK) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Only exact vlan_id mask is supported");
			return 0;
		}

		if (vlan_prio_mask && vlan_prio_mask != 0x7) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Only exact vlan_prio mask is supported");
			return 0;
		}

		if (vlan_tpid_mask && vlan_tpid_mask != htons(0xffff)) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Only exact vlan_tpid mask is supported");
			return 0;
		}

		if (!vlan_id_mask && !vlan_prio_mask) {
			NL_SET_ERR_MSG_MOD(extack,
					   "FLOW_DISSECTOR_KEY_VLAN requires vlan_id or vlan_prio");
			return 0;
		}

		if (!vlan_id_mask && vlan_prio_mask) {
			NL_SET_ERR_MSG_MOD(extack,
					   "vlan_prio match requires exact vlan_id");
			return 0;
		}

		if (!vlan_tpid_mask) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Outer VLAN match requires exact vlan_tpid");
			return 0;
		}

		if (vlan_tpid != htons(ETH_P_8021Q) &&
		    vlan_tpid != htons(ETH_P_8021AD)) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Only 802.1Q and 802.1AD VLAN TPIDs are supported");
			return 0;
		}

		vlan_id = match.key->vlan_id;
		vlan_prio = match.key->vlan_priority;
		is_stag = vlan_tpid == htons(ETH_P_8021AD);
		tag_fmt = vlan_id ? YT921X_ACL_TAG_FMT_TAGGED :
				    YT921X_ACL_TAG_FMT_PRIO_TAGGED;

		entry_prepare();
		entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_VLAN);
		if (is_stag) {
			entry->key[0] = YT921X_ACL_BINa_VLAN_STAG_FMT(tag_fmt) |
					YT921X_ACL_BINa_VLAN_SVID(vlan_id);
			entry->mask[0] = YT921X_ACL_BINa_VLAN_STAG_FMT(0x3) |
					 YT921X_ACL_BINa_VLAN_SVID(vlan_id_mask);
			if (have_num_of_vlans)
				entry->mask[0] |= YT921X_ACL_BINa_VLAN_CTAG_FMT(0x3);
			if (vlan_prio_mask) {
				entry->key[0] |= YT921X_ACL_BINa_VLAN_SPRI(vlan_prio);
				entry->mask[0] |= YT921X_ACL_BINa_VLAN_SPRI(vlan_prio_mask);
			}
		} else {
			entry->key[0] = YT921X_ACL_BINa_VLAN_CTAG_FMT(tag_fmt) |
					YT921X_ACL_BINa_VLAN_CVID(vlan_id);
			entry->mask[0] = YT921X_ACL_BINa_VLAN_CTAG_FMT(0x3) |
					 YT921X_ACL_BINa_VLAN_CVID(vlan_id_mask);
			if (have_num_of_vlans)
				entry->mask[0] |= YT921X_ACL_BINa_VLAN_STAG_FMT(0x3);
			if (vlan_prio_mask) {
				entry->key[1] |= YT921X_ACL_BINb_VLAN_CPRI(vlan_prio);
				entry->mask[1] |= YT921X_ACL_BINb_VLAN_CPRI(vlan_prio_mask);
			}
		}
	}

	if (have_cvlan) {
		struct flow_match_vlan match;
		u16 vlan_id_mask, vlan_id;
		u8 vlan_prio_mask, vlan_prio;
		__be16 vlan_tpid = 0, vlan_tpid_mask = 0;
		bool is_stag;

		if (!have_num_of_vlans) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Inner VLAN match requires exact num_of_vlans 2");
			return 0;
		}

		flow_rule_match_cvlan(rule, &match);
		vlan_id_mask = match.mask->vlan_id;
		vlan_prio_mask = match.mask->vlan_priority;
		vlan_tpid = match.key->vlan_tpid;
		vlan_tpid_mask = match.mask->vlan_tpid;

		if (match.mask->vlan_dei) {
			NL_SET_ERR_MSG_MOD(extack,
					   "cvlan_dei match is not supported");
			return 0;
		}

		if (match.mask->vlan_eth_type) {
			NL_SET_ERR_MSG_MOD(extack,
					   "cvlan_eth_type match is not supported");
			return 0;
		}

		if (vlan_id_mask && vlan_id_mask != VLAN_VID_MASK) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Only exact cvlan_id mask is supported");
			return 0;
		}

		if (vlan_prio_mask && vlan_prio_mask != 0x7) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Only exact cvlan_prio mask is supported");
			return 0;
		}

		if (vlan_tpid_mask && vlan_tpid_mask != htons(0xffff)) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Only exact cvlan_tpid mask is supported");
			return 0;
		}

		if (!vlan_id_mask && !vlan_prio_mask) {
			NL_SET_ERR_MSG_MOD(extack,
					   "FLOW_DISSECTOR_KEY_CVLAN requires cvlan_id or cvlan_prio");
			return 0;
		}

		if (!vlan_id_mask && vlan_prio_mask) {
			NL_SET_ERR_MSG_MOD(extack,
					   "cvlan_prio match requires exact cvlan_id");
			return 0;
		}

		if (!vlan_tpid_mask) {
			/* tc flower may carry the inner tag protocol through the
			 * outer VLAN key's vlan_eth_type field for double-tagged
			 * rules. Fall back to 802.1Q only when no such exact
			 * outer indication exists.
			 */
			if (inner_vlan_tpid_valid)
				vlan_tpid = inner_vlan_tpid;
			else
				vlan_tpid = htons(ETH_P_8021Q);
		} else if (vlan_tpid != htons(ETH_P_8021Q) &&
			   vlan_tpid != htons(ETH_P_8021AD)) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Only 802.1Q and 802.1AD inner VLAN TPIDs are supported");
			return 0;
		}

		vlan_id = match.key->vlan_id;
		vlan_prio = match.key->vlan_priority;
		is_stag = vlan_tpid == htons(ETH_P_8021AD);

		entry_prepare();
		entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_VTAG);
		if (is_stag) {
			entry->key[0] = YT921X_ACL_BINa_VTAG_SVID(vlan_id);
			entry->mask[0] = YT921X_ACL_BINa_VTAG_SVID(vlan_id_mask);
			if (vlan_prio_mask) {
				entry->key[0] |= YT921X_ACL_BINa_VTAG_SPRI(vlan_prio);
				entry->mask[0] |= YT921X_ACL_BINa_VTAG_SPRI(vlan_prio_mask);
			}
		} else {
			entry->key[0] = YT921X_ACL_BINa_VTAG_CVID(vlan_id);
			entry->mask[0] = YT921X_ACL_BINa_VTAG_CVID(vlan_id_mask);
			if (vlan_prio_mask) {
				entry->key[0] |= YT921X_ACL_BINa_VTAG_CPRI(vlan_prio);
				entry->mask[0] |= YT921X_ACL_BINa_VTAG_CPRI(vlan_prio_mask);
			}
		}
	}

	if (have_num_of_vlans && !have_vlan && !have_cvlan) {
		entry_prepare();
		entry->key[0] = YT921X_ACL_BINa_VLAN_CTAG_FMT(YT921X_ACL_TAG_FMT_UNTAGGED) |
				YT921X_ACL_BINa_VLAN_STAG_FMT(YT921X_ACL_TAG_FMT_UNTAGGED);
		entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_VLAN);
		entry->mask[0] = YT921X_ACL_BINa_VLAN_CTAG_FMT(0x3) |
				 YT921X_ACL_BINa_VLAN_STAG_FMT(0x3);
	}

	if (have_ip) {
		struct flow_match_ip match;
		bool want_tos;
		bool want_ttl;

		flow_rule_match_ip(rule, &match);
		want_tos = !!match.mask->tos;
		want_ttl = !!match.mask->ttl;
		if (!want_tos && !want_ttl) {
			NL_SET_ERR_MSG_MOD(extack,
					   "FLOW_DISSECTOR_KEY_IP requires ip_tos/ip_ttl mask");
			return 0;
		}

		if (want_tos) {
			if (!n_proto_is_ipv4 && !n_proto_is_ipv6) {
				NL_SET_ERR_MSG_MOD(extack, "ip_tos requires protocol ip or ipv6");
				return 0;
			}

			entry = yt921x_acl_find_misc(group, size);
			if (!entry) {
				entry_prepare();
				entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_MISC);
			}
			entry->key[0] |= YT921X_ACL_BINa_MISC_TOS(match.key->tos);
			entry->mask[0] |= YT921X_ACL_BINa_MISC_TOS(match.mask->tos);
		}

		if (want_ttl) {
			u32 udf_ctrl;

			if (!n_proto_is_ipv4 && !n_proto_is_ipv6) {
				NL_SET_ERR_MSG_MOD(extack,
						   "ip_ttl match requires exact protocol ip/ipv6");
				return 0;
			}
			if (*udfs_cntp >= YT921X_UDF_NUM) {
				NL_SET_ERR_MSG_MOD(extack, "UDF selector limit reached");
				return 0;
			}

			/* UDF selector captures a 32-bit L3 window from configured
			 * offset. Match TTL/Hop-Limit byte via top byte mask in UDF0.
			 */
			udf_ctrl = YT921X_UDF_CTRL_UDF_TYPE_L3 |
				   YT921X_UDF_CTRL_UDF_OFFSET(n_proto_is_ipv4 ?
					offsetof(struct iphdr, ttl) :
					offsetof(struct ipv6hdr, hop_limit));
			entry_prepare();
			entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_UDF0 +
							     *udfs_cntp);
			entry->key[0] = YT921X_ACL_BINa_UDF_UDF0((u16)match.key->ttl << 8);
			entry->mask[0] = YT921X_ACL_BINa_UDF_UDF0((u16)match.mask->ttl << 8);
			udfs_ctrl[*udfs_cntp] = udf_ctrl;
			(*udfs_cntp)++;
		}
	}

	if (flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_ICMP)) {
		struct flow_match_icmp match;
		u16 key, mask;

		flow_rule_match_icmp(rule, &match);
		if (match.mask->id ||
		    !((n_proto_is_ipv4 && ip_proto == IPPROTO_ICMP) ||
		      (n_proto_is_ipv6 && ip_proto == IPPROTO_ICMPV6))) {
			NL_SET_ERR_MSG_MOD(extack, "ICMP offload requires matching IP family and supports only type/code");
			return 0;
		}
		mask = ((u16)match.mask->type << 8) | match.mask->code;
		if (mask) {
			if (*udfs_cntp >= YT921X_UDF_NUM) {
				NL_SET_ERR_MSG_MOD(extack, "UDF selector limit reached");
				return 0;
			}
			key = ((u16)match.key->type << 8) | match.key->code;
			entry_prepare();
			entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_UDF0 +
							     *udfs_cntp);
			entry->key[0] = YT921X_ACL_BINa_UDF_UDF0(key & mask);
			entry->mask[0] = YT921X_ACL_BINa_UDF_UDF0(mask);
			udfs_ctrl[(*udfs_cntp)++] = YT921X_UDF_CTRL_UDF_TYPE_L4;
		}
	}

	if (have_pppoe) {
		entry = yt921x_acl_find_misc(group, size);
		if (!entry) {
			entry_prepare();
			entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_MISC);
		}

		yt921x_acl_entry_set(entry, 0, YT921X_ACL_BINa_MISC_PPPOE_FLAG, true);
	}

	if (have_eth) {
		struct flow_match_eth_addrs match;
		bool want_dst;
		bool want_src;

		flow_rule_match_eth_addrs(rule, &match);
		want_dst = !is_zero_ether_addr(match.mask->dst);
		want_src = !is_zero_ether_addr(match.mask->src);
		if (!ingress && want_src) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Egress source MAC match is not supported");
			return 0;
		}

		if (want_dst) {
			entry_prepare();
			entry->key[0] = mac_hi4_to_cpu(match.key->dst);
			entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_MAC_DA0);
			entry->mask[0] = mac_hi4_to_cpu(match.mask->dst);
		}
		if (want_src) {
			entry_prepare();
			entry->key[0] = mac_hi4_to_cpu(match.key->src);
			entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_MAC_SA0);
			entry->mask[0] = mac_hi4_to_cpu(match.mask->src);
		}
		if (want_src || want_dst) {
			entry_prepare();
			entry->key[0] = (mac_lo2_to_cpu(match.key->dst) << 16) |
					mac_lo2_to_cpu(match.key->src);
			entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_MAC_DA1_SA1);
			entry->mask[0] = (mac_lo2_to_cpu(match.mask->dst) << 16) |
					 mac_lo2_to_cpu(match.mask->src);
		}
	}

	if (have_ctrl) {
		u32 supp_flags = FLOW_DIS_IS_FRAGMENT | FLOW_DIS_FIRST_FRAG;
		struct flow_match_control *match = &ctrl_match;

		if (!flow_rule_is_supp_control_flags(supp_flags,
						     match->mask->flags, extack))
			return 0;

		if (match->mask->flags & FLOW_DIS_FIRST_FRAG) {
			size = yt921x_acl_append_first_frag(group, size,
					match->key->flags & FLOW_DIS_FIRST_FRAG);
			if (!size)
				goto too_complex;
		}
		if (match->mask->flags & FLOW_DIS_IS_FRAGMENT)
			size = yt921x_acl_append_frag(group, size,
					match->key->flags & FLOW_DIS_IS_FRAGMENT);

		if (!size)
			goto too_complex;
	}

	if (want_tcp_flags) {
		struct flow_match_tcp match;

		entry = yt921x_acl_find_misc(group, size);
		if (!entry) {
			entry_prepare();
			entry->key[1] = YT921X_ACL_KEYb_TYPE(YT921X_ACL_TYPE_MISC);
		}

		flow_rule_match_tcp(rule, &match);
		entry->key[0] |= YT921X_ACL_BINa_MISC_TCP_FLAGS(ntohs(match.key->flags));
		entry->mask[0] |= YT921X_ACL_BINa_MISC_TCP_FLAGS(ntohs(match.mask->flags));
	}

	for (unsigned int i = 0; i < size; i++) {
		u32 ctrl_key_bits;

		/* Experimental: for multi-entry ACL groups, set user-selected
		 * bits on non-final entries to probe potential chain/AND-next
		 * semantics in undocumented key-control fields.
		 */
		if (chain_mask && i + 1 < size)
			group[i].key[1] |= chain_mask;

		group[i].key[1] |= YT921X_ACL_KEYb_SPORTS(ports_mask);
		group[i].mask[1] |= YT921X_ACL_KEYb_SPORTS_M;
		if (FIELD_GET(YT921X_ACL_KEYb_TYPE_M, group[i].key[1]) !=
		    YT921X_ACL_TYPE_NA)
			group[i].mask[1] |= YT921X_ACL_KEYb_TYPE_M;

		ctrl_key_bits = group[i].key[1] &
				~(YT921X_ACL_KEYb_SPORTS_M |
				  YT921X_ACL_KEYb_TYPE_M);
		group[i].mask[1] |= ctrl_key_bits;
	}

	for (unsigned int i = 1; i < size; i++)
		group[i].type = U32_MAX;

	return size;

too_complex:
	NL_SET_ERR_MSG_FMT(extack,
			   "Rule too complex: requires %u ACL entries, max %u per block",
			   too_complex_entries ?: size, YT921X_ACL_ENT_PER_BLK);
	return 0;
}

static int
yt921x_acl_parse_mangle_dscp(const struct flow_rule *rule,
			     const struct flow_action_entry *act,
			     struct netlink_ext_ack *extack, u8 *dscp,
			     bool *is_ipv4)
{
	struct flow_match_basic basic = {};
	u32 mask_be, val_be;
	u16 n_proto;
	u8 byte0_mask, byte1_mask;
	u8 byte0_val, byte1_val;
	int i;

	if (!flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_BASIC)) {
		NL_SET_ERR_MSG_MOD(extack,
				   "DSCP rewrite requires explicit protocol match");
		return -EOPNOTSUPP;
	}

	flow_rule_match_basic(rule, &basic);
	if (basic.mask->n_proto != htons(0xffff)) {
		NL_SET_ERR_MSG_MOD(extack,
				   "DSCP rewrite requires exact ethertype match");
		return -EOPNOTSUPP;
	}
	n_proto = ntohs(basic.key->n_proto);

	mask_be = cpu_to_be32(act->mangle.mask);
	val_be = cpu_to_be32(act->mangle.val);
	byte0_mask = (mask_be >> 24) & 0xff;
	byte1_mask = (mask_be >> 16) & 0xff;
	byte0_val = (val_be >> 24) & 0xff;
	byte1_val = (val_be >> 16) & 0xff;

	for (i = 2; i < 4; i++) {
		u8 m = (mask_be >> (24 - i * 8)) & 0xff;
		u8 v = (val_be >> (24 - i * 8)) & 0xff;

		if (m != 0xff || v) {
			NL_SET_ERR_MSG_MOD(extack,
					   "DSCP pedit must not modify bytes beyond DS field");
			return -EOPNOTSUPP;
		}
	}

	if (act->mangle.htype == FLOW_ACT_MANGLE_HDR_TYPE_IP4) {
		unsigned int byte_idx;
		u8 byte_mask, byte_val;

		if (n_proto != ETH_P_IP) {
			NL_SET_ERR_MSG_MOD(extack,
					   "IPv4 DSCP rewrite requires protocol ip");
			return -EOPNOTSUPP;
		}

		if (act->mangle.offset > offsetof(struct iphdr, tos) ||
		    act->mangle.offset + sizeof(u32) <= offsetof(struct iphdr, tos)) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Unsupported IPv4 DSCP pedit offset");
			return -EOPNOTSUPP;
		}

		byte_idx = offsetof(struct iphdr, tos) - act->mangle.offset;
		if (byte_idx == 0) {
			byte_mask = byte0_mask;
			byte_val = byte0_val;
		} else if (byte_idx == 1) {
			byte_mask = byte1_mask;
			byte_val = byte1_val;
		} else {
			NL_SET_ERR_MSG_MOD(extack,
					   "Unsupported IPv4 DSCP pedit alignment");
			return -EOPNOTSUPP;
		}

		if ((byte_idx ? byte0_mask : byte1_mask) != 0xff ||
		    (byte_idx ? byte0_val : byte1_val)) {
			NL_SET_ERR_MSG_MOD(extack,
					   "IPv4 DSCP rewrite must preserve the adjacent byte");
			return -EOPNOTSUPP;
		}

		if (byte_mask != 0x03 || (byte_val & 0x03)) {
			NL_SET_ERR_MSG_MOD(extack,
					   "IPv4 DSCP rewrite requires 'retain 0xfc'");
			return -EOPNOTSUPP;
		}

		*dscp = byte_val >> 2;
		if (is_ipv4)
			*is_ipv4 = true;
		return 0;
	}

	if (act->mangle.htype != FLOW_ACT_MANGLE_HDR_TYPE_IP6) {
		NL_SET_ERR_MSG_MOD(extack,
				   "Only IPv4/IPv6 DSCP pedit offload is supported");
		return -EOPNOTSUPP;
	}

	if (n_proto != ETH_P_IPV6) {
		NL_SET_ERR_MSG_MOD(extack,
				   "IPv6 DSCP rewrite requires protocol ipv6");
		return -EOPNOTSUPP;
	}

	/* IPv6 traffic_class spans byte0[3:0] and byte1[7:4]. tc pedit
	 * encodes 'retain 0xfc' as mask f03fffff / val 0b800000 for DSCP=46.
	 */
	if (act->mangle.offset != 0 ||
	    byte0_mask != 0xf0 || byte1_mask != 0x3f ||
	    (byte0_val & 0xf0) || (byte1_val & 0x3f)) {
		NL_SET_ERR_MSG_MOD(extack,
				   "IPv6 DSCP rewrite requires 'ip6 traffic_class ... retain 0xfc'");
		return -EOPNOTSUPP;
	}

	*dscp = ((byte0_val & 0x0f) << 2) | ((byte1_val & 0xc0) >> 6);
	if (is_ipv4)
		*is_ipv4 = false;
	return 0;
}

static int
yt921x_acl_parse_action(struct yt921x_acl_entry *group,
			struct yt921x_priv *priv,
			struct dsa_switch *ds, int port,
			struct flow_cls_offload *cls)
{
	const struct flow_rule *rule = flow_cls_offload_flow_rule(cls);
	struct netlink_ext_ack *extack = cls->common.extack;
	const struct flow_match *match = &rule->match;
	const struct flow_action_entry *act;
	struct dsa_port *to_dp;
	bool mirror_seen = false;
	bool trap_seen = false;
	bool dscp_seen = false;
	bool dscp_ipv4_seen = false;
	bool dscp_ipv6_seen = false;
	bool csum_seen = false;
	bool vlan_act_seen = false;
	bool have_vlan = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_VLAN);
	bool have_cvlan = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_CVLAN);
	bool have_num_of_vlans = flow_rule_match_key(rule, FLOW_DISSECTOR_KEY_NUM_OF_VLANS);
	u8 num_of_vlans = 0;
	u32 *action = group[0].action;
	int i;

	if (have_num_of_vlans) {
		struct flow_dissector *d = match->dissector;
		const struct flow_dissector_key_num_of_vlans *key, *mask;

		key = skb_flow_dissector_target(d, FLOW_DISSECTOR_KEY_NUM_OF_VLANS,
						match->key);
		mask = skb_flow_dissector_target(d, FLOW_DISSECTOR_KEY_NUM_OF_VLANS,
						 match->mask);
		if (mask->num_of_vlans != 0xff) {
			NL_SET_ERR_MSG_MOD(extack,
					   "Only exact num_of_vlans is supported");
			return -EOPNOTSUPP;
		}

		num_of_vlans = key->num_of_vlans;
	}

	memset(action, 0, sizeof(group[0].action));
	group[0].meter_id = YT921X_ACL_METER_ID_INVALID;
	group[0].flow_stats_id = YT921X_ACL_FLOW_STATS_ID_INVALID;
	group[0].flow_stats_last = 0;
	group[0].mirror_en = false;
	group[0].mirror_to_port = 0;
	flow_action_for_each(i, act, &rule->action) {
		if ((action[0] & YT921X_ACL_ACTa_METER_EN) &&
		    (act->id == FLOW_ACTION_DROP || act->id == FLOW_ACTION_TRAP)) {
			NL_SET_ERR_MSG_MOD(extack, "Police cannot share the drop or trap meter");
			return -EOPNOTSUPP;
		}
		switch (act->id) {
		case FLOW_ACTION_ACCEPT:
			goto actions_done;
		case FLOW_ACTION_DROP:
			action[0] |= YT921X_ACL_ACTa_METER_EN;
			action[0] |= FIELD_PREP(YT921X_ACL_ACTa_METER_ID_M,
						YT921X_ACL_METER_ID_BLACKHOLE);
			group[0].meter_id = YT921X_ACL_METER_ID_BLACKHOLE;
			goto actions_done;
		case FLOW_ACTION_TRAP:
			action[2] &= ~(YT921X_ACL_ACTc_REDIR_M |
				       YT921X_ACL_ACTc_REDIR_DPORTS_M);
			action[2] |= YT921X_ACL_ACTc_REDIR_EN;
			if (priv->qinq) {
				int cpu = yt921x_qinq_expected_cpu(priv, port);

				/* The trap opcode targets the primary CPU.
				 * QinQ needs the ingress port's pinned conduit
				 * and a blackhole meter suppresses CPU delivery.
				 */
				action[2] |= YT921X_ACL_ACTc_REDIR_STEER |
					     YT921X_ACL_ACTc_REDIR_DPORTn(cpu);
			} else {
				action[2] |= YT921X_ACL_ACTc_REDIR_TRAP;
				action[0] |= YT921X_ACL_ACTa_METER_EN;
				action[0] &= ~YT921X_ACL_ACTa_METER_ID_M;
				action[0] |= FIELD_PREP(YT921X_ACL_ACTa_METER_ID_M,
							YT921X_ACL_METER_ID_BLACKHOLE);
				group[0].meter_id = YT921X_ACL_METER_ID_BLACKHOLE;
			}
			trap_seen = true;
			goto actions_done;
		case FLOW_ACTION_REDIRECT:
#ifdef FLOW_ACTION_REDIRECT_INGRESS
		case FLOW_ACTION_REDIRECT_INGRESS:
#endif
			if (i + 1 != rule->action.num_entries) {
				NL_SET_ERR_MSG_MOD(extack, "Action after redirect is unsupported");
				return -EOPNOTSUPP;
			}
			to_dp = dsa_port_from_netdev(act->dev);
			if (IS_ERR(to_dp)) {
				NL_SET_ERR_MSG_MOD(extack,
						   "Redirect destination is not a switch port");
				return -EOPNOTSUPP;
			}
			if (to_dp->ds != ds) {
				NL_SET_ERR_MSG_MOD(extack,
						   "Redirect destination on different switch is not supported");
				return -EOPNOTSUPP;
			}
			action[2] &= ~(YT921X_ACL_ACTc_REDIR_M |
				       YT921X_ACL_ACTc_REDIR_DPORTS_M);
			action[2] |= YT921X_ACL_ACTc_REDIR_EN;
			action[2] |= YT921X_ACL_ACTc_REDIR_STEER;
			action[2] |= YT921X_ACL_ACTc_REDIR_DPORTn(to_dp->index);
			break;
		case FLOW_ACTION_MIRRED:
#ifdef FLOW_ACTION_MIRRED_INGRESS
		case FLOW_ACTION_MIRRED_INGRESS:
#endif
			to_dp = dsa_port_from_netdev(act->dev);
			if (IS_ERR(to_dp)) {
				NL_SET_ERR_MSG_MOD(extack,
						   "Mirror destination is not a switch port");
				return -EOPNOTSUPP;
			}
			if (to_dp->ds != ds) {
				NL_SET_ERR_MSG_MOD(extack,
						   "Mirror destination on different switch is not supported");
				return -EOPNOTSUPP;
			}
			if (!dsa_is_user_port(ds, to_dp->index)) {
				NL_SET_ERR_MSG_MOD(extack,
						   "Only user ports can be mirror destination");
				return -EOPNOTSUPP;
			}
			if (mirror_seen) {
				NL_SET_ERR_MSG_MOD(extack,
						   "Multiple mirror actions are not supported");
				return -EOPNOTSUPP;
			}

			action[0] |= YT921X_ACL_ACTa_MIRROR_EN;
			group[0].mirror_en = true;
			group[0].mirror_to_port = to_dp->index;
			mirror_seen = true;
			break;
		case FLOW_ACTION_PRIORITY:
			if (action[0] & YT921X_ACL_ACTa_PRIO_EN) {
				NL_SET_ERR_MSG_MOD(extack, "Only one priority action is supported");
				return -EOPNOTSUPP;
			}
			if (act->priority >= YT921X_PRIO_NUM) {
				NL_SET_ERR_MSG_MOD(extack,
						   "Priority value is too high");
				return -EOPNOTSUPP;
			}
			action[0] |= YT921X_ACL_ACTa_PRIO_EN;
			action[1] |= YT921X_ACL_ACTb_PRIO(act->priority);
			break;
		case FLOW_ACTION_POLICE:
			if (i || (act->police.notexceed.act_id == FLOW_ACTION_ACCEPT &&
				  i + 1 != rule->action.num_entries)) {
				NL_SET_ERR_MSG_MOD(extack, "Police must be first and use pipe to continue");
				return -EOPNOTSUPP;
			}
			group[0].police_mtu = act->police.mtu;
			action[0] |= YT921X_ACL_ACTa_METER_EN;
			if (act->police.notexceed.act_id == FLOW_ACTION_ACCEPT)
				goto actions_done;
			break;
		case FLOW_ACTION_MANGLE: {
			u8 dscp;
			bool is_ipv4;
			int res;

			res = yt921x_acl_parse_mangle_dscp(rule, act, extack, &dscp,
							   &is_ipv4);
			if (res)
				return res;

			if (dscp_seen &&
			    FIELD_GET(YT921X_ACL_ACTa_DSCP_M, action[0]) != dscp) {
				NL_SET_ERR_MSG_MOD(extack,
						   "Multiple DSCP rewrite values are not supported");
				return -EOPNOTSUPP;
			}

			action[0] &= ~YT921X_ACL_ACTa_DSCP_M;
			action[0] |= FIELD_PREP(YT921X_ACL_ACTa_DSCP_M, dscp);
			action[0] |= YT921X_ACL_ACTa_DSCP_REPLACE;
			if (is_ipv4)
				dscp_ipv4_seen = true;
			else
				dscp_ipv6_seen = true;
			dscp_seen = true;
			break;
		}
		case FLOW_ACTION_VLAN_POP: {
			struct flow_match_vlan match;
			bool is_stag;

			if (vlan_act_seen) {
				NL_SET_ERR_MSG_MOD(extack, "Multiple VLAN actions are not supported");
				return -EOPNOTSUPP;
			}
			vlan_act_seen = true;

			if (!have_vlan || have_cvlan || !have_num_of_vlans ||
			    num_of_vlans != 1) {
				NL_SET_ERR_MSG_MOD(extack,
						   "VLAN pop requires exact single outer VLAN match");
				return -EOPNOTSUPP;
			}

			flow_rule_match_vlan(rule, &match);
			is_stag = match.key->vlan_tpid == htons(ETH_P_8021AD);

			if (is_stag) {
				action[2] &= ~YT921X_ACL_ACTc_STAG_M;
				action[2] |= YT921X_ACL_ACTc_STAG_UNTAG;
			} else {
				action[2] &= ~YT921X_ACL_ACTc_CTAG_M;
				action[2] |= YT921X_ACL_ACTc_CTAG_UNTAG;
			}
			break;
		}
		case FLOW_ACTION_VLAN_PUSH: {
			u16 vid = act->vlan.vid;
			u8 prio = act->vlan.prio;

			if (vlan_act_seen) {
				NL_SET_ERR_MSG_MOD(extack, "Multiple VLAN actions are not supported");
				return -EOPNOTSUPP;
			}
			vlan_act_seen = true;

			if (have_vlan || have_cvlan || !have_num_of_vlans ||
			    num_of_vlans != 0) {
				NL_SET_ERR_MSG_MOD(extack,
						   "VLAN push requires exact num_of_vlans 0");
				return -EOPNOTSUPP;
			}

			if (act->vlan.proto != htons(ETH_P_8021Q) &&
			    act->vlan.proto != htons(ETH_P_8021AD)) {
				NL_SET_ERR_MSG_MOD(extack, "Unsupported VLAN protocol for push action");
				return -EOPNOTSUPP;
			}

			if (act->vlan.proto == htons(ETH_P_8021AD)) {
				action[2] &= ~YT921X_ACL_ACTc_STAG_M;
				action[2] |= YT921X_ACL_ACTc_STAG_TAG;

				action[1] |= YT921X_ACL_ACTb_SVID_REPLACE;
				action[1] &= ~((u32)0x1ff << 23);
				action[1] |= (vid & 0x1ff) << 23;
				action[2] &= ~0x7;
				action[2] |= (vid >> 9) & 0x7;

				action[2] |= YT921X_ACL_ACTc_SPRI_REPLACE;
				action[2] &= ~YT921X_ACL_ACTc_SPRI_M;
				action[2] |= FIELD_PREP(YT921X_ACL_ACTc_SPRI_M, prio);
			} else {
				action[2] &= ~YT921X_ACL_ACTc_CTAG_M;
				action[2] |= YT921X_ACL_ACTc_CTAG_TAG;

				action[1] |= YT921X_ACL_ACTb_CVID_REPLACE;
				action[1] &= ~YT921X_ACL_ACTb_CVID_M;
				action[1] |= FIELD_PREP(YT921X_ACL_ACTb_CVID_M, vid);

				action[1] |= YT921X_ACL_ACTb_CPRI_REPLACE;
				action[1] &= ~YT921X_ACL_ACTb_CPRI_M;
				action[1] |= FIELD_PREP(YT921X_ACL_ACTb_CPRI_M, prio);
			}
			break;
		}
		case FLOW_ACTION_VLAN_MANGLE: {
			u16 vid = act->vlan.vid;
			u8 prio = act->vlan.prio;
			struct flow_match_vlan match;
			bool match_is_stag, is_stag;

			if (vlan_act_seen) {
				NL_SET_ERR_MSG_MOD(extack, "Multiple VLAN actions are not supported");
				return -EOPNOTSUPP;
			}
			vlan_act_seen = true;

			if (!have_vlan || have_cvlan || !have_num_of_vlans ||
			    num_of_vlans != 1) {
				NL_SET_ERR_MSG_MOD(extack,
						   "VLAN modify requires exact single outer VLAN match");
				return -EOPNOTSUPP;
			}

			flow_rule_match_vlan(rule, &match);
			match_is_stag = match.key->vlan_tpid == htons(ETH_P_8021AD);
			is_stag = match_is_stag;

			if (act->vlan.proto) {
				if (act->vlan.proto != htons(ETH_P_8021Q) &&
				    act->vlan.proto != htons(ETH_P_8021AD)) {
					NL_SET_ERR_MSG_MOD(extack, "Unsupported VLAN protocol for mangle action");
					return -EOPNOTSUPP;
				}

				if ((act->vlan.proto == htons(ETH_P_8021AD)) != match_is_stag) {
					NL_SET_ERR_MSG_MOD(extack,
							   "VLAN modify protocol must match the outer VLAN TPID");
					return -EOPNOTSUPP;
				}
			}

			if (is_stag) {
				action[1] |= YT921X_ACL_ACTb_SVID_REPLACE;
				action[1] &= ~((u32)0x1ff << 23);
				action[1] |= (vid & 0x1ff) << 23;
				action[2] &= ~0x7;
				action[2] |= (vid >> 9) & 0x7;

				action[2] |= YT921X_ACL_ACTc_SPRI_REPLACE;
				action[2] &= ~YT921X_ACL_ACTc_SPRI_M;
				action[2] |= FIELD_PREP(YT921X_ACL_ACTc_SPRI_M, prio);
			} else {
				action[1] |= YT921X_ACL_ACTb_CVID_REPLACE;
				action[1] &= ~YT921X_ACL_ACTb_CVID_M;
				action[1] |= FIELD_PREP(YT921X_ACL_ACTb_CVID_M, vid);

				action[1] |= YT921X_ACL_ACTb_CPRI_REPLACE;
				action[1] &= ~YT921X_ACL_ACTb_CPRI_M;
				action[1] |= FIELD_PREP(YT921X_ACL_ACTb_CPRI_M, prio);
			}
			break;
		}
		case FLOW_ACTION_CSUM:
			/* HW rewrites DSCP in-pipeline; IPv4 checksum is
			 * auto-updated by egress logic. Accept csum ip as a
			 * compatibility no-op for tc action chains.
			 */
			if (act->csum_flags != TCA_CSUM_UPDATE_FLAG_IPV4HDR) {
				NL_SET_ERR_MSG_MOD(extack,
						   "Only csum ip is supported with DSCP rewrite");
				return -EOPNOTSUPP;
			}
			csum_seen = true;
			break;
		default:
			NL_SET_ERR_MSG_MOD(extack, "Action not supported");
			return -EOPNOTSUPP;
		}
	}

actions_done:
	if (csum_seen) {
		if (!dscp_seen) {
			NL_SET_ERR_MSG_MOD(extack,
					   "csum ip requires DSCP pedit rewrite");
			return -EOPNOTSUPP;
		}
		if (dscp_ipv6_seen || !dscp_ipv4_seen) {
			NL_SET_ERR_MSG_MOD(extack,
					   "csum ip is only valid with IPv4 DSCP rewrite");
			return -EOPNOTSUPP;
		}
	}

	if (trap_seen && !(action[0] & YT921X_ACL_ACTa_PRIO_EN)) {
		action[0] |= YT921X_ACL_ACTa_PRIO_EN;
		action[1] |= YT921X_ACL_ACTb_PRIO(YT921X_TRAP_COPP_DEFAULT_PRIO);
	}

	return 0;
}

static unsigned int
yt921x_acl_parse(struct yt921x_acl_entry *group, u16 ports_mask,
		 u32 *udfs_ctrl, unsigned int *udfs_cntp,
		 struct yt921x_priv *priv, struct dsa_switch *ds,
		 struct flow_cls_offload *cls, bool ingress)
{
	int port = ports_mask ? __ffs(ports_mask) : -1;
	const u32 scale = (U16_MAX + 1U) / (FIELD_MAX(YT921X_ACL_KEYb_ORD_M) + 1);
	u32 prio = cls->common.prio;
	u32 order;
	unsigned int size;
	int res;

	if (prio == U16_MAX) {
		order = 0;
	} else if (prio && prio < U16_MAX && !(prio % scale)) {
		order = (U16_MAX + 1U - prio) / scale;
	} else {
		NL_SET_ERR_MSG_FMT_MOD(cls->common.extack,
				       "Priority must be a multiple of %u or 65535", scale);
		return 0;
	}
	size = yt921x_acl_parse_key(priv, group, ports_mask, udfs_ctrl,
				    udfs_cntp, cls, ingress);
	if (!size) {
		YT921X_RECORD_ERR(priv, acl_parse_errors,
				  YT921X_TELEM_STAGE_ACL_PARSE, -EOPNOTSUPP,
				  port, ports_mask, ingress, 0);
		return 0;
	}

	res = yt921x_acl_parse_action(group, priv, ds, port, cls);
	if (res) {
		YT921X_RECORD_ERR(priv, acl_parse_errors,
				  YT921X_TELEM_STAGE_ACL_PARSE, res,
				  port, ports_mask, ingress, 0);
		return 0;
	}

	for (unsigned int i = 0; i < size; i++) {
		group[i].cookie = cls->cookie;
		group[i].key[1] &= ~YT921X_ACL_KEYb_ORD_M;
		group[i].key[1] |= YT921X_ACL_KEYb_ORD(order);
	}

	return size;
}

static unsigned int
yt921x_acl_find(const struct yt921x_priv *priv, int port, unsigned long cookie)
{
	for (unsigned int i = 0; i < YT921X_ACL_NUM; i++)
		if (priv->acl.entries[i].cookie == cookie &&
		    (priv->acl.entries[i].key[1] & YT921X_ACL_KEYb_SPORTn(port)))
			return i;

	return UINT_MAX;
}

static u32 yt921x_acl_enable_word(const struct yt921x_acl_entry *entries)
{
	u32 ctrl = 0;

	for (unsigned int j = 0; j < YT921X_ACL_ENT_PER_BLK; j++) {
		unsigned int start;

		if (!entries[j].cookie)
			continue;
		start = entries[j].type != U32_MAX ? j : entries[j].start;
		ctrl |= YT921X_ACL_ENTRY_ENm(j) | YT921X_ACL_ENTRY_GRPIDm(j, start);
	}
	return ctrl;
}

static int
yt921x_acl_commit(struct yt921x_priv *priv, unsigned int blkid, u8 ents_mask,
		  u8 acts_mask)
{
	const struct yt921x_acl_entry *entries;
	unsigned long mask;
	unsigned long i;
	u32 ctrl;
	int res;

	entries = &priv->acl.entries[YT921X_ACL_ENT_PER_BLK * blkid];

	ctrl = YT921X_ACL_BLK_CMD_MODIFY | YT921X_ACL_BLK_CMD_BLKID(blkid);
	res = yt921x_reg_write(priv, YT921X_ACL_BLK_CMD, ctrl);
	if (res) {
		YT921X_RECORD_ERR(priv, acl_commit_errors,
				  YT921X_TELEM_STAGE_ACL_COMMIT, res, -1,
				  YT921X_ACL_BLK_CMD, blkid, 0);
		return res;
	}

	mask = ents_mask;
	for_each_set_bit(i, &mask, YT921X_ACL_ENT_PER_BLK) {
		u64 key = ((u64)entries[i].key[1] << 32) | entries[i].key[0];
		u64 acl_mask = ((u64)entries[i].mask[1] << 32) | entries[i].mask[0];

		res = yt921x_reg64_write(priv, YT921X_ACLn_KEYm(blkid, i), key);
		if (res) {
			YT921X_RECORD_ERR(priv, acl_commit_errors,
					  YT921X_TELEM_STAGE_ACL_COMMIT, res, -1,
					  YT921X_ACLn_KEYm(blkid, i), i, 0);
			return res;
		}
		res = yt921x_reg64_write(priv, YT921X_ACLn_MASKm(blkid, i),
					 acl_mask);
		if (res) {
			YT921X_RECORD_ERR(priv, acl_commit_errors,
					  YT921X_TELEM_STAGE_ACL_COMMIT, res, -1,
					  YT921X_ACLn_MASKm(blkid, i), i, 0);
			return res;
		}
	}

	ctrl = 0;
	for (unsigned int j = 0; j < YT921X_ACL_ENT_PER_BLK; j++)
		ctrl |= YT921X_ACL_BLK_KEEP_KEEPn(j);
	mask = ents_mask;
	for_each_set_bit(i, &mask, YT921X_ACL_ENT_PER_BLK)
		ctrl &= ~YT921X_ACL_BLK_KEEP_KEEPn(i);
	res = yt921x_reg_write(priv, YT921X_ACL_BLK_KEEP, ctrl);
	if (res) {
		YT921X_RECORD_ERR(priv, acl_commit_errors,
				  YT921X_TELEM_STAGE_ACL_COMMIT, res, -1,
				  YT921X_ACL_BLK_KEEP, blkid, 0);
		return res;
	}

	/* Write actions first, then enable entries. This avoids a window where
	 * an entry is active while still carrying stale action state.
	 */
	mask = acts_mask;
	for_each_set_bit(i, &mask, YT921X_ACL_ENT_PER_BLK) {
		unsigned int e = i + YT921X_ACL_ENT_PER_BLK * blkid;

		res = yt921x_reg96_write(priv, YT921X_ACLn_ACT(e),
					 entries[i].action);
		if (res) {
			YT921X_RECORD_ERR(priv, acl_commit_errors,
					  YT921X_TELEM_STAGE_ACL_COMMIT, res, -1,
					  YT921X_ACLn_ACT(e), e, 0);
			return res;
		}
	}

	ctrl = yt921x_acl_enable_word(entries);
	res = yt921x_reg_write(priv, YT921X_ACLn_ENTRY(blkid), ctrl);
	if (res) {
		YT921X_RECORD_ERR(priv, acl_commit_errors,
				  YT921X_TELEM_STAGE_ACL_COMMIT, res, -1,
				  YT921X_ACLn_ENTRY(blkid), blkid, 0);
		return res;
	}

	ctrl = YT921X_ACL_BLK_CMD_BLKID(blkid);
	res = yt921x_reg_write(priv, YT921X_ACL_BLK_CMD, ctrl);
	if (res) {
		YT921X_RECORD_ERR(priv, acl_commit_errors,
				  YT921X_TELEM_STAGE_ACL_COMMIT, res, -1,
				  YT921X_ACL_BLK_CMD, blkid, 0);
		return res;
	}

	return 0;
}

/* Restore only the affected slices and group action. The cache and
 * selector references have already been rolled back under reg_lock.
 */
static void yt921x_acl_repair(struct yt921x_priv *priv, unsigned int block,
			      u8 slices, unsigned int offset, int port)
{
	unsigned int base = block * YT921X_ACL_ENT_PER_BLK;
	const struct yt921x_acl_entry *entries = &priv->acl.entries[base];
	const u32 *action = entries[offset].action;
	u32 reg = YT921X_ACLn_ACT(base + offset);
	u32 value;

	if (yt921x_acl_commit(priv, block, slices, BIT(offset)))
		goto fault;
	if ((action[0] & YT921X_ACL_ACTa_FLOW_STATS_EN) &&
	    yt921x_reg_write(priv, reg, action[0]))
		goto fault;
	if (yt921x_reg_read(priv, YT921X_ACLn_ENTRY(block), &value) ||
	    value != yt921x_acl_enable_word(entries))
		goto fault;
	for (int i = 0; i < 3; i++)
		if (yt921x_reg_read(priv, reg + 4 * i, &value) || value != action[i])
			goto fault;
	for (int i = 0; i < YT921X_ACL_ENT_PER_BLK; i++) {
		const struct yt921x_acl_entry *e = &entries[i];
		u64 word;

		if (!(slices & BIT(i)) || !e->cookie)
			continue;
		if (yt921x_reg64_read(priv, YT921X_ACLn_KEYm(block, i), &word) ||
		    word != (((u64)e->key[1] << 32) | e->key[0]) ||
		    yt921x_reg64_read(priv, YT921X_ACLn_MASKm(block, i), &word) ||
		    word != (((u64)e->mask[1] << 32) | e->mask[0]))
			goto fault;
	}
	return;

fault:
	/* Do not recycle resources into a possibly live rule. */
	priv->acl.fault = true;
	dev_err(yt921x_dev(priv), "ACL block %u rollback failed, disabling port %d\n",
		block, port);
	yt921x_8021q_fault(priv, port);
}

static int
yt921x_acl_del(struct yt921x_priv *priv, int port, unsigned long cookie,
	       bool *mirror_enp, u8 *mirror_to_portp)
{
	struct yt921x_acl_entry backup[YT921X_ACL_ENT_PER_BLK] = {};
	struct yt921x_acl_entry *entries;
	u8 flow_stats_id;
	unsigned int offset;
	unsigned int blkid;
	unsigned int entid;
	u32 meter_id;
	bool meter_en;
	u8 ents_mask;
	int res;

	entid = yt921x_acl_find(priv, port, cookie);
	if (entid == UINT_MAX)
		return -ENOENT;

	blkid = entid / YT921X_ACL_ENT_PER_BLK;
	offset = entid % YT921X_ACL_ENT_PER_BLK;
	entries = &priv->acl.entries[YT921X_ACL_ENT_PER_BLK * blkid];
	if (entries[offset].type == U32_MAX)
		offset = entries[offset].start;
	meter_id = entries[offset].meter_id;
	flow_stats_id = entries[offset].flow_stats_id;
	meter_en = !!(entries[offset].action[0] & YT921X_ACL_ACTa_METER_EN);
	if (mirror_enp)
		*mirror_enp = entries[offset].mirror_en;
	if (mirror_to_portp)
		*mirror_to_portp = entries[offset].mirror_to_port;

	ents_mask = 0;
	for (unsigned int i = offset; i < YT921X_ACL_ENT_PER_BLK; i++) {
		u32 type;
		unsigned int udf;

		if (entries[i].cookie != cookie ||
		    !(entries[i].key[1] & YT921X_ACL_KEYb_SPORTn(port)))
			continue;

		type = FIELD_GET(YT921X_ACL_KEYb_TYPE_M, entries[i].key[1]);
		if (type >= YT921X_ACL_TYPE_UDF0 && type <= YT921X_ACL_TYPE_UDF7) {
			udf = type - YT921X_ACL_TYPE_UDF0;
			WARN_ON(!priv->udfs_refcnt[udf]);
			if (priv->udfs_refcnt[udf])
				priv->udfs_refcnt[udf]--;
		}

		backup[i] = entries[i];
		entries[i] = (typeof(*entries)){};
		ents_mask |= BIT(i);
	}

	priv->acl.useds[blkid] -= hweight8(ents_mask);

	res = yt921x_acl_commit(priv, blkid, ents_mask, BIT(offset));
	if (res) {
		unsigned long mask = ents_mask;
		unsigned long i;

		for_each_set_bit(i, &mask, YT921X_ACL_ENT_PER_BLK) {
			entries[i] = backup[i];
			u32 type = FIELD_GET(YT921X_ACL_KEYb_TYPE_M, entries[i].key[1]);
			if (type >= YT921X_ACL_TYPE_UDF0 && type <= YT921X_ACL_TYPE_UDF7) {
				unsigned int udf = type - YT921X_ACL_TYPE_UDF0;
				priv->udfs_refcnt[udf]++;
			}
		}
		priv->acl.useds[blkid] += hweight8(ents_mask);
		yt921x_acl_repair(priv, blkid, ents_mask, offset, port);
		return res;
	}

	if (meter_en && meter_id != YT921X_ACL_METER_ID_INVALID &&
	    meter_id != YT921X_ACL_METER_ID_BLACKHOLE) {
		int clear_res = yt921x_acl_meter_clear_hw(priv, meter_id);

		yt921x_acl_meter_free(priv, meter_id);
		if (clear_res)
			YT921X_RECORD_ERR(priv, acl_commit_errors,
					  YT921X_TELEM_STAGE_ACL_COMMIT,
					  clear_res, -1, meter_id, 0, 0);
	}

	if ((backup[offset].action[0] & YT921X_ACL_ACTa_FLOW_STATS_EN) &&
	    flow_stats_id != YT921X_ACL_FLOW_STATS_ID_INVALID) {
		int clear_res = yt921x_acl_flow_stats_clear_hw(priv, flow_stats_id);

		yt921x_acl_flow_stats_free(priv, flow_stats_id);
		if (clear_res)
			YT921X_RECORD_ERR(priv, acl_commit_errors,
					  YT921X_TELEM_STAGE_ACL_COMMIT,
					  clear_res, -1,
					  YT921X_FLOWSTATn_CTRL(flow_stats_id),
					  flow_stats_id, 0);
	}

	return 0;
}

static int
yt921x_acl_add(struct yt921x_priv *priv, int port,
	       const struct yt921x_acl_entry *group,
	       unsigned int size, const u32 *udfs_ctrl, unsigned int udfs_cnt,
	       struct netlink_ext_ack *extack)
{
	struct yt921x_acl_entry *entries;
	u8 udfs_remap[YT921X_UDF_NUM] = {};
	unsigned int used_total = 0;
	unsigned int best_free;
	bool attempted = false;
	unsigned int offset = 0;
	unsigned int blkid;
	unsigned int free;
	unsigned int used;
	u8 ents_mask;
	int res;

	for (unsigned int i = 0; i < size; i++) {
		u32 type = FIELD_GET(YT921X_ACL_KEYb_TYPE_M, group[i].key[1]);

		if (type < YT921X_ACL_TYPE_UDF0 || type > YT921X_ACL_TYPE_UDF7)
			continue;
		if (type - YT921X_ACL_TYPE_UDF0 < udfs_cnt)
			continue;

		NL_SET_ERR_MSG_MOD(extack, "UDF selector mapping is missing");
		return -EOPNOTSUPP;
	}

	res = yt921x_acl_remap_udf(priv, udfs_ctrl, udfs_cnt, extack, udfs_remap);
	if (res)
		return res;
	for (unsigned int i = 0; i < udfs_cnt; i++) {
		unsigned int o = udfs_remap[i];

		if (priv->udfs_refcnt[o])
			continue;
		/* Each template uses the upper half, backed by selector 2 * o. */
		res = yt921x_reg_write(priv, YT921X_UDFn_CTRL(2 * o), udfs_ctrl[i]);
		if (res)
			return res;
	}

	best_free = UINT_MAX;
	blkid = UINT_MAX;
	for (unsigned int i = 0; i < YT921X_ACL_BLK_NUM; i++) {
		if ((priv->qinq && i == YT921X_QINQ_ACL_BLOCK) ||
		    yt921x_qinq_mc_owns_block(priv, i))
			continue;
		used = priv->acl.useds[i];
		used_total += used;
		if (used > YT921X_ACL_ENT_PER_BLK) {
			WARN_ON_ONCE(1);
			continue;
		}

		free = YT921X_ACL_ENT_PER_BLK - used;
		if (free < size)
			continue;
		if (free >= best_free)
			continue;

		best_free = free;
		blkid = i;
		if (free == size)
			break;
	}

	if (blkid == UINT_MAX) {
		if (used_total >= YT921X_ACL_NUM)
			NL_SET_ERR_MSG_MOD(extack, "Hardware ACL table full (max 384 entries)");
		else if (size > 1)
			NL_SET_ERR_MSG_MOD(extack, "No ACL block has enough free slots for this rule");
		else
			NL_SET_ERR_MSG_MOD(extack, "No ACL slot available");
		return -ENOSPC;
	}

	entries = &priv->acl.entries[YT921X_ACL_ENT_PER_BLK * blkid];
	ents_mask = 0;
	for (unsigned int i = 0, j = 0; i < YT921X_ACL_ENT_PER_BLK; i++) {
		u32 type;

		if (entries[i].cookie)
			continue;

		entries[i] = group[j];
		type = FIELD_GET(YT921X_ACL_KEYb_TYPE_M, entries[i].key[1]);
		if (type >= YT921X_ACL_TYPE_UDF0 && type <= YT921X_ACL_TYPE_UDF7) {
			unsigned int udf = type - YT921X_ACL_TYPE_UDF0;
			u32 remap_type = YT921X_ACL_TYPE_UDF0 + udfs_remap[udf];

			entries[i].key[1] &= ~YT921X_ACL_KEYb_TYPE_M;
			entries[i].key[1] |= YT921X_ACL_KEYb_TYPE(remap_type);
		}
		if (!j)
			offset = i;
		else
			entries[i].start = offset;

		ents_mask |= BIT(i);
		j++;
		if (j >= size)
			break;
	}

	priv->acl.useds[blkid] += size;
	WARN_ON(priv->acl.useds[blkid] > YT921X_ACL_ENT_PER_BLK);

	if ((group[0].action[0] & YT921X_ACL_ACTa_FLOW_STATS_EN) &&
	    group[0].flow_stats_id != YT921X_ACL_FLOW_STATS_ID_INVALID) {
		u8 flow_stats_id = group[0].flow_stats_id;
		u32 ctrl = YT921X_FLOWSTAT_CTRL_EN |
			   YT921X_FLOWSTAT_CTRL_TYPE_FLOW;

		if (yt921x_flow_stats_pkt_mode())
			ctrl |= YT921X_FLOWSTAT_CTRL_PKT_MODE;

		res = yt921x_reg_write(priv, YT921X_FLOWSTATn_CTRL(flow_stats_id),
				       ctrl);
		if (res)
			goto err_flow_stats;

		res = yt921x_reg64_write(priv, YT921X_FLOWSTATn_STAT(flow_stats_id),
					 0);
		if (res)
			goto err_flow_stats;
	}

	attempted = true;
	res = yt921x_acl_commit(priv, blkid, ents_mask, BIT(offset));
	if (res)
		goto err_flow_stats;

	if ((group[0].action[0] & YT921X_ACL_ACTa_FLOW_STATS_EN) &&
	    group[0].flow_stats_id != YT921X_ACL_FLOW_STATS_ID_INVALID) {
		unsigned int entid = offset + YT921X_ACL_ENT_PER_BLK * blkid;

		/* FLOW_STATS_EN does not appear to latch reliably when ACT is
		 * written during ACL_BLK_CMD_MODIFY. Re-apply action word 0
		 * after the block commit finishes and the flowstat slot is
		 * already enabled.
		 */
		res = yt921x_reg_write(priv, YT921X_ACLn_ACT(entid),
				       entries[offset].action[0]);
		if (res)
			goto err_flow_stats;
	}

	for (unsigned int i = 0; i < udfs_cnt; i++) {
		unsigned int o = udfs_remap[i];

		if (!priv->udfs_refcnt[o])
			priv->udfs_ctrl[o] = udfs_ctrl[i];
		priv->udfs_refcnt[o]++;
	}

	return 0;

err_flow_stats:
	for (unsigned int i = 0; i < YT921X_ACL_ENT_PER_BLK; i++) {
		if (!(ents_mask & BIT(i)))
			continue;
		entries[i] = (typeof(*entries)){};
	}
	if (priv->acl.useds[blkid] >= hweight8(ents_mask))
		priv->acl.useds[blkid] -= hweight8(ents_mask);
	if (attempted)
		yt921x_acl_repair(priv, blkid, ents_mask, offset, port);
	/* The caller owns the flowstat, meter and mirror until success. */
	return res;
}

static int yt921x_acl_mirror_get(struct yt921x_priv *priv, int to_local_port,
				 struct netlink_ext_ack *extack);
static void yt921x_acl_mirror_put(struct yt921x_priv *priv, int to_local_port);

int
yt921x_dsa_cls_flower_stats(struct dsa_switch *ds, int port,
			    struct flow_cls_offload *cls, bool ingress)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	struct yt921x_acl_entry *entry;
	unsigned long lastused = 0;
	u64 counter;
	u64 delta;
	int entid;
	int res;

	if (!cls->cookie)
		return -EINVAL;
	if (!ingress || !dsa_is_user_port(ds, port))
		return -EOPNOTSUPP;

	mutex_lock(&priv->reg_lock);
	entid = yt921x_acl_find(priv, port, cls->cookie);
	if (entid == UINT_MAX) {
		res = -ENOENT;
		goto out_unlock;
	}

	entry = &priv->acl.entries[entid];
	if (entry->type == U32_MAX)
		entry = &priv->acl.entries[round_down(entid, YT921X_ACL_ENT_PER_BLK) +
					   entry->start];
	if (!(entry->action[0] & YT921X_ACL_ACTa_FLOW_STATS_EN) ||
	    entry->flow_stats_id == YT921X_ACL_FLOW_STATS_ID_INVALID) {
		flow_stats_update(&cls->stats, 0, 0, 0, 0, FLOW_ACTION_HW_STATS_DISABLED);
		res = 0;
		goto out_unlock;
	}

	res = yt921x_reg64_read(priv, YT921X_FLOWSTATn_STAT(entry->flow_stats_id),
				&counter);
	if (res)
		goto out_unlock;

	delta = counter >= entry->flow_stats_last ?
		counter - entry->flow_stats_last : counter;
	entry->flow_stats_last = counter;
	if (yt921x_flow_stats_pkt_mode())
		flow_stats_update(&cls->stats, 0, delta, 0, lastused,
				  FLOW_ACTION_HW_STATS_IMMEDIATE);
	else
		flow_stats_update(&cls->stats, delta, 0, 0, lastused,
				  FLOW_ACTION_HW_STATS_IMMEDIATE);
	res = 0;

out_unlock:
	mutex_unlock(&priv->reg_lock);

	return res;
}

/* Called with reg_lock held, only for DSA user ports. The reserved QinQ
 * block is outside the flower table and its CPU-port bits stay enabled.
 */
static void yt921x_acl_disable_idle_port(struct yt921x_priv *priv, int port)
{
	int res;

	for (unsigned int i = 0; i < YT921X_ACL_NUM; i++) {
		const struct yt921x_acl_entry *entry = &priv->acl.entries[i];

		if (entry->cookie && (entry->key[1] & YT921X_ACL_KEYb_SPORTn(port)))
			return;
	}
	res = yt921x_reg_clear_bits(priv, YT921X_ACL_PORT, BIT(port));
	if (res)
		YT921X_RECORD_ERR(priv, acl_commit_errors, YT921X_TELEM_STAGE_ACL_COMMIT,
				  res, port, YT921X_ACL_PORT, 0, 0);
}

int
yt921x_dsa_cls_flower_del(struct dsa_switch *ds, int port,
			  struct flow_cls_offload *cls, bool ingress)
{
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	u8 mirror_to_port = 0;
	bool mirror_en = false;
	int res;

	if (!cls->cookie)
		return -EINVAL;
	if (!ingress || !dsa_is_user_port(ds, port))
		return -EOPNOTSUPP;

	mutex_lock(&priv->reg_lock);
	res = yt921x_acl_del(priv, port, cls->cookie, &mirror_en, &mirror_to_port);
	if (!res) {
		yt921x_acl_disable_idle_port(priv, port);
		if (mirror_en)
			yt921x_acl_mirror_put(priv, mirror_to_port);
	}
	mutex_unlock(&priv->reg_lock);

	return res;
}

int
yt921x_dsa_cls_flower_add(struct dsa_switch *ds, int port,
			  struct flow_cls_offload *cls, bool ingress)
{
	struct yt921x_acl_entry group[YT921X_ACL_ENT_PER_BLK];
	u32 udfs_ctrl[YT921X_UDF_NUM] = {};
	const struct flow_rule *rule = flow_cls_offload_flow_rule(cls);
	const struct flow_action_entry *act;
	struct yt921x_priv *priv = yt921x_to_priv(ds);
	u32 flow_stats_id = YT921X_ACL_FLOW_STATS_ID_INVALID;
	unsigned int udfs_cnt = 0;
	u32 meter_id = YT921X_ACL_METER_ID_INVALID;
	bool mirror_prepared = false;
	bool stats = true;
	unsigned int size;
	int i;
	int res;

	if (!cls->cookie)
		return -EINVAL;
	if (!dsa_is_user_port(ds, port))
		return -EOPNOTSUPP;
	if (!ingress) {
		NL_SET_ERR_MSG_MOD(cls->common.extack,
				   "Hardware egress ACL is unsupported; rule inversion is not an egress selector");
		return -EOPNOTSUPP;
	}
	if (cls->common.chain_index) {
		NL_SET_ERR_MSG_MOD(cls->common.extack, "chain is not supported");
		return -EOPNOTSUPP;
	}

	if (!flow_action_mixed_hw_stats_check(&rule->action, cls->common.extack))
		return -EOPNOTSUPP;
	if (flow_action_has_entries(&rule->action)) {
		act = flow_action_first_entry_get(&rule->action);
		stats = act->hw_stats != FLOW_ACTION_HW_STATS_DISABLED;
		if (stats && !(act->hw_stats & FLOW_ACTION_HW_STATS_IMMEDIATE)) {
			NL_SET_ERR_MSG_MOD(cls->common.extack, "Only immediate or disabled stats are supported");
			return -EOPNOTSUPP;
		}
	}

	size = yt921x_acl_parse(group, BIT(port), udfs_ctrl, &udfs_cnt,
				priv, ds, cls, ingress);
	if (!size)
		return -EOPNOTSUPP;

	mutex_lock(&priv->reg_lock);
	if (priv->acl.fault) {
		NL_SET_ERR_MSG_MOD(cls->common.extack, "ACL rollback failed, restart switch before adding rules");
		res = -EIO;
		goto out_unlock;
	}
	if (yt921x_acl_find(priv, port, cls->cookie) != UINT_MAX) {
		NL_SET_ERR_MSG_MOD(cls->common.extack,
				   "Filter cookie already exists on this port");
		res = -EEXIST;
		goto out_unlock;
	}

	if (stats) {
		res = yt921x_acl_flow_stats_alloc(priv, &flow_stats_id);
		if (res) {
			NL_SET_ERR_MSG_MOD(cls->common.extack,
					   "No ACL counter available, use hw_stats disabled");
			goto out_unlock;
		}
		group[0].action[0] |= YT921X_ACL_ACTa_FLOW_STATS_EN |
			FIELD_PREP(YT921X_ACL_ACTa_FLOW_STATS_PTR, flow_stats_id);
	}
	group[0].flow_stats_id = flow_stats_id;
	group[0].flow_stats_last = 0;

	flow_action_for_each(i, act, &rule->action) {
		if (act->id == FLOW_ACTION_ACCEPT || act->id == FLOW_ACTION_DROP ||
		    act->id == FLOW_ACTION_TRAP)
			break;
		if (act->id != FLOW_ACTION_POLICE)
			continue;

		res = yt921x_police_validate(priv, port, &act->police, cls->common.extack);
		if (res)
			goto out_cleanup;
		res = yt921x_acl_meter_alloc(priv, &meter_id);
		if (res) {
			NL_SET_ERR_MSG_MOD(cls->common.extack,
					   "No ACL meter profile available");
			res = -ENOSPC;
			goto out_cleanup;
		}

		res = yt921x_acl_meter_apply(priv, port, meter_id,
					     act, cls->common.extack);
		if (res) {
			yt921x_acl_meter_free(priv, meter_id);
			meter_id = YT921X_ACL_METER_ID_INVALID;
			goto out_cleanup;
		}

		group[0].action[0] &= ~YT921X_ACL_ACTa_METER_ID_M;
		group[0].action[0] |= FIELD_PREP(YT921X_ACL_ACTa_METER_ID_M,
						 meter_id);
		group[0].meter_id = meter_id;
		break;
	}

	if (group[0].mirror_en) {
		res = yt921x_acl_mirror_get(priv, group[0].mirror_to_port,
					    cls->common.extack);
		if (res)
			goto out_cleanup;

		mirror_prepared = true;
	}

	res = yt921x_reg_set_bits(priv, YT921X_ACL_PORT, BIT(port));
	if (res)
		goto out_cleanup;

	res = yt921x_acl_add(priv, port, group, size, udfs_ctrl, udfs_cnt,
			     cls->common.extack);
	if (!res)
		goto out_unlock;
	yt921x_acl_disable_idle_port(priv, port);

out_cleanup:
	if (res && meter_id != YT921X_ACL_METER_ID_INVALID) {
		yt921x_acl_meter_clear_hw(priv, meter_id);
		yt921x_acl_meter_free(priv, meter_id);
	}
	if (res && flow_stats_id != YT921X_ACL_FLOW_STATS_ID_INVALID) {
		yt921x_acl_flow_stats_clear_hw(priv, flow_stats_id);
		yt921x_acl_flow_stats_free(priv, flow_stats_id);
	}
	if (res && mirror_prepared)
		yt921x_acl_mirror_put(priv, group[0].mirror_to_port);
out_unlock:
	mutex_unlock(&priv->reg_lock);

	return res;
}


static int
yt921x_mirror_prio_map_apply(struct yt921x_priv *priv, bool enable)
{
	u32 val;
	u32 ctrl = 0;
	int res;

	if (enable) {
		ctrl |= YT921X_MIRROR_PRIO_MAP_IGR_EN;
		ctrl |= YT921X_MIRROR_PRIO_MAP_IGR_PRIO
			(YT921X_MIRROR_PRIO_MAP_DEFAULT_PRIO);
		ctrl |= YT921X_MIRROR_PRIO_MAP_EGR_EN;
		ctrl |= YT921X_MIRROR_PRIO_MAP_EGR_PRIO
			(YT921X_MIRROR_PRIO_MAP_DEFAULT_PRIO);
	}

	res = yt921x_reg_read(priv, YT921X_MIRROR_PRIO_MAP, &val);
	if (res)
		return res;
	if (val == ctrl)
		return 0;

	return yt921x_reg_write(priv, YT921X_MIRROR_PRIO_MAP, ctrl);
}

int
yt921x_mirror_del(struct yt921x_priv *priv, int port, bool ingress)
{
	u32 src_mask;
	u32 val;
	u32 ctrl;
	bool mirror_active;
	int res;

	if (ingress)
		src_mask = YT921X_MIRROR_IGR_PORTn(port);
	else
		src_mask = YT921X_MIRROR_EGR_PORTn(port);

	res = yt921x_reg_read(priv, YT921X_MIRROR, &val);
	if (res)
		return res;

	ctrl = val & ~src_mask;
	mirror_active = priv->acl_mirror_count ||
		(ctrl & (YT921X_MIRROR_EGR_PORTS_M | YT921X_MIRROR_IGR_PORTS_M));
	if (!mirror_active)
		ctrl &= ~YT921X_MIRROR_PORT_M;
	if (ctrl != val) {
		res = yt921x_reg_write(priv, YT921X_MIRROR, ctrl);
		if (res)
			return res;
	}

	if (!mirror_active)
		return yt921x_mirror_prio_map_apply(priv, false);

	return 0;
}

int
yt921x_mirror_add(struct yt921x_priv *priv, int port, bool ingress,
		  int to_local_port, struct netlink_ext_ack *extack)
{
	u32 srcs;
	u32 ctrl;
	u32 val;
	u32 dst;
	bool changed;
	int res;

	if (ingress)
		srcs = YT921X_MIRROR_IGR_PORTn(port);
	else
		srcs = YT921X_MIRROR_EGR_PORTn(port);
	dst = YT921X_MIRROR_PORT(to_local_port);

	res = yt921x_reg_read(priv, YT921X_MIRROR, &val);
	if (res)
		return res;

	if (priv->acl_mirror_count && priv->acl_mirror_to_port != to_local_port) {
		NL_SET_ERR_MSG_MOD(extack, "ACL mirror owns a different destination port");
		return -EBUSY;
	}

	/* DSA deletes by source and direction, without a filter cookie. */
	if (val & srcs) {
		NL_SET_ERR_MSG_MOD(extack, "This port direction already has a mirror");
		return -EBUSY;
	}
	if ((val & (YT921X_MIRROR_EGR_PORTS_M | YT921X_MIRROR_IGR_PORTS_M)) &&
	    (val & YT921X_MIRROR_PORT_M) != dst) {
		NL_SET_ERR_MSG_MOD(extack,
				   "Sniffer port is already configured, delete existing rules & retry");
		return -EBUSY;
	}

	ctrl = val & ~YT921X_MIRROR_PORT_M;
	ctrl |= srcs;
	ctrl |= dst;
	changed = ctrl != val;

	if (changed) {
		res = yt921x_reg_write(priv, YT921X_MIRROR, ctrl);
		if (res)
			return res;
	}

	res = yt921x_mirror_prio_map_apply(priv, true);
	if (res && changed)
		yt921x_reg_write(priv, YT921X_MIRROR, val);

	return res;
}

static int yt921x_acl_mirror_get(struct yt921x_priv *priv, int to_local_port,
				 struct netlink_ext_ack *extack)
{
	u32 val;
	u32 dst;
	u32 ctrl;
	int res;

	if (priv->acl_mirror_count) {
		if (priv->acl_mirror_to_port != to_local_port) {
			NL_SET_ERR_MSG_MOD(extack,
					   "ACL mirror uses one global destination port");
			return -EBUSY;
		}

		priv->acl_mirror_count++;
		return 0;
	}

	dst = YT921X_MIRROR_PORT(to_local_port);
	res = yt921x_reg_read(priv, YT921X_MIRROR, &val);
	if (res)
		return res;

	if ((val & (YT921X_MIRROR_EGR_PORTS_M | YT921X_MIRROR_IGR_PORTS_M)) &&
	    (val & YT921X_MIRROR_PORT_M) != dst) {
		NL_SET_ERR_MSG_MOD(extack,
				   "Sniffer port already configured with a different destination");
		return -EBUSY;
	}

	ctrl = (val & ~YT921X_MIRROR_PORT_M) | dst;
	if (ctrl != val) {
		res = yt921x_reg_write(priv, YT921X_MIRROR, ctrl);
		if (res)
			return res;
	}

	res = yt921x_mirror_prio_map_apply(priv, true);
	if (res) {
		if (ctrl != val)
			yt921x_reg_write(priv, YT921X_MIRROR, val);
		return res;
	}

	priv->acl_mirror_to_port = to_local_port;
	priv->acl_mirror_count = 1;

	return 0;
}

static void yt921x_acl_mirror_put(struct yt921x_priv *priv, int to_local_port)
{
	u32 val;
	u32 ctrl;
	bool mirror_active;

	if (!priv->acl_mirror_count)
		return;
	if (priv->acl_mirror_to_port != to_local_port)
		return;

	priv->acl_mirror_count--;
	if (priv->acl_mirror_count)
		return;

	priv->acl_mirror_to_port = -1;

	if (yt921x_reg_read(priv, YT921X_MIRROR, &val))
		return;

	ctrl = val;
	mirror_active = !!(ctrl & (YT921X_MIRROR_EGR_PORTS_M |
				   YT921X_MIRROR_IGR_PORTS_M));
	if (!mirror_active) {
		ctrl &= ~YT921X_MIRROR_PORT_M;
		if (ctrl != val)
			yt921x_reg_write(priv, YT921X_MIRROR, ctrl);
		yt921x_mirror_prio_map_apply(priv, false);
	}
}
