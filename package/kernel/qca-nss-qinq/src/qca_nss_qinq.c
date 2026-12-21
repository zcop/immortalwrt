// SPDX-License-Identifier: GPL-2.0-only
/*
 * Ported from the preserved Kuncy7/QinQ reference to qosmio native NSS-DP.
 * The stmmac takeover controller is not used. YT921x and QCA8337 exact-port
 * QinQ transports are admitted.
 *
 * qca-nss-qinq: NSS firmware VLAN interfaces for the user ports of a DSA
 * switch carrying exact port SVIDs in an outer 802.1ad tag.
 *
 * Each physical port has a root identified by its conduit and outer
 * 802.1ad SVID. Each 802.1Q customer or internal VID has a leaf under
 * that root. ECM resolves these pairs when installing accelerated rules.
 * Netdev and switchdev events invalidate rules and reconcile the nodes.
 *
 * The firmware hands out dynamic interface numbers next-fit and does not
 * reuse a freed slot until the cursor wraps, which takes a moment: after
 * ~118 allocations since boot an allocation can fail for a few seconds
 * (measured on a GL-B3000, 2026-09-11). A failed allocation is retried
 * with a delay instead of being given up on.
 */
#include <linux/module.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/if_vlan.h>
#include <linux/if_bridge.h>
#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <linux/workqueue.h>
#include <linux/rtnetlink.h>
#include <linux/dsa/8021q.h>
#include <linux/dsa/yt921x_qinq.h>
#include <linux/dsa/qca_qinq.h>
#include <net/dsa.h>
#include <net/switchdev.h>
#include <nss_api_if.h>

/* for ECM (qca-nss-ecm resolves them with symbol_get(), no link dependency) */
int qca_nss_qinq_root_if_num(struct net_device *conduit, u16 vid);
int qca_nss_qinq_lookup(struct net_device *conduit, u16 svid, u16 vid);

/* Both admitted QinQ protocols use an outer 0x88a8 service tag. */
static unsigned int port_id_tpid = ETH_P_8021AD;
module_param(port_id_tpid, uint, 0444);
MODULE_PARM_DESC(port_id_tpid,
		 "QinQ outer TPID; must be 0x88a8");

/*
 * A port-ID port costs a root plus one leaf per inner VID, and the firmware
 * pool of 128 dynamic interfaces is shared with PPPoE and VAPs, so the glue
 * stops well short of it.
 */
#define DSA_NSS_MAX_NODES	64
#define DSA_NSS_COALESCE_MS	100
#define DSA_NSS_RETRY_MS	2000
#define DSA_NSS_MAX_RETRIES	30

struct dsa_nss_node {
	bool ready;			/* Published only after firmware configuration ACK */
	u16 svid;			/* outer port-ID VID */
	u16 vid;			/* node VID, 0 = port root in port-ID mode */
	int parent_if_num;		/* root node of a leaf, -1 otherwise */
	int if_num;			/* NSS dynamic interface, -1 = none */
	int phys_if;			/* conduit's NSS physical interface */
	struct net_device *ndev;	/* bound port or VLAN upper, held */
	u8 mac[ETH_ALEN];
	unsigned int mtu;
};

struct dsa_nss_want {
	u16 svid;
	u16 vid;
	int phys_if;
	struct net_device *ndev;
};

static struct dsa_nss_node dsa_nss_nodes[DSA_NSS_MAX_NODES];
static DEFINE_MUTEX(dsa_nss_lock);	/* nodes[] */
static DEFINE_SPINLOCK(dsa_nss_table_lock);	/* if_num publish, for lookups from softirq */
static struct delayed_work dsa_nss_work;
static unsigned int dsa_nss_retries;
static bool dsa_nss_waiting_phys;
static bool dsa_nss_reconfiguring;
static bool dsa_nss_stopping;
static bool dsa_nss_incomplete;
static bool dsa_nss_truncated;
static bool dsa_nss_retry_exhausted;	/* unresolved nodes are no longer retryable */
static unsigned int dsa_nss_generation;	/* bumped by every schedule */
static atomic_t dsa_nss_changed = ATOMIC_INIT(1);

/* Optional ECM module: invalidate accelerated rules before topology changes. */
void ecm_nss_qinq_defunct_all(void);

static void dsa_nss_defunct(void)
{
	void (*fn)(void) = symbol_get(ecm_nss_qinq_defunct_all);

	if (fn) {
		/* Drain packet handlers that resolved a leaf before admission closed. */
		synchronize_net();
		fn();
		symbol_put(ecm_nss_qinq_defunct_all);
	}
}

/* Called under RTNL by immediate notifiers and the worker. Consume before
 * flushing so a schedule during the flush remains pending for its generation.
 */
static void dsa_nss_defunct_pending(void)
{
	if (atomic_xchg(&dsa_nss_changed, 0))
		dsa_nss_defunct();
}

static atomic_t dsa_nss_resyncs = ATOMIC_INIT(0);
static atomic_t dsa_nss_alloc_failures = ATOMIC_INIT(0);
static atomic_t dsa_nss_creates = ATOMIC_INIT(0);
static atomic_t dsa_nss_destroys = ATOMIC_INIT(0);
static struct dentry *dsa_nss_dentry;

static bool dsa_nss_is_root(const struct dsa_nss_node *n)
{
	return n->vid == 0;
}

/*
 * ===== firmware node create / destroy (dsa_nss_lock held) =====
 */

/* An unsuccessful deallocation may have reached firmware. Retain the ID
 * for diagnostics, but never deallocate it again on that evidence alone.
 * A fresh allocation of the same ID resolves the previous uncertainty.
 * Access is serialized by dsa_nss_lock.
 */
static bool dsa_nss_unconfirmed[NSS_MAX_DYNAMIC_INTERFACES];

static bool dsa_nss_release(int if_num)
{
	if (nss_dynamic_interface_dealloc_node(if_num, NSS_DYNAMIC_INTERFACE_TYPE_VLAN) ==
	    NSS_TX_SUCCESS)
		return true;

	dsa_nss_unconfirmed[if_num - NSS_DYNAMIC_IF_START] = true;
	pr_warn("qca-nss-qinq: firmware release of VLAN interface %d unconfirmed\n", if_num);
	return false;
}

static void dsa_nss_node_destroy(struct dsa_nss_node *n, const char *why)
{
	if (n->if_num < 0)
		return;

	/* Stop new lookups before unregistering or returning the firmware slot. */
	spin_lock_bh(&dsa_nss_table_lock);
	n->ready = false;
	spin_unlock_bh(&dsa_nss_table_lock);

	pr_info("qca-nss-qinq: %s: drop vlan node if_num %d svid %u vid %u (%s)\n",
		netdev_name(n->ndev), n->if_num, n->svid, n->vid, why);
	nss_unregister_vlan_if(n->if_num);
	if (dsa_nss_release(n->if_num))
		atomic_inc(&dsa_nss_destroys);
	dev_put(n->ndev);
	n->ndev = NULL;
	spin_lock_bh(&dsa_nss_table_lock);
	n->if_num = -1;
	n->parent_if_num = -1;
	spin_unlock_bh(&dsa_nss_table_lock);
}

/*
 * A node belongs to @dev when it is bound to @dev, or when it is a leaf
 * whose root - allocated, ready or not - is bound to @dev. The customer
 * leaves of an unaware bridge can be bound to the bridge VLAN upper while
 * their root stays with the DSA port, so the root decides for them.
 */
static bool dsa_nss_node_owned_by(const struct dsa_nss_node *n,
				  const struct net_device *dev)
{
	int i;

	if (!dev || n->ndev == dev)
		return true;
	if (dsa_nss_is_root(n) || n->parent_if_num < 0)
		return false;
	for (i = 0; i < DSA_NSS_MAX_NODES; i++) {
		const struct dsa_nss_node *root = &dsa_nss_nodes[i];

		if (root->if_num >= 0 && dsa_nss_is_root(root) &&
		    root->if_num == n->parent_if_num && root->ndev == dev)
			return true;
	}
	return false;
}

/* Leaves first: the firmware unhooks a parent only after its children. */
static void dsa_nss_destroy_nodes(struct net_device *dev, const char *why)
{
	int i, pass;

	for (pass = 0; pass < 2; pass++)
		for (i = 0; i < DSA_NSS_MAX_NODES; i++) {
			struct dsa_nss_node *n = &dsa_nss_nodes[i];

			if (n->if_num < 0 || dsa_nss_is_root(n) != pass)
				continue;
			if (!dsa_nss_node_owned_by(n, dev))
				continue;
			dsa_nss_node_destroy(n, why);
		}
}

/* -EAGAIN: no interface number right now, worth a retry; -EIO: hard fail */
static int dsa_nss_node_create(struct dsa_nss_node *n,
			       const struct dsa_nss_want *w, int parent_if_num,
			       struct net_device *binding)
{
	struct net_device *ndev = w->ndev;
	u32 tag;
	int if_num, parent;

	if_num = nss_dynamic_interface_alloc_node(NSS_DYNAMIC_INTERFACE_TYPE_VLAN);
	if (if_num < 0) {
		atomic_inc(&dsa_nss_alloc_failures);
		return -EAGAIN;
	}

	dsa_nss_unconfirmed[if_num - NSS_DYNAMIC_IF_START] = false;
	if (w->vid)
		tag = (ETH_P_8021Q << 16) | w->vid;
	else
		tag = (port_id_tpid << 16) | w->svid;
	parent = parent_if_num >= 0 ? parent_if_num : w->phys_if;

	n->svid = w->svid;
	n->vid = w->vid;
	n->parent_if_num = parent_if_num;
	n->phys_if = w->phys_if;
	n->ndev = ndev;
	dev_hold(ndev);
	ether_addr_copy(n->mac, ndev->dev_addr);
	n->mtu = ndev->mtu;

	if (!nss_register_vlan_if(if_num, NULL, binding, 0, n)) {
		pr_warn("qca-nss-qinq: %s: register of if_num %d failed\n",
			netdev_name(ndev), if_num);
		dsa_nss_release(if_num);
		dev_put(ndev);
		n->ndev = NULL;
		n->parent_if_num = -1;
		return -EIO;
	}
	spin_lock_bh(&dsa_nss_table_lock);
	n->if_num = if_num;
	atomic_inc(&dsa_nss_creates);
	spin_unlock_bh(&dsa_nss_table_lock);

	if (nss_vlan_tx_set_mac_addr_msg(if_num, n->mac) != NSS_TX_SUCCESS ||
	    nss_vlan_tx_set_mtu_msg(if_num, n->mtu) != NSS_TX_SUCCESS ||
	    nss_vlan_tx_add_tag_msg(if_num, tag, parent, w->phys_if) !=
			NSS_TX_SUCCESS) {
		pr_warn("qca-nss-qinq: %s: firmware refused vlan node if_num %d tag %#x on phys_if %d parent %d\n",
			netdev_name(ndev), if_num, tag, w->phys_if, parent);
		dsa_nss_node_destroy(n, "setup failed");
		return -EIO;
	}

	spin_lock_bh(&dsa_nss_table_lock);
	n->ready = true;
	spin_unlock_bh(&dsa_nss_table_lock);

	pr_info("qca-nss-qinq: %s: vlan node if_num %d svid %u vid %u parent %d phys_if %d\n",
		netdev_name(ndev), if_num, w->svid, w->vid, parent_if_num, w->phys_if);
	return 0;
}

/*
 * ===== desired topology (rtnl held) =====
 */

/* Admit explicit exact-port QinQ protocols, not arbitrary tag_8021q users. */
static bool dsa_nss_port_is_qca(const struct dsa_port *dp)
{
	return dp->ds && dp->ds->dst && dp->ds->dst->tag_ops &&
	       dp->ds->dst->tag_ops->proto == DSA_TAG_PROTO_QCA_QINQ;
}

static bool dsa_nss_port_is_8021q(const struct dsa_port *dp)
{
	return dp->cpu_dp && dp->ds && dp->ds->tag_8021q_ctx &&
	       dp->ds->dst && dp->ds->dst->tag_ops &&
	       (dp->ds->dst->tag_ops->proto == DSA_TAG_PROTO_YT921X_QINQ ||
		dsa_nss_port_is_qca(dp));
}

/* The tag_8021q DSA port behind @dev: @dev itself, or the real device of an
 * 802.1Q upper of one (wan.35). NULL for anything else.
 */
static struct dsa_port *dsa_nss_port_of(struct net_device *dev, bool *upper)
{
	struct dsa_port *dp;

	*upper = false;
	if (is_vlan_dev(dev)) {
		dev = vlan_dev_real_dev(dev);
		*upper = true;
	}
	if (!dsa_user_dev_check(dev))
		return NULL;
	dp = dsa_port_from_netdev(dev);
	if (IS_ERR_OR_NULL(dp) || !dsa_nss_port_is_8021q(dp))
		return NULL;
	return dp;
}

/* One entry per (svid, vid, phys_if). False when the table is full. */
static bool dsa_nss_want_add(struct dsa_nss_want *want, int *n, int max,
			     u16 svid, u16 vid, int phys_if,
			     struct net_device *ndev)
{
	int i;

	for (i = 0; i < *n; i++)
		if (want[i].svid == svid && want[i].vid == vid &&
		    want[i].phys_if == phys_if)
			return true;	/* the bridge already has its entry */
	if (*n == max) {
		dsa_nss_truncated = true;
		pr_warn_once("qca-nss-qinq: more than %d nodes wanted, rest ignored\n", max);
		return false;
	}
	want[*n].svid = svid;
	want[*n].vid = vid;
	want[*n].phys_if = phys_if;
	want[*n].ndev = ndev;
	(*n)++;
	return true;
}

/* One leaf per live customer VLAN upper of an unaware bridge on a port. */
static bool dsa_nss_collect_bridge_uppers(struct dsa_nss_want *want, int *n,
					  int max, struct dsa_port *dp,
					  u16 svid, int phys_if)
{
	struct net_device *dev;

	if (dsa_nss_port_is_qca(dp))
		return true;

	for_each_netdev(&init_net, dev) {
		u16 vid;

		rcu_read_lock();
		if (!dsa_yt921x_qinq_bridge_upper_valid(dp, dev)) {
			rcu_read_unlock();
			continue;
		}
		vid = vlan_dev_vlan_id(dev);
		rcu_read_unlock();

		if (!dsa_nss_want_add(want, n, max, svid, vid, phys_if, dev))
			return false;
	}
	return true;
}

/*
 * Port-ID mode: the outer tag is the physical port's standalone VID, so
 * every port gets its own root, and the leaf VIDs are the ones the QinQ
 * tagger puts inside. A registered standalone 802.1Q upper adds its own
 * customer leaf, alongside the base port's untagged standalone leaf.
 */
static int dsa_nss_collect_port_pass(struct dsa_nss_want *want, int n, int max,
				     bool customers)
{
	struct net_device *dev;

	for_each_netdev(&init_net, dev) {
		struct net_device *conduit;
		struct dsa_port *dp;
		int phys_if;
		bool upper;
		u16 svid;

		dp = dsa_nss_port_of(dev, &upper);
		if (!dp || (upper && !customers))
			continue;
		/* QCA customer uppers require the live standalone switch policy. */
		if (dsa_nss_port_is_qca(dp) &&
		    netdev_master_upper_dev_get(dp->user) != dsa_port_bridge_dev_get(dp))
			continue;
		if (upper) {
			bool valid;

			rcu_read_lock();
			valid = vlan_dev_vlan_proto(dev) == htons(ETH_P_8021Q) &&
				!netdev_master_upper_dev_get_rcu(dev) &&
				(dsa_nss_port_is_qca(dp) ?
				 dsa_qca_qinq_direct_vid_valid(dp, vlan_dev_vlan_id(dev)) :
				 dsa_yt921x_qinq_direct_vid_valid(dp, vlan_dev_vlan_id(dev)));
			rcu_read_unlock();
			if (!valid)
				continue;
		}

		conduit = dp->cpu_dp->conduit;
		phys_if = nss_cmn_get_interface_number_by_dev(conduit);
		if (phys_if < 0 || phys_if >= NSS_MAX_PHYSICAL_INTERFACES) {
			dsa_nss_waiting_phys = true;
			continue;
		}	/* conduit not armed as a firmware port */

		svid = dsa_tag_8021q_standalone_vid(dp);
		if (!customers && !dsa_nss_want_add(want, &n, max, svid, 0, phys_if, dp->user))
			return n;
		if (upper) {
			if (!dsa_nss_want_add(want, &n, max, svid,
					      vlan_dev_vlan_id(dev), phys_if, dev))
				return n;
			continue;
		}

		if (dp->bridge &&
		    br_vlan_enabled(dsa_port_bridge_dev_get(dp))) {
			/* one leaf per customer VID the port carries */
			struct bridge_vlan_info vinfo;
			u16 vid;

			if (!customers)
				continue;
			for (vid = 1; vid < VLAN_N_VID; vid++) {
				if (br_vlan_get_info(dev, vid, &vinfo))
					continue;
				if (!(dsa_nss_port_is_qca(dp) ?
				      dsa_qca_qinq_customer_vid_valid(dp->ds, vid) :
				      dsa_yt921x_qinq_customer_vid_valid(dp->ds, vid)))
					continue;
				if (!dsa_nss_want_add(want, &n, max, svid, vid,
						      phys_if, dev))
					return n;
			}
		} else if (dp->bridge) {
			unsigned int vbid = dsa_port_bridge_num_get(dp);

			/* the QinQ tagger keys the inner tag on bridge_num */
			if (!customers && vbid &&
			    !dsa_nss_want_add(want, &n, max, svid,
					      dsa_tag_8021q_bridge_vid(vbid),
					      phys_if, dev))
				return n;
			/* customer VLANs routed above the unaware bridge */
			if (customers && !dsa_nss_collect_bridge_uppers(want, &n, max, dp,
							   svid, phys_if))
				return n;
		} else if (!customers) {
			/* the tagger's inner tag is the port's own VID */
			if (!dsa_nss_want_add(want, &n, max, svid, svid,
					      phys_if, dev))
				return n;
		}
	}
	return n;
}

static int dsa_nss_collect(struct dsa_nss_want *want, int max)
{
	int n = dsa_nss_collect_port_pass(want, 0, max, false);

	return dsa_nss_collect_port_pass(want, n, max, true);
}

/* Called with the table spinlock held. */
static bool dsa_nss_parent_ready(const struct dsa_nss_node *leaf)
{
	int i;

	if (!leaf->vid)
		return true;
	for (i = 0; i < DSA_NSS_MAX_NODES; i++) {
		const struct dsa_nss_node *root = &dsa_nss_nodes[i];

		if (root->ready && !root->vid && root->if_num >= 0 &&
		    root->if_num == leaf->parent_if_num &&
		    root->svid == leaf->svid && root->phys_if == leaf->phys_if)
			return true;
	}
	return false;
}

static int dsa_nss_lookup(int phys_if, u16 svid, u16 vid)
{
	int i, if_num = -1;

	spin_lock_bh(&dsa_nss_table_lock);
	if (READ_ONCE(dsa_nss_stopping) || dsa_nss_reconfiguring) {
		spin_unlock_bh(&dsa_nss_table_lock);
		return -1;
	}
	for (i = 0; i < DSA_NSS_MAX_NODES; i++) {
		const struct dsa_nss_node *n = &dsa_nss_nodes[i];

		if (n->ready && n->svid == svid && n->vid == vid &&
		    n->phys_if == phys_if && n->if_num >= 0 && dsa_nss_parent_ready(n)) {
			if_num = n->if_num;
			break;
		}
	}
	spin_unlock_bh(&dsa_nss_table_lock);
	return if_num;
}

/*
 * qca_nss_qinq_root_if_num()
 *	The port node of @vid on the phys_if of @conduit, -1 when there is none.
 *
 * @vid is the exact outer port ID.
 *
 * For ECM, callable from softirq.
 */
int qca_nss_qinq_root_if_num(struct net_device *conduit, u16 vid)
{
	int phys_if;

	phys_if = nss_cmn_get_interface_number_by_dev(conduit);
	if (phys_if < 0)
		return -1;
	return dsa_nss_lookup(phys_if, vid, 0);
}
EXPORT_SYMBOL_GPL(qca_nss_qinq_root_if_num);

/*
 * qca_nss_qinq_lookup()
 *	The leaf of @vid inside port @svid on @conduit's phys_if, -1 when
 *	there is none. @vid == 0 returns the port root.
 *
 * Port-ID mode only: a VLAN-aware bridge port has one node per customer
 * VID, so the flow's VLAN pair, not the netdev alone, names its node.
 */
int qca_nss_qinq_lookup(struct net_device *conduit, u16 svid, u16 vid)
{
	int phys_if;

	phys_if = nss_cmn_get_interface_number_by_dev(conduit);
	if (phys_if < 0)
		return -1;
	return dsa_nss_lookup(phys_if, svid, vid);
}
EXPORT_SYMBOL_GPL(qca_nss_qinq_lookup);

/*
 * Resolve an exact leaf. A zero customer VID is accepted only if this
 * port has one ready leaf; never guess among several customer VLANs.
 *
 * -EAGAIN while a resync is still retryable: ECM can leave the rule
 * decelerated and try again on a later packet. After give-up or during
 * shutdown the legacy negative result applies.
 */
int qca_nss_qinq_resolve(struct net_device *conduit, u16 svid, u16 *vid);
int qca_nss_qinq_resolve(struct net_device *conduit, u16 svid, u16 *vid)
{
	int phys_if = nss_cmn_get_interface_number_by_dev(conduit);
	int result = -1, i;
	u16 selected = 0;

	if (phys_if < 0)
		return -1;
	spin_lock_bh(&dsa_nss_table_lock);
	if (READ_ONCE(dsa_nss_stopping))
		goto out;
	if (dsa_nss_reconfiguring || (!*vid && dsa_nss_incomplete)) {
		if (!dsa_nss_retry_exhausted)
			result = -EAGAIN;
		goto out;
	}
	if (!*vid && dsa_nss_truncated)
		goto out;
	for (i = 0; i < DSA_NSS_MAX_NODES; i++) {
		struct dsa_nss_node *n = &dsa_nss_nodes[i];

		if (!n->ready || n->if_num < 0 || !n->vid ||
		    n->phys_if != phys_if || n->svid != svid ||
		    (*vid && n->vid != *vid) || !dsa_nss_parent_ready(n))
			continue;
		if (result >= 0 && selected != n->vid) {
			result = -1;
			goto out;
		}
		selected = n->vid;
		result = n->if_num;
	}
	if (result >= 0)
		*vid = selected;
	else if (dsa_nss_incomplete && !dsa_nss_retry_exhausted)
		result = -EAGAIN;
out:
	spin_unlock_bh(&dsa_nss_table_lock);
	return result;
}
EXPORT_SYMBOL_GPL(qca_nss_qinq_resolve);

static struct dsa_nss_node *dsa_nss_find_root(u16 svid, int phys_if)
{
	int i;

	for (i = 0; i < DSA_NSS_MAX_NODES; i++) {
		struct dsa_nss_node *n = &dsa_nss_nodes[i];

		if (n->ready && n->if_num >= 0 && dsa_nss_is_root(n) &&
		    n->svid == svid && n->phys_if == phys_if)
			return n;
	}
	return NULL;
}

static bool dsa_nss_node_matches(const struct dsa_nss_node *n,
				 const struct dsa_nss_want *w)
{
	const struct dsa_nss_node *root;

	if (!n->ready || n->if_num < 0 || n->svid != w->svid || n->vid != w->vid ||
	    n->phys_if != w->phys_if || n->ndev != w->ndev ||
	    n->mtu != w->ndev->mtu ||
	    !ether_addr_equal(n->mac, w->ndev->dev_addr))
		return false;

	if (!n->vid)
		return true;

	/* a leaf is only good while its root is the published one */
	root = dsa_nss_find_root(n->svid, n->phys_if);
	return root && root->if_num == n->parent_if_num;
}

static bool dsa_nss_root_wanted(const struct dsa_nss_node *root,
				const struct dsa_nss_want *want, int nwant)
{
	int j;

	for (j = 0; j < nwant; j++)
		if (want[j].vid == 0 && dsa_nss_node_matches(root, &want[j]))
			return true;
	return false;
}

/* returns true when something could not be allocated and a retry is due */
static bool dsa_nss_resync(unsigned int generation)
{
	struct dsa_nss_want want[DSA_NSS_MAX_NODES];
	bool again = false, drain_on_removal;
	int nwant, i, j;

	atomic_inc(&dsa_nss_resyncs);
	rtnl_lock();
	mutex_lock(&dsa_nss_lock);

	spin_lock_bh(&dsa_nss_table_lock);
	drain_on_removal = !dsa_nss_reconfiguring && dsa_nss_incomplete;
	dsa_nss_reconfiguring = true;
	spin_unlock_bh(&dsa_nss_table_lock);
	dsa_nss_defunct_pending();
	/* Readers are excluded until this generation is published. */
	dsa_nss_truncated = false;
	dsa_nss_waiting_phys = false;
	nwant = dsa_nss_collect(want, DSA_NSS_MAX_NODES);
	again = dsa_nss_waiting_phys;

	/* tear down stale leaves before their roots */
	for (i = 0; i < DSA_NSS_MAX_NODES; i++) {
		struct dsa_nss_node *n = &dsa_nss_nodes[i];
		struct dsa_nss_node *root;

		if (n->if_num < 0 || dsa_nss_is_root(n))
			continue;
		for (j = 0; j < nwant; j++)
			if (dsa_nss_node_matches(n, &want[j]))
				break;
		if (j < nwant) {
			root = dsa_nss_find_root(n->svid, n->phys_if);
			if (root && dsa_nss_root_wanted(root, want, nwant))
				continue;
		}
		if (drain_on_removal) {
			dsa_nss_defunct();
			drain_on_removal = false;
		}
		dsa_nss_node_destroy(n, "topology changed");
	}

	for (i = 0; i < DSA_NSS_MAX_NODES; i++) {
		struct dsa_nss_node *n = &dsa_nss_nodes[i];

		if (n->if_num < 0 || !dsa_nss_is_root(n) ||
		    dsa_nss_root_wanted(n, want, nwant))
			continue;
		if (drain_on_removal) {
			dsa_nss_defunct();
			drain_on_removal = false;
		}
		for (j = 0; j < DSA_NSS_MAX_NODES; j++) {
			struct dsa_nss_node *l = &dsa_nss_nodes[j];

			if (l->if_num >= 0 && !dsa_nss_is_root(l) &&
			    l->parent_if_num == n->if_num)
				dsa_nss_node_destroy(l, "parent rebuilt");
		}
		dsa_nss_node_destroy(n, "topology changed");
	}

	/* build roots before their leaves */
	for (j = 0; j < nwant; j++) {
		struct dsa_nss_node *free = NULL;
		int ret;

		if (want[j].vid)
			continue;
		for (i = 0; i < DSA_NSS_MAX_NODES; i++) {
			struct dsa_nss_node *n = &dsa_nss_nodes[i];

			if (n->if_num >= 0) {
				if (dsa_nss_node_matches(n, &want[j]))
					break;
				continue;
			}
			if (!free)
				free = n;
		}
		if (i < DSA_NSS_MAX_NODES)
			continue;	/* already there */
		if (!free)
			break;
		ret = dsa_nss_node_create(free, &want[j], -1, want[j].ndev);
		if (ret)
			again = true;
	}

	for (j = 0; j < nwant; j++) {
		struct dsa_nss_node *free = NULL, *root = NULL;
		struct net_device *binding = want[j].ndev;
		int ret;

		if (!want[j].vid)
			continue;
		root = dsa_nss_find_root(want[j].svid, want[j].phys_if);
		if (!root) {
			again = true;
			continue;
		}

		for (i = 0; i < DSA_NSS_MAX_NODES; i++) {
			struct dsa_nss_node *n = &dsa_nss_nodes[i];

			if (n->if_num >= 0) {
				if (dsa_nss_node_matches(n, &want[j]))
					break;
				continue;
			}
			if (!free)
				free = n;
		}
		if (i < DSA_NSS_MAX_NODES)
			continue;	/* already there */
		if (!free)
			break;
		/* A bridge upper supplies MAC and MTU to multiple leaves.
		 * Register each such leaf against its owning DSA port.
		 */
		if (is_vlan_dev(binding) &&
		    netif_is_bridge_master(vlan_dev_real_dev(binding)))
			binding = root->ndev;
		ret = dsa_nss_node_create(free, &want[j], root->if_num, binding);
		if (ret)
			again = true;
	}

	spin_lock_bh(&dsa_nss_table_lock);
	if (generation == dsa_nss_generation) {
		dsa_nss_incomplete = again;
		dsa_nss_reconfiguring = false;
	}
	spin_unlock_bh(&dsa_nss_table_lock);
	mutex_unlock(&dsa_nss_lock);
	rtnl_unlock();
	return again;
}

static void dsa_nss_work_fn(struct work_struct *work)
{
	unsigned int generation;
	bool again;

	if (READ_ONCE(dsa_nss_stopping))
		return;
	spin_lock_bh(&dsa_nss_table_lock);
	generation = dsa_nss_generation;
	spin_unlock_bh(&dsa_nss_table_lock);
	again = dsa_nss_resync(generation);

	spin_lock_bh(&dsa_nss_table_lock);
	if (generation == dsa_nss_generation && !READ_ONCE(dsa_nss_stopping)) {
		if (!again) {
			dsa_nss_retries = 0;
		} else if (dsa_nss_retries < DSA_NSS_MAX_RETRIES) {
			dsa_nss_retries++;
			schedule_delayed_work(&dsa_nss_work,
					      msecs_to_jiffies(DSA_NSS_RETRY_MS));
		} else {
			dsa_nss_retry_exhausted = true;
			pr_warn("qca-nss-qinq: retry limit reached; write 1 to debugfs 'resync' to try again\n");
		}
	}
	spin_unlock_bh(&dsa_nss_table_lock);
}

static void dsa_nss_schedule(void)
{
	if (READ_ONCE(dsa_nss_stopping))
		return;
	/* Stop new rule lookups immediately, before the coalesced work runs. */
	spin_lock_bh(&dsa_nss_table_lock);
	dsa_nss_reconfiguring = true;
	dsa_nss_retry_exhausted = false;
	dsa_nss_retries = 0;
	dsa_nss_generation++;
	atomic_set(&dsa_nss_changed, 1);
	spin_unlock_bh(&dsa_nss_table_lock);
	mod_delayed_work(system_wq, &dsa_nss_work,
			 msecs_to_jiffies(DSA_NSS_COALESCE_MS));
}

/*
 * ===== netdev events =====
 */

/* A one-level VLAN upper of a bridge master. At NETDEV_UNREGISTER the
 * VLAN core has already unpublished the upper, so classify structurally
 * and release our reference immediately instead of deferring to a resync.
 */
static bool dsa_nss_is_bridge_upper(struct net_device *dev)
{
	return is_vlan_dev(dev) &&
	       netif_is_bridge_master(vlan_dev_real_dev(dev));
}

static int dsa_nss_netdev_event(struct notifier_block *nb, unsigned long event,
				void *ptr)
{
	struct net_device *dev = netdev_notifier_info_to_dev(ptr);
	bool upper;
	bool bridge_port = netif_is_bridge_port(dev);

	/* After unlink, the Wi-Fi port no longer has a bridge master. The
	 * event still names the old bridge and must retire its accelerated pair.
	 */
	if (event == NETDEV_CHANGEUPPER) {
		struct netdev_notifier_changeupper_info *info = ptr;

		bridge_port |= netif_is_bridge_master(info->upper_dev);
	}

	if (!dsa_nss_port_of(dev, &upper) &&
	    !dsa_nss_is_bridge_upper(dev) && !netif_is_bridge_master(dev) &&
	    !bridge_port && !netdev_uses_dsa(dev))
		return NOTIFY_DONE;

	switch (event) {
	case NETDEV_UNREGISTER:
		/*
		 * The port is going away now; release its nodes here, with
		 * rtnl held, rather than from the work item, so the netdev
		 * is not kept alive by our reference.
		 */
		dsa_nss_schedule();
		mutex_lock(&dsa_nss_lock);
		dsa_nss_defunct_pending();
		dsa_nss_destroy_nodes(dev, "device unregistered");
		mutex_unlock(&dsa_nss_lock);
		break;
	case NETDEV_REGISTER:
	case NETDEV_UP:
	case NETDEV_DOWN:
	case NETDEV_CHANGE:
	case NETDEV_CHANGEUPPER:
	case NETDEV_CHANGEADDR:
	case NETDEV_CHANGEINFODATA:
	case NETDEV_CHANGEMTU:
		dsa_nss_schedule();
		if (bridge_port)
			dsa_nss_defunct_pending();
		break;
	default:
		break;
	}
	return NOTIFY_DONE;
}

static struct notifier_block dsa_nss_netdev_nb = {
	.notifier_call = dsa_nss_netdev_event,
};

/*
 * ===== switchdev events =====
 *
 * A bridge VLAN added to or removed from a port, and vlan_filtering
 * toggled on a bridge, reach the switch driver through switchdev and raise
 * no netdev event; both change the nodes a VLAN-aware bridge wants.
 */
static int dsa_nss_switchdev_event(struct notifier_block *nb,
				   unsigned long event, void *ptr)
{
	struct net_device *dev = switchdev_notifier_info_to_dev(ptr);
	bool upper;

	switch (event) {
	case SWITCHDEV_PORT_OBJ_ADD:
	case SWITCHDEV_PORT_OBJ_DEL: {
		const struct switchdev_notifier_port_obj_info *info = ptr;

		if (info->obj->id != SWITCHDEV_OBJ_ID_PORT_VLAN)
			return NOTIFY_DONE;
		break;
	}
	case SWITCHDEV_PORT_ATTR_SET: {
		const struct switchdev_notifier_port_attr_info *info = ptr;

		if (info->attr->id != SWITCHDEV_ATTR_ID_BRIDGE_VLAN_FILTERING &&
		    info->attr->id != SWITCHDEV_ATTR_ID_BRIDGE_VLAN_PROTOCOL &&
		    info->attr->id != SWITCHDEV_ATTR_ID_BRIDGE_MST &&
		    info->attr->id != SWITCHDEV_ATTR_ID_VLAN_MSTI &&
		    info->attr->id != SWITCHDEV_ATTR_ID_PORT_MST_STATE &&
		    info->attr->id != SWITCHDEV_ATTR_ID_PORT_STP_STATE &&
		    info->attr->id != SWITCHDEV_ATTR_ID_PORT_PRE_BRIDGE_FLAGS &&
		    info->attr->id != SWITCHDEV_ATTR_ID_PORT_BRIDGE_FLAGS)
			return NOTIFY_DONE;
		break;
	}
	default:
		return NOTIFY_DONE;
	}

	/* Wi-Fi bridge ports also carry L2 rules. Block new lookups before
	 * retiring existing rules, without waiting for the coalesced resync.
	 */
	if (dsa_nss_port_of(dev, &upper) || netif_is_bridge_master(dev) ||
	    netif_is_bridge_port(dev)) {
		dsa_nss_schedule();
		dsa_nss_defunct_pending();
	}
	return NOTIFY_DONE;
}

static struct notifier_block dsa_nss_switchdev_nb = {
	.notifier_call = dsa_nss_switchdev_event,
};

/*
 * ===== debugfs =====
 */

static int dsa_nss_status_show(struct seq_file *m, void *v)
{
	int i, nodes = 0;

	mutex_lock(&dsa_nss_lock);
	for (i = 0; i < DSA_NSS_MAX_NODES; i++) {
		struct dsa_nss_node *n = &dsa_nss_nodes[i];

		if (n->if_num < 0)
			continue;
		seq_printf(m, "%-16s if_num=%d svid=%u vid=%u parent=%d phys_if=%d mtu=%u mac=%pM\n",
			   netdev_name(n->ndev), n->if_num, n->svid, n->vid,
			   n->parent_if_num, n->phys_if, n->mtu, n->mac);
		nodes++;
	}
	for (i = 0; i < NSS_MAX_DYNAMIC_INTERFACES; i++)
		if (dsa_nss_unconfirmed[i])
			seq_printf(m, "unconfirmed_release_if=%d\n", NSS_DYNAMIC_IF_START + i);
	mutex_unlock(&dsa_nss_lock);
	seq_printf(m, "mode=port-id tpid=%#x nodes=%d resyncs=%d creates=%d destroys=%d alloc_failures=%d retries_pending=%u\n",
		   port_id_tpid, nodes,
		   atomic_read(&dsa_nss_resyncs),
		   atomic_read(&dsa_nss_creates), atomic_read(&dsa_nss_destroys),
		   atomic_read(&dsa_nss_alloc_failures), READ_ONCE(dsa_nss_retries));
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(dsa_nss_status);

static ssize_t dsa_nss_resync_write(struct file *fp, const char __user *ubuf,
				    size_t sz, loff_t *ppos)
{
	dsa_nss_schedule();
	return sz;
}

static const struct file_operations dsa_nss_resync_fops = {
	.owner = THIS_MODULE,
	.write = dsa_nss_resync_write,
	.llseek = noop_llseek,
};

/*
 * ===== module =====
 */

static int __init qca_nss_qinq_init(void)
{
	int i, ret;

	if (port_id_tpid != ETH_P_8021AD) {
		pr_err("qca-nss-qinq: port_id_tpid must be %#x\n", ETH_P_8021AD);
		return -EINVAL;
	}

	for (i = 0; i < DSA_NSS_MAX_NODES; i++) {
		dsa_nss_nodes[i].if_num = -1;
		dsa_nss_nodes[i].parent_if_num = -1;
	}
	INIT_DELAYED_WORK(&dsa_nss_work, dsa_nss_work_fn);

	ret = register_netdevice_notifier(&dsa_nss_netdev_nb);
	if (ret) {
		WRITE_ONCE(dsa_nss_stopping, true);
		cancel_delayed_work_sync(&dsa_nss_work);
		return ret;
	}
	ret = register_switchdev_blocking_notifier(&dsa_nss_switchdev_nb);
	if (ret) {
		WRITE_ONCE(dsa_nss_stopping, true);
		atomic_set(&dsa_nss_changed, 1);
		unregister_netdevice_notifier(&dsa_nss_netdev_nb);
		cancel_delayed_work_sync(&dsa_nss_work);
		return ret;
	}

	dsa_nss_dentry = debugfs_create_dir("qca-nss-qinq", NULL);
	debugfs_create_file("status", 0444, dsa_nss_dentry, NULL,
			    &dsa_nss_status_fops);
	debugfs_create_file("resync", 0200, dsa_nss_dentry, NULL,
			    &dsa_nss_resync_fops);

	pr_info("qca-nss-qinq: firmware vlan nodes for QinQ port-ID DSA ports\n");
	dsa_nss_schedule();
	return 0;
}

static void __exit qca_nss_qinq_exit(void)
{
	WRITE_ONCE(dsa_nss_stopping, true);
	/* Unregister replays netdev teardown with scheduling disabled. */
	atomic_set(&dsa_nss_changed, 1);
	unregister_switchdev_blocking_notifier(&dsa_nss_switchdev_nb);
	unregister_netdevice_notifier(&dsa_nss_netdev_nb);
	debugfs_remove_recursive(dsa_nss_dentry);
	cancel_delayed_work_sync(&dsa_nss_work);

	mutex_lock(&dsa_nss_lock);
	dsa_nss_defunct();
	dsa_nss_destroy_nodes(NULL, "module unload");
	mutex_unlock(&dsa_nss_lock);
}

module_init(qca_nss_qinq_init);
module_exit(qca_nss_qinq_exit);

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("NSS firmware VLAN interfaces for tag_8021q DSA user ports");
