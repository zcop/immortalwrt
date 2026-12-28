#!/usr/bin/env python3
"""Exercise actual transport functions against a fake MDIO/DSA environment.

This validates software state and register intent, not silicon or NSS firmware.
"""
from pathlib import Path
import re
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
DRIVER = ROOT / 'target/linux/generic/files/drivers/net/dsa'
header = (DRIVER / 'yt921x_enhanced.h').read_text().splitlines(True)
defines = []
continued = False
for line in header:
    if line.startswith('#define ') or continued:
        defines.append(line)
        continued = line.rstrip().endswith('\\')
common = (DRIVER / 'yt921x_l2.c').read_text()
join = re.search(r'^int\s+yt921x_dsa_port_bridge_join\(.*?^\}', common, re.M | re.S)
assert join
core = (DRIVER / 'yt921x_core.c').read_text()
internal = (DRIVER / 'yt921x_internal.h').read_text()
functions = [internal[internal.index('struct yt921x_reg_backup {'):internal.index('int yt921x_save_regs(')],
             core[core.index('int yt921x_save_regs('):core.index('int\nyt921x_reg_wait(')]]
for name in ['yt921x_vlan_fid_for_vid', 'yt921x_vlan_aware_set',
             'yt921x_port_set_pvid', 'yt921x_vlan_add', 'yt921x_vlan_del',
             'yt921x_pvid_clear', 'yt921x_pvid_set', 'yt921x_standard_vlan_update',
             'yt921x_direct_vlan_join_check', 'yt921x_isolate',
             'yt921x_dsa_port_bridge_leave']:
    match = re.search(r'^(?:static )?(?:int|u16|void)\s+' + name + r'\(.*?^\}', common, re.M | re.S)
    assert match, name
    functions.append(match.group(0))
bridge_code = common[common.index("struct yt921x_bridge_backup {"):common.index("int yt921x_dsa_port_mrouter(")]
for name in ['yt921x_lag_sync', 'yt921x_lag_update', 'yt921x_dsa_port_lag_change',
             'yt921x_dsa_port_lag_leave', 'yt921x_l2_fdb_aging_port_en_set', 'yt921x_port_isolation_set',
             'yt921x_bridge_block_mask', 'yt921x_userport_bridge',
             'yt921x_bridge', 'yt921x_bridge_join']:
    match = re.search(r'^(?:static )?(?:int|u32)\s+' + name + r'\(.*?^\}', common, re.M | re.S)
    assert match, name
    functions.append(match.group(0))
debugfs = (DRIVER / 'yt921x_debugfs.c').read_text()
fid_mode = re.search(r'^static int yt921x_proc_apply_vlan_fid_mode\(.*?^\}', debugfs, re.M | re.S)
assert fid_mode
transport = (DRIVER / 'yt921x_8021q.c').read_text().replace('#include "yt921x_internal.h"', '').replace('#include <linux/dsa/yt921x_qinq.h>', '')
namespace = (ROOT / 'target/linux/generic/files/include/linux/dsa/yt921x_qinq.h').read_text()
namespace = re.search(r'static inline bool.*?^}', namespace, re.M | re.S).group(0)
acl = (DRIVER / 'yt921x_qinq_acl.c').read_text().replace('#include "yt921x_internal.h"', '')
mc = (DRIVER / 'yt921x_qinq_mcast.c').read_text()
mc_code = '\n'.join((
    re.search(r'enum yt921x_acl_type \{.*?^};', ''.join(header), re.M | re.S).group(0),
    mc[mc.index('#define YT921X_MC_BLOCK'):mc.index('static bool qinq_multicast;')],
    mc[mc.index('struct yt921x_mc_rule {'):mc.index('static bool yt921x_mc_target(')],
    mc[mc.index('static void yt921x_mc_prune('):mc.index('void yt921x_qinq_mc_start(')],
))
preamble = r'''
#include <arpa/inet.h>
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#define kvcalloc(n,s,g) calloc(n,s)
#define kvfree(p) free(p)
#define yt921x_fdb_check_fid_change(p) 0
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#define BIT(x) (1U << (x))
#define BIT_ULL(x) (1ULL << (x))
#define GENMASK(h,l) ((~0U << (l)) & (~0U >> (31-(h))))
#define GENMASK_ULL(h,l) ((~0ULL << (l)) & (~0ULL >> (63-(h))))
#define FIELD_PREP(mask,x) (((uint64_t)(x) << __builtin_ctzll(mask)) & (mask))
#define FIELD_GET(mask,x) (((x) & (mask)) >> __builtin_ctzll(mask))
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define container_of_const(p,t,m) ((t *)((char *)(p)-offsetof(t,m)))
#define dev_err(...) ((void)0)
#define dev_err_ratelimited(...) ((void)0)
#define dsa_port_is_vlan_filtering(dp) ((dp)->user->vlan_filtering)
#define NL_SET_ERR_MSG_MOD(...) ((void)0)
#define VLAN_VID_MASK 4095
#define BRIDGE_VLAN_INFO_PVID 2
#define BRIDGE_VLAN_INFO_UNTAGGED 4
struct net_device { int id; unsigned int brflags; bool bridge_port, lag_port, vlan_filtering; };
struct netlink_ext_ack { int unused; };
struct bridge { struct net_device *dev; unsigned int num; };
struct dsa_bridge { struct net_device *dev; unsigned int num; };
struct dsa_switch;
struct device;
struct dsa_lag { unsigned int id; };
struct dsa_port { int index; struct dsa_switch *ds; struct dsa_lag *lag; bool lag_tx_enabled; struct net_device *user; struct bridge *bridge; struct dsa_port *cpu_dp; };
struct dsa_switch { struct device *dev; struct dsa_port ports[11]; int num_ports; unsigned int max_num_bridges, num_lag_ids; bool qinq_ipv4_mc_enabled; };
struct switchdev_obj_port_vlan {
 struct { struct net_device *orig_dev; } obj;
 u16 vid, flags;
};
struct yt921x_port { bool mrouter, isolated, hairpin, ucast_flood, mcast_flood, bcast_flood; };
struct switchdev_brport_flags { unsigned long mask,val; };
struct yt921x_priv {
 struct dsa_switch ds;
 struct yt921x_qinq_mc *qinq_mc;
 int reg_lock, primary_cpu_port, secondary_cpu_port;
 u16 cpu_ports_mask, dt_secondary_conduit_user_mask;
 bool dt_secondary_conduit_user_mask_valid, qinq, tag_8021q;
 bool bridge_vlan_fault[11], bridge_vlan_filtering[11];
 u16 tag_8021q_pvid[11], bridge_pvid[11];
 u16 bridge_vlan_members[4096], bridge_vlan_untagged[4096];
 u16 direct_vlan_members[4096], direct_vlan_count[11];
 u8 vlan_fid_mode;
 u16 vlan_svl_fid;
 u16 flood_unk_ucast_base_mask, flood_mcast_base_mask, flood_bcast_base_mask, flood_storm_mask;
 struct yt921x_port ports[11];
};
#define YT921X_VLAN_FID_MODE_SVL 1
typedef u32 __be32;
typedef int spinlock_t;
struct notifier_block { int unused; };
struct delayed_work { int unused; };
#define lockdep_assert_held(p) ((void)0)
#define spin_lock_bh(p) assert(!(*(p))++)
#define spin_unlock_bh(p) assert((*(p))-- == 1)
static int mc_requeues;
#define mod_delayed_work(wq,work,delay) ((void)mc_requeues++)
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x,v) ((x) = (v))
#define ETH_P_IP 0x0800
#define U32_MAX UINT32_MAX
static __be32 withdrawn;
#define br_qinq_mc_notify(event,group) (withdrawn = (group))
#define dsa_to_port(ds,p) (&(ds)->ports[p])
#define dsa_is_user_port(ds,p) ((p) >= 0 && (p) < 4)
#define dsa_is_cpu_port(ds,p) ((p) == 4 || (p) == 8)
#define BR_ISOLATED 1
#define BR_HAIRPIN_MODE 2
#define BR_LEARNING 4
#define BR_FLOOD 8
#define BR_MCAST_FLOOD 16
#define BR_BCAST_FLOOD 32
#define for_each_set_bit(i,p,n) for((i)=0;(i)<(n);(i)++) if (*(p)&BIT(i))
#define yt921x_user_ports_mask(ds) 15
#define hweight32 __builtin_popcount
#define dsa_lag_foreach_port(dp,tree,group) \
 dsa_switch_for_each_user_port(dp,ds) if((dp)->lag && (dp)->lag->id==(group)->id)
#define dsa_port_to_bridge_port(dp) ((dp)->user)
#define br_port_flag_is_set(dev,flag) ((dev) && ((dev)->brflags & (flag)))
#define netif_is_bridge_port(dev) ((dev) && (dev)->bridge_port)
#define netif_is_lag_port(dev) ((dev) && (dev)->lag_port)
#define br_vlan_enabled(dev) ((dev) && (dev)->vlan_filtering)
#define dsa_port_bridge_dev_get(dp) ((dp)->bridge ? (dp)->bridge->dev : NULL)
#define dsa_switch_for_each_user_port(dp,s) \
 for ((dp)=&(s)->ports[0]; (dp)<&(s)->ports[4]; (dp)++)
#define mutex_lock(x) ((void)0)
#define mutex_unlock(x) ((void)0)
static uint32_t registers[0x400000/4];
static u32 read_regs[1<<16];
static int writes, fail_write, flushes, fail_flush, reads, fail_read;
static int yt921x_reg_write(struct yt921x_priv *p, u32 reg, u32 val) {
 assert(reg % 4 == 0 && reg < sizeof(registers));
 if (++writes == fail_write) return -EIO;
 registers[reg/4] = val;
 return 0;
}
static int yt921x_reg_read(struct yt921x_priv *p, u32 reg, u32 *val) {
 assert(reg % 4 == 0 && reg < sizeof(registers));
 if (++reads == fail_read) return -EIO;
 read_regs[(reads-1) % ARRAY_SIZE(read_regs)] = reg;
 *val=registers[reg/4]; return 0;
}
static int yt921x_reg_update_bits(struct yt921x_priv *p,u32 r,u32 m,u32 v) {
 u32 old; int e=yt921x_reg_read(p,r,&old); if(e)return e;
 return yt921x_reg_write(p,r,(old & ~m)|(v & m));
}
static int yt921x_reg_set_bits(struct yt921x_priv *p,u32 r,u32 m) {
 return yt921x_reg_update_bits(p,r,m,m);
}
static int yt921x_reg_clear_bits(struct yt921x_priv *p,u32 r,u32 m) {
 return yt921x_reg_update_bits(p,r,m,0);
}
static int yt921x_reg_toggle_bits(struct yt921x_priv *p,u32 r,u32 m,bool v) {
 return yt921x_reg_update_bits(p,r,m,v ? m : 0);
}
static int yt921x_reg64_read(struct yt921x_priv *p,u32 r,u64 *v) {
 u32 lo,hi; int e=yt921x_reg_read(p,r,&lo); if(e)return e;
 e=yt921x_reg_read(p,r+4,&hi); if(e)return e;
 *v=lo|((u64)hi<<32); return 0;
}
static int yt921x_reg64_write(struct yt921x_priv *p,u32 r,u64 v) {
 int e=yt921x_reg_write(p,r,v); return e ? e : yt921x_reg_write(p,r+4,v>>32);
}
static int yt921x_reg64_update_bits(struct yt921x_priv *p,u32 r,u64 m,u64 v) {
 u64 old; int e=yt921x_reg64_read(p,r,&old); if(e)return e;
 return yt921x_reg64_write(p,r,(old & ~m)|(v & m));
}
static u16 dsa_tag_8021q_standalone_vid(struct dsa_port *p) {return 3072+p->index;}
static u16 dsa_tag_8021q_bridge_vid(unsigned int n) {return 3072|((n&3)<<4)|((n&4)<<7);}
static int yt921x_reg96_write(struct yt921x_priv *p,u32 r,const u32 *v) {
 for(int i=0;i<3;i++) {int e=yt921x_reg_write(p,r+4*i,v[i]);if(e)return e;}return 0;
}
static u32 yt921x_non_cpu_port_mask(struct yt921x_priv *p) { return 0x7ff & ~p->cpu_ports_mask; }
static bool yt921x_is_secondary_cpu_port(struct yt921x_priv *p,int port) { return port==p->secondary_cpu_port; }
static int last_flush_static;
static int yt921x_fdb_flush_port(struct yt921x_priv *p,int port,bool all) {
 last_flush_static=all;
 if (++flushes == fail_flush) return -EIO;
 return 0;
}
int yt921x_8021q_filtering(struct yt921x_priv *priv, int port, bool enable, struct netlink_ext_ack *extack);
int yt921x_8021q_standalone(struct yt921x_priv *priv, int port);
void yt921x_8021q_fault(struct yt921x_priv *priv, int port);
int yt921x_refresh_flood_masks_locked(struct yt921x_priv *priv);
static int yt921x_sync_mrouter_masks_locked(struct yt921x_priv *priv);
static int yt921x_bridge_leave(struct yt921x_priv *priv,int port);
static void dsa_tag_8021q_bridge_leave(struct dsa_switch *ds,int port,struct dsa_bridge bridge);
'''
join_stubs = r'''
#define dsa_port_offloads_bridge_dev(dp,bdev) ((dp)->bridge && (dp)->bridge->dev==(bdev))
static int bridge_join_calls, bridge_leave_calls;
static int dsa_tag_8021q_bridge_join(struct dsa_switch *ds,int port,struct dsa_bridge bridge,bool *tx,struct netlink_ext_ack *extack) {
 bridge_join_calls++;
 return yt921x_tag_8021q_vlan_add(ds,port,dsa_tag_8021q_bridge_vid(bridge.num),BRIDGE_VLAN_INFO_PVID|BRIDGE_VLAN_INFO_UNTAGGED);
}
static void dsa_tag_8021q_bridge_leave(struct dsa_switch *ds,int port,struct dsa_bridge bridge) {bridge_leave_calls++;}
static u32 yt921x_dsa_bridge_ports(struct dsa_switch *ds,const struct net_device *bdev) {return BIT(0)|BIT(1);}
static int yt921x_bridge_leave(struct yt921x_priv *priv,int port) {return 0;}
'''
join_stubs += core[core.index('int yt921x_apply_flood_filters_locked('):core.index('/* Some registers, like VLANn_CTRL')]
join_stubs += common[common.index('static int yt921x_sync_mrouter_masks_locked('):common.index('struct yt921x_bridge_backup {')]
join_stubs += core[core.index('static int yt921x_mcast_dynamic_routerport_allow_mask_get_locked('):core.index('static int yt921x_dot1x_mac_based_get_locked(')]
join_stubs += bridge_code
tests = r'''
static struct yt921x_priv priv;
static struct net_device brdev[2];
static struct net_device userdev[11];
static struct bridge bridges[2] = {{&brdev[0], 2}, {&brdev[1], 3}};
static struct switchdev_obj_port_vlan v = {{&brdev[0]}, 10, BRIDGE_VLAN_INFO_PVID|BRIDGE_VLAN_INFO_UNTAGGED};
static void reset(void) {
 memset(&priv,0,sizeof(priv)); memset(registers,0,sizeof(registers)); writes=0; fail_write=-1;
 flushes=0; fail_flush=-1; reads=0; fail_read=-1; memset(userdev,0,sizeof(userdev));
 memset(brdev,0,sizeof(brdev));bridge_join_calls=0;bridge_leave_calls=0;
 bridges[0].num=2; bridges[1].num=3;
 priv.cpu_ports_mask=BIT(4)|BIT(8); priv.primary_cpu_port=8; priv.secondary_cpu_port=4;
 priv.dt_secondary_conduit_user_mask=BIT(3); priv.dt_secondary_conduit_user_mask_valid=true;
 for (int i=0;i<11;i++) {priv.ds.ports[i].index=i;priv.ds.ports[i].ds=&priv.ds;priv.ds.ports[i].user=&userdev[i];priv.ds.ports[i].cpu_dp=&priv.ds.ports[i==3?4:8];}
 priv.ds.num_ports=11;priv.ds.max_num_bridges=7;
 priv.ds.ports[0].bridge=&bridges[0];priv.ds.ports[1].bridge=&bridges[0];priv.ds.ports[3].bridge=&bridges[1];
 userdev[0].bridge_port=1;userdev[1].bridge_port=1;userdev[3].bridge_port=1;
 v.vid=10;v.obj.orig_dev=&brdev[0];
}
static void standalone(int port) {
 priv.ds.ports[port].bridge=NULL;userdev[port].bridge_port=0;
}
static int direct_vlan(int port,int vid,bool add) {
 struct switchdev_obj_port_vlan d;
 memset(&d,0,sizeof(d));d.vid=vid;
 return yt921x_8021q_bridge_vlan(&priv,port,&d,add,NULL);
}
static u64 vlan(int vid) {u64 value;yt921x_reg64_read(&priv,YT921X_VLANn_CTRL(vid),&value);return value;}
static u16 pvid(int port) {return FIELD_GET(YT921X_PORT_VLAN_CTRL_CVID_M,registers[YT921X_PORTn_VLAN_CTRL(port)/4]);}
static int tag(int port,int vid) {return yt921x_tag_8021q_vlan_add(&priv.ds,port,vid,BRIDGE_VLAN_INFO_UNTAGGED|BRIDGE_VLAN_INFO_PVID);}
static u64 root_expect(u64 members,u64 untag,u16 fid,bool svl) {
 return FIELD_PREP(YT921X_VLAN_CTRL_PORTS_M,members)|
        FIELD_PREP(YT921X_VLAN_CTRL_UNTAG_PORTS_M,untag)|
        FIELD_PREP(YT921X_VLAN_CTRL_FID_M,fid)|(svl?YT921X_VLAN_CTRL_SVL_EN:0);
}
static u32 root_members(u16 vid) {return FIELD_GET(YT921X_VLAN_CTRL_PORTS_M,vlan(vid));}
static u32 root_untag(u16 vid) {return FIELD_GET(YT921X_VLAN_CTRL_UNTAG_PORTS_M,vlan(vid));}
static u32 root_fid(u16 vid) {return FIELD_GET(YT921X_VLAN_CTRL_FID_M,vlan(vid));}
static void assert_users_closed(void) {
 const u32 gate=YT921X_PORT_VLAN_CTRL1_CVLAN_DROP_TAGGED|YT921X_PORT_VLAN_CTRL1_CVLAN_DROP_UNTAGGED;
 for (int p=0;p<4;p++) {
  assert(priv.bridge_vlan_fault[p]);
  assert((registers[YT921X_PORTn_VLAN_CTRL1(p)/4]&gate)==gate);
  assert(!(registers[YT921X_PORTn_CTRL(p)/4]&(YT921X_PORT_RX_MAC_EN|YT921X_PORT_TX_MAC_EN)));
 }
}
static void svid_setup(void) {
 reset();priv.qinq=true;
 assert(!tag(0,3072));assert(!tag(1,3073));assert(!tag(2,3074));assert(!tag(3,3075));
 registers[YT921X_PORTn_VLAN_CTRL1(0)/4]=YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_TAGGED;
 registers[YT921X_PORTn_VLAN_CTRL1(1)/4]=YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_UNTAGGED;
 registers[YT921X_PORTn_VLAN_CTRL1(2)/4]=YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_TAGGED|YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_UNTAGGED;
}
static void test_standard_vlan(void) {
 for(int add=0;add<=1;add++) {
  for(int fail=0;fail<=4;fail++) {
   reset();
   userdev[0].vlan_filtering=true;
   priv.bridge_pvid[0]=add ? 20 : 10;
   u64 old=YT921X_VLAN_CTRL_PORTn(1) | (add ? 0 : YT921X_VLAN_CTRL_PORTn(0));
   assert(!yt921x_reg64_write(&priv,YT921X_VLANn_CTRL(10),old));
   assert(!yt921x_port_set_pvid(&priv,0,priv.bridge_pvid[0]));
   u32 pvid=registers[YT921X_PORTn_VLAN_CTRL(0)/4];
   u32 gate=add ? YT921X_PORT_VLAN_CTRL1_CVLAN_DROP_UNTAGGED : 0;
   registers[YT921X_PORTn_VLAN_CTRL1(0)/4]=gate;
   writes=0;fail_write=fail;
   int res=yt921x_standard_vlan_update(&priv,0,&v,add);
   if(fail) {
    assert(res==-EIO && vlan(10)==old && !priv.bridge_vlan_fault[0]);
    assert(registers[YT921X_PORTn_VLAN_CTRL(0)/4]==pvid);
    assert(registers[YT921X_PORTn_VLAN_CTRL1(0)/4]==gate);
    assert(priv.bridge_pvid[0]==(add ? 20 : 10));
    res=yt921x_standard_vlan_update(&priv,0,&v,add);
   }
   assert(!res && priv.bridge_pvid[0]==(add ? 10 : 0));
   assert(root_members(10)==(add ? 3 : 2));
  }
 }
 reset();userdev[0].vlan_filtering=true;
 fail_write=4;fail_read=9;
 assert(yt921x_standard_vlan_update(&priv,0,&v,true)==-EIO);
 assert(priv.bridge_vlan_fault[0]);
 assert(yt921x_standard_vlan_update(&priv,0,&v,true)==-EIO);
 puts("PASS standard VLAN membership, PVID rollback, retry and quarantine");
}
static void test_bridge_rollback(void) {
 struct switchdev_brport_flags flags = {BR_ISOLATED|BR_HAIRPIN_MODE|BR_LEARNING|BR_FLOOD,
                                         BR_ISOLATED|BR_HAIRPIN_MODE|BR_LEARNING|BR_FLOOD};
 struct dsa_bridge bridge = {&brdev[0],2};
 bool tx=false;
 for(int join=0;join<=1;join++) {
  for(int fail=1;fail<=(join ? 7 : 8);fail++) {
   reset();userdev[0].brflags=BR_ISOLATED|BR_HAIRPIN_MODE;
   registers[YT921X_PORTn_LEARN(0)/4]=YT921X_PORT_LEARN_DIS;
   registers[YT921X_PORTn_ISOLATION(1)/4]=0x1234;
   priv.flood_bcast_base_mask=0x123;
   fail_write=fail;
   int res=join ? yt921x_dsa_port_bridge_join(&priv.ds,0,bridge,&tx,NULL) :
                  yt921x_dsa_port_bridge_flags(&priv.ds,0,flags,NULL);
   assert(res==-EIO && !priv.bridge_vlan_fault[0]);
   assert(!priv.ports[0].isolated && !priv.ports[0].hairpin && !priv.ports[0].ucast_flood);
   assert(registers[YT921X_PORTn_LEARN(0)/4]==YT921X_PORT_LEARN_DIS);
   assert(!registers[YT921X_L2_FDB_AGING_PORT_EN/4]);
   assert(!registers[YT921X_PORTn_ISOLATION(0)/4]);
   assert(registers[YT921X_PORTn_ISOLATION(1)/4]==0x1234);
   assert(priv.flood_bcast_base_mask==0x123 && !registers[YT921X_FILTER_UNK_UCAST/4]);
   assert(!registers[YT921X_FILTER_UNK_MCAST/4] && !registers[YT921X_FILTER_MCAST/4]);
   assert(!yt921x_dsa_port_bridge_flags(&priv.ds,0,flags,NULL));
   assert(priv.ports[0].isolated && priv.ports[0].hairpin && priv.ports[0].ucast_flood);
  }
 }
 puts("PASS bridge join, learning, isolation and flood rollback");
}
static void test_lag(void) {
 struct dsa_lag lag={1},other={2};
 struct dsa_switch *ds=&priv.ds;
 u32 *group=&registers[YT921X_LAG_GROUPn(0)/4];
 u32 *members=&registers[YT921X_LAG_MEMBERnm(0,0)/4];
 reset();
 ds->num_lag_ids=2;
 ds->ports[0].lag=ds->ports[2].lag=&lag;
 ds->ports[1].lag=&other;
 ds->ports[1].lag_tx_enabled=true;
 assert(!yt921x_dsa_port_lag_change(ds,0) && !*group);
 ds->ports[2].lag_tx_enabled=true;
 assert(!yt921x_dsa_port_lag_change(ds,2));
 assert(*group==(YT921X_LAG_GROUP_PORTS(4)|1) && members[0]==2);
 ds->ports[0].lag_tx_enabled=true;
 for(int i=1;i<=3;i++) {
  writes=0;fail_write=i;
  assert(yt921x_dsa_port_lag_change(ds,0)==-EIO);
  assert(*group==(YT921X_LAG_GROUP_PORTS(4)|1) && members[0]==2 && !members[1]);
 }
 assert(!yt921x_dsa_port_lag_change(ds,0));
 assert(*group==(YT921X_LAG_GROUP_PORTS(5)|2) && !members[0] && members[1]==2);
 ds->ports[0].lag_tx_enabled=false;
 assert(!yt921x_dsa_port_lag_change(ds,0));
 assert(*group==(YT921X_LAG_GROUP_PORTS(4)|1) && members[0]==2);
 ds->ports[2].lag=NULL;
 assert(!yt921x_dsa_port_lag_leave(ds,2,lag) && !*group);
 puts("PASS LAG eligibility, recovery, last member and write rollback");
}

static void test_router_policy(void) {
 u32 *dynamic=&registers[YT921X_MCAST_DYNAMIC_ROUTER_PORT/4];
 u32 *unknown=&registers[YT921X_FILTER_UNK_MCAST/4];
 u32 policy;
 reset();priv.tag_8021q=true;
 *dynamic=YT921X_MCAST_DYNAMIC_ROUTER_PORT_ALLOW(priv.cpu_ports_mask|BIT(1))|BIT(0);
 u32 initial=*dynamic;
 assert(!yt921x_mcast_dynamic_routerport_allow_mask_get_locked(&priv,&policy) && policy==2);
 assert(!yt921x_mcast_dynamic_routerport_allow_mask_set_locked(&priv,policy));
 assert(*dynamic==initial);
 for(int i=0;i<4;i++)priv.ports[i].mcast_flood=true;
 priv.ports[0].mrouter=true;
 assert(!yt921x_sync_mrouter_masks_locked(&priv));
 assert(*unknown==BIT(10) && *dynamic==initial);
 priv.ports[0].mcast_flood=priv.ports[1].mcast_flood=false;
 assert(!yt921x_refresh_flood_masks_locked(&priv));
 assert(*unknown==(BIT(10)|BIT(1)));
 priv.ports[0].mrouter=false;
 assert(!yt921x_sync_mrouter_masks_locked(&priv));
 assert(*unknown==(BIT(10)|3) && *dynamic==initial);
 assert(!yt921x_refresh_flood_masks_locked(&priv) && *unknown==(BIT(10)|3));
 puts("PASS flood and router policies preserve user and CPU masks");
}
int main(void) {
 test_lag();
 test_router_policy();
 test_bridge_rollback();
 test_standard_vlan();
 {
  struct yt921x_qinq_mc backend = { .priv = &priv };
  struct yt921x_mc_rule rules[] = {
   { .group = htonl(0xef000001), .ifindex = 12, .cvid = 3088, .ports = BIT(0) | BIT(1) },
   { .group = htonl(0xef800001), .ifindex = 12, .cvid = 3088, .ports = BIT(2) },
  };
  reset();
  priv.qinq_mc = &backend;
  priv.ds.qinq_ipv4_mc_enabled = true;
  yt921x_mc_commit(&backend, rules);
  assert(priv.ds.qinq_ipv4_mc_enabled && !withdrawn);
  assert(registers[YT921X_ACLn_ENTRY(46)/4] == 0x777111);
  assert(!registers[YT921X_ACLn_ENTRY(47)/4]);
  assert(registers[YT921X_ACLn_KEYm(46,2)/4] == 0xef000001);
  assert(registers[YT921X_ACLn_KEYm(46,5)/4] == 0xef800001);
  memcpy(backend.ready, backend.rules, sizeof(backend.ready));
  yt921x_qinq_mc_stp(&priv, 1, false);
  assert(withdrawn == rules[0].group && !backend.ready[0].group);
  assert(backend.ready[1].group == rules[1].group);
  assert(registers[YT921X_ACLn_ENTRY(46)/4] == 0x777000);
  assert(backend.pruned[1][0].group == rules[0].group);
  assert(backend.pruned[1][0].ifindex == 12 && !backend.pruned[1][0].ports);
  yt921x_qinq_mc_stp(&priv, 1, false);
  assert(backend.pruned[1][0].group == rules[0].group);
  yt921x_qinq_mc_stp(&priv, 1, true);
  assert(mc_requeues == 1 && backend.recovering == BIT(1));
  assert(!backend.ready[1].group);
  fail_read = reads + 1;
  yt921x_mc_commit(&backend, rules);
  assert(!priv.ds.qinq_ipv4_mc_enabled && !backend.ready[1].group);
  assert(withdrawn == htonl(0xef800001) && !registers[YT921X_ACLn_ENTRY(46)/4]);
  puts("PASS: multicast ACL separates aliased groups, prunes a port and disables on readback error");
  reset();
  withdrawn = 0;
  memset(&backend, 0, sizeof(backend));
  backend.priv = &priv;
  priv.qinq_mc = &backend;
  priv.ds.qinq_ipv4_mc_enabled = true;
  rules[0] = (struct yt921x_mc_rule){
   .group = htonl(0xef000001), .ifindex = 12, .vid = 35, .cvid = 35, .ports = BIT(0) | BIT(1),
  };
  rules[1] = (struct yt921x_mc_rule){
   .group = rules[0].group, .ifindex = 13, .vid = 36, .cvid = 36, .ports = BIT(2),
  };
  yt921x_mc_commit(&backend, rules);
  assert(priv.ds.qinq_ipv4_mc_enabled && !withdrawn);
  yt921x_qinq_mc_stp(&priv, 1, false);
  assert(backend.pruned[1][0].vid == 35 && !backend.rules[0].group);
  assert(backend.rules[1].vid == 36);
  yt921x_qinq_mc_prune_vlan(&priv, 35);
  assert(backend.rules[1].vid == 36);
  yt921x_qinq_mc_prune_vlan(&priv, 36);
  assert(!backend.rules[1].group && !registers[YT921X_ACLn_ENTRY(46)/4]);
  puts("PASS: multicast VLAN withdrawal and STP recovery preserve VID identity");
 }
 reset();
 assert(!yt921x_8021q_port_enter(&priv,8)); assert(!yt921x_8021q_port_enter(&priv,4));
 assert(registers[YT921X_EXT_CPU_PORT/4]==0);assert(registers[YT921X_TPID_EGRn(0)/4]==0x8100);
 u32 a=registers[YT921X_PORTn_ISOLATION(8)/4],b=registers[YT921X_PORTn_ISOLATION(4)/4];
 assert((a & (BIT(4)|BIT(8)|BIT(3)))==(BIT(4)|BIT(8)|BIT(3))); assert(!(a & 7));
 assert((b & (BIT(4)|BIT(8)|7))==(BIT(4)|BIT(8)|7));assert(!(b & BIT(3)));
 puts("PASS: both CPU links retain opposite LAN/WAN isolation");
 reset();priv.qinq=true;
 assert(!yt921x_8021q_port_enter(&priv,8));
 assert(registers[YT921X_EXT_CPU_PORT/4]==(BIT(14)|8));
 assert(!yt921x_8021q_port_enter(&priv,4));
 assert(registers[YT921X_EXT_CPU_PORT/4]==(BIT(14)|8));
 assert(!(registers[YT921X_EXT_CPU_PORT/4]&BIT(15)));
 assert(registers[YT921X_PORTn_VLAN_CTRL1(8)/4]&YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_UNTAGGED);
 assert(registers[YT921X_PORTn_VLAN_CTRL1(4)/4]&YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_UNTAGGED);
 puts("PASS: QinQ keeps untagged CPU control mode across either conduit setup");
 reset();assert(!tag(0,3072));assert(!yt921x_tag_8021q_vlan_add(&priv.ds,8,3072,0));
 assert(pvid(0)==3072);assert(vlan(3072)&YT921X_VLAN_CTRL_UNTAG_PORTn(0));assert(!(vlan(3072)&YT921X_VLAN_CTRL_UNTAG_PORTn(8)));
 assert(!tag(0,3089));assert(!yt921x_tag_8021q_vlan_del(&priv.ds,0,3072));assert(pvid(0)==3089);
 puts("PASS: replacing standalone VID preserves bridge PVID and CPU tagging");
 assert(!yt921x_8021q_bridge_vlan(&priv,0,&v,true,NULL));assert(!(vlan(10)&YT921X_VLAN_CTRL_PORTn(0)));
 assert(!yt921x_8021q_filtering(&priv,0,true,NULL));assert(pvid(0)==10);
 assert(vlan(10)&YT921X_VLAN_CTRL_PORTn(0));assert(!(vlan(3089)&YT921X_VLAN_CTRL_PORTn(0)));
 assert(!yt921x_8021q_filtering(&priv,0,false,NULL));assert(pvid(0)==3089);
 assert(!(vlan(10)&YT921X_VLAN_CTRL_PORTn(0)));assert(vlan(3089)&YT921X_VLAN_CTRL_PORTn(0));
 puts("PASS: inactive bridge VLANs cache safely and filtering round-trip restores transport");
 int before=writes;v.vid=3072;assert(yt921x_8021q_bridge_vlan(&priv,0,&v,true,NULL)==-EBUSY);assert(writes==before);
 v.vid=10;v.obj.orig_dev=NULL;assert(yt921x_8021q_bridge_vlan(&priv,0,&v,true,NULL)==-EOPNOTSUPP);assert(writes==before);v.obj.orig_dev=&brdev[0];
 puts("PASS: reserved VIDs and direct VLAN uppers fail without hardware writes");
 assert(!yt921x_8021q_filtering(&priv,0,true,NULL));priv.bridge_vlan_filtering[3]=true;
 before=writes;assert(yt921x_8021q_bridge_vlan(&priv,3,&v,true,NULL)==-EBUSY);assert(writes==before);
 puts("PASS: a customer VID cannot cross independent bridge domains");
 /* Inject an error into each write of a successful VLAN add. */
 reset();priv.bridge_vlan_filtering[0]=true;assert(!yt921x_8021q_bridge_vlan(&priv,0,&v,true,NULL));int count=writes;
 for(int fail=1;fail<=count;fail++) {
  reset();priv.bridge_vlan_filtering[0]=true;registers[YT921X_PORTn_CTRL(0)/4]=YT921X_PORT_RX_MAC_EN|YT921X_PORT_TX_MAC_EN;fail_write=fail;
  assert(yt921x_8021q_bridge_vlan(&priv,0,&v,true,NULL)==-EIO);
  assert(priv.bridge_vlan_fault[0]);assert(priv.bridge_vlan_members[10]==0);
  assert(!(registers[YT921X_PORTn_CTRL(0)/4] & (YT921X_PORT_RX_MAC_EN|YT921X_PORT_TX_MAC_EN)));
  assert(yt921x_8021q_filtering(&priv,0,false,NULL)==-EIO);
 }
 printf("PASS: all %d VLAN-add write failure points latch a closed port\n",count);
 reset();priv.bridge_vlan_filtering[0]=true;assert(!yt921x_8021q_bridge_vlan(&priv,0,&v,true,NULL));writes=0;
 assert(!yt921x_8021q_bridge_vlan(&priv,0,&v,false,NULL));count=writes;
 for(int fail=1;fail<=count;fail++) {
  reset();priv.bridge_vlan_filtering[0]=true;assert(!yt921x_8021q_bridge_vlan(&priv,0,&v,true,NULL));
  registers[YT921X_PORTn_CTRL(0)/4]=YT921X_PORT_RX_MAC_EN|YT921X_PORT_TX_MAC_EN;writes=0;fail_write=fail;
  assert(yt921x_8021q_bridge_vlan(&priv,0,&v,false,NULL)==-EIO);assert(priv.bridge_vlan_fault[0]);
  assert(priv.bridge_vlan_members[10] & BIT(0));assert(priv.bridge_pvid[0]==10);
  assert(!(registers[YT921X_PORTn_CTRL(0)/4] & (YT921X_PORT_RX_MAC_EN|YT921X_PORT_TX_MAC_EN)));
 }
 printf("PASS: all %d VLAN-delete write failure points restore cached state and latch closed\n",count);
 reset();assert(!tag(0,3089));assert(!yt921x_8021q_bridge_vlan(&priv,0,&v,true,NULL));
 priv.bridge_vlan_members[10] |= BIT(3);priv.bridge_vlan_filtering[3]=true;int previous=writes;
 assert(yt921x_8021q_filtering(&priv,0,true,NULL)==-EBUSY);assert(writes==previous);assert(pvid(0)==3089);
 puts("PASS: enabling a cached conflicting VLAN fails before altering hardware");
 reset();priv.qinq=true;registers[YT921X_ACL_PERMIT_UNMATCH/4]=0x7ff;
 assert(!yt921x_qinq_acl_setup(&priv));int aclwrites=writes;
 assert((registers[YT921X_ACL_PERMIT_UNMATCH/4]&(BIT(4)|BIT(8)))==0);
 for(int i=0;i<4;i++) {
  u32 keyhi=registers[(YT921X_ACLn_KEYm(YT921X_QINQ_ACL_BLOCK,i)+4)/4];
  assert(FIELD_GET(YT921X_ACL_KEYb_SPORTS_M,keyhi)==BIT(i==3?4:8));
  assert(registers[YT921X_ACLn_ACT(8*YT921X_QINQ_ACL_BLOCK+i)/4]==0);
  assert(FIELD_GET(YT921X_ACL_ACTc_REDIR_DPORTS_M,registers[(YT921X_ACLn_ACT(8*YT921X_QINQ_ACL_BLOCK+i)+8)/4])==BIT(i));
 }
 assert(!yt921x_qinq_acl_teardown(&priv));assert(registers[YT921X_ACLn_ENTRY(YT921X_QINQ_ACL_BLOCK)/4]==0);
 assert((registers[YT921X_ACL_PERMIT_UNMATCH/4]&(BIT(4)|BIT(8)))==(BIT(4)|BIT(8)));
 for(int fail=2;fail<=aclwrites;fail++) {
  reset();priv.qinq=true;registers[YT921X_ACL_PERMIT_UNMATCH/4]=0x7ff;fail_write=fail;
  assert(yt921x_qinq_acl_setup(&priv)==-EIO);
  assert((registers[YT921X_ACL_PERMIT_UNMATCH/4]&(BIT(4)|BIT(8)))==0);
  assert(registers[YT921X_ACLn_ENTRY(YT921X_QINQ_ACL_BLOCK)/4]==0);
 }
 reset();priv.qinq=true;
 for(int i=0;i<4;i++) priv.ds.ports[i].cpu_dp=&priv.ds.ports[4];
 assert(!yt921x_qinq_acl_setup(&priv));
 assert(FIELD_GET(YT921X_ACL_KEYb_SPORTS_M,registers[(YT921X_ACLn_KEYm(YT921X_QINQ_ACL_BLOCK,0)+4)/4])==BIT(8));
 reset();priv.qinq=true;priv.dt_secondary_conduit_user_mask=BIT(2);
 assert(yt921x_qinq_acl_setup(&priv)==-EINVAL);assert(writes==0);
 printf("PASS: QinQ CPU/port mapping, teardown and %d commit failure points fail closed\n",aclwrites-1);

 /* QinQ high customer VIDs use the actual mapper and register/cache paths. */
 int customer_vids[]={3071,3076,3500,4094};
 for(unsigned int n=0;n<ARRAY_SIZE(customer_vids);n++) {
  reset();priv.qinq=true;assert(!tag(0,3072));v.vid=customer_vids[n];
  assert(!yt921x_8021q_bridge_vlan(&priv,0,&v,true,NULL));
  assert(priv.bridge_vlan_members[v.vid]&BIT(0));
  assert(!yt921x_8021q_filtering(&priv,0,true,NULL));assert(pvid(0)==v.vid);
  assert(vlan(v.vid)&YT921X_VLAN_CTRL_PORTn(0));
  assert(!yt921x_8021q_filtering(&priv,0,false,NULL));assert(pvid(0)==3072);
  assert(!(vlan(v.vid)&YT921X_VLAN_CTRL_PORTn(0)));
  assert(!yt921x_8021q_filtering(&priv,0,true,NULL));assert(pvid(0)==v.vid);
  assert(!yt921x_8021q_bridge_vlan(&priv,0,&v,false,NULL));
  assert(!priv.bridge_vlan_members[v.vid]);assert(!priv.bridge_pvid[0]);
 }
 int reserved[]={0,3072,3073,3074,3075,3088,3104,3120,3584,3600,3616,3632,4095,4096,65535};
 for(unsigned int n=0;n<ARRAY_SIZE(reserved);n++) {
  reset();priv.qinq=true;v.vid=reserved[n];int before=writes;
  assert(yt921x_8021q_bridge_vlan(&priv,0,&v,true,NULL)==-EBUSY);assert(writes==before);
 }
 reset();v.vid=3500;assert(yt921x_8021q_bridge_vlan(&priv,0,&v,true,NULL)==-EBUSY);assert(writes==0);
 puts("PASS: QinQ high VIDs round-trip filtering and cleanup; exact transport collisions and single-tag high VIDs reject without writes");

 /* Direct customer VLAN uppers on standalone QinQ user ports. */
 {
  reset();priv.qinq=true;standalone(0);
  assert(!tag(0,3072));assert(!yt921x_tag_8021q_vlan_add(&priv.ds,8,3072,0));
  int before=writes;
  assert(!direct_vlan(0,100,true));
  assert(writes>before);
  assert(priv.direct_vlan_members[100]==BIT(0));
  assert(priv.direct_vlan_count[0]==1);
  assert(vlan(100)&YT921X_VLAN_CTRL_PORTn(0));
  assert(vlan(100)&YT921X_VLAN_CTRL_PORTn(8));
  assert(!(vlan(100)&YT921X_VLAN_CTRL_UNTAG_PORTn(0)));
  assert(!(vlan(100)&YT921X_VLAN_CTRL_UNTAG_PORTn(8)));
  assert(pvid(0)==3072);assert(vlan(3072)&YT921X_VLAN_CTRL_UNTAG_PORTn(0));
  assert(vlan(3072)&YT921X_VLAN_CTRL_PORTn(8));
  assert(!priv.bridge_vlan_members[100]);assert(!priv.bridge_pvid[0]);
  puts("PASS: direct customer VLAN programs tagged user and CPU membership without changing standalone state");

  before=writes;
  assert(!direct_vlan(8,100,true));assert(!direct_vlan(4,100,true));
  assert(writes==before);assert(!direct_vlan(8,0,true));assert(writes==before);
  puts("PASS: CPU direct-VLAN callbacks are no-ops");

  before=writes;assert(!direct_vlan(0,100,true));assert(writes==before);
  assert(priv.direct_vlan_count[0]==1);
  puts("PASS: same-owner direct VLAN add is idempotent");

  assert(!direct_vlan(0,200,true));
  assert(priv.direct_vlan_count[0]==2);
  before=writes;assert(!direct_vlan(0,400,false));assert(writes==before);
  assert(!direct_vlan(1,100,false));assert(writes==before);
  assert(priv.direct_vlan_members[100]==BIT(0));assert(vlan(100)&YT921X_VLAN_CTRL_PORTn(0));
  assert(!direct_vlan(0,100,false));assert(priv.direct_vlan_count[0]==1);
  assert(!(vlan(100)&(YT921X_VLAN_CTRL_PORTn(0)|YT921X_VLAN_CTRL_PORTn(8))));
  assert(vlan(200)&YT921X_VLAN_CTRL_PORTn(0));assert(vlan(200)&YT921X_VLAN_CTRL_PORTn(8));
  assert(!direct_vlan(0,200,false));assert(!priv.direct_vlan_count[0]);
  assert(!priv.direct_vlan_members[200]);
  assert(pvid(0)==3072);assert(vlan(3072)&YT921X_VLAN_CTRL_UNTAG_PORTn(0));
  puts("PASS: multiple direct VIDs add/delete independently and delete is idempotent");

  standalone(1);standalone(3);
  assert(!direct_vlan(0,300,true));assert(!direct_vlan(3,400,true));
  assert(vlan(300)&YT921X_VLAN_CTRL_PORTn(0));assert(vlan(300)&YT921X_VLAN_CTRL_PORTn(8));
  assert(!(vlan(300)&YT921X_VLAN_CTRL_PORTn(4)));
  assert(vlan(400)&YT921X_VLAN_CTRL_PORTn(3));assert(vlan(400)&YT921X_VLAN_CTRL_PORTn(4));
  assert(!(vlan(400)&YT921X_VLAN_CTRL_PORTn(8)));
  before=writes;
  assert(direct_vlan(0,400,true)==-EBUSY);assert(direct_vlan(3,300,true)==-EBUSY);
  assert(writes==before);
  assert(priv.direct_vlan_count[0]==1);assert(priv.direct_vlan_count[3]==1);
  assert(!direct_vlan(0,300,false));assert(!direct_vlan(3,400,false));
  puts("PASS: direct VIDs stay exclusive across standalone ports and follow the actual conduit");

  reset();priv.qinq=true;
  before=writes;assert(direct_vlan(0,100,true)==-EBUSY);assert(writes==before);
  assert(!priv.direct_vlan_members[100]);assert(!priv.direct_vlan_count[0]);
  priv.ds.ports[0].bridge=NULL;userdev[0].bridge_port=1;
  before=writes;assert(direct_vlan(0,100,true)==-EBUSY);assert(writes==before);
  userdev[0].bridge_port=0;userdev[0].lag_port=1;
  before=writes;assert(direct_vlan(0,100,true)==-EBUSY);assert(writes==before);
  userdev[0].lag_port=0;priv.bridge_vlan_filtering[0]=true;
  before=writes;assert(direct_vlan(0,100,true)==-EBUSY);assert(writes==before);
  priv.bridge_vlan_filtering[0]=false;priv.ds.ports[0].cpu_dp=NULL;
  before=writes;assert(direct_vlan(0,100,true)==-EINVAL);assert(writes==before);
  priv.ds.ports[0].cpu_dp=&priv.ds.ports[0];
  before=writes;assert(direct_vlan(0,100,true)==-EINVAL);assert(writes==before);
  puts("PASS: direct uppers require an unfiltered standalone port with a real CPU conduit");

  reset();priv.qinq=true;standalone(0);assert(!tag(0,3072));
  flushes=0;fail_flush=1;
  assert(direct_vlan(0,100,true)==-EIO);
  assert(priv.bridge_vlan_fault[0]);
  assert(priv.direct_vlan_members[100]==BIT(0));assert(priv.direct_vlan_count[0]==1);
  assert(direct_vlan(0,100,false)==-EIO);
  standalone(1);before=writes;
  assert(direct_vlan(1,100,true)==-EBUSY);assert(writes==before);
  puts("PASS: a flush failure latches the port and retains the direct ownership reservation");

  reset();priv.qinq=true;standalone(0);assert(!tag(0,3072));
  assert(!direct_vlan(0,100,true));
  flushes=0;fail_flush=1;
  assert(direct_vlan(0,100,false)==-EIO);
  assert(priv.bridge_vlan_fault[0]);
  assert(priv.direct_vlan_members[100]==BIT(0));assert(priv.direct_vlan_count[0]==1);
  assert(direct_vlan(0,100,false)==-EIO);
  puts("PASS: a delete flush failure retains ownership and latches the port");

  reset();priv.qinq=true;standalone(0);assert(!direct_vlan(0,100,true));
  v.vid=100;v.obj.orig_dev=&brdev[0];v.flags=BRIDGE_VLAN_INFO_PVID|BRIDGE_VLAN_INFO_UNTAGGED;
  before=writes;assert(yt921x_8021q_bridge_vlan(&priv,3,&v,true,NULL)==-EBUSY);
  assert(writes==before);assert(!priv.bridge_vlan_members[100]);
  assert(priv.direct_vlan_members[100]==BIT(0));assert(vlan(100)&YT921X_VLAN_CTRL_PORTn(0));
  before=writes;assert(yt921x_8021q_bridge_vlan(&priv,8,&v,true,NULL)==-EBUSY);
  assert(writes==before);
  before=writes;assert(!yt921x_8021q_bridge_vlan(&priv,8,&v,false,NULL));
  assert(writes==before);assert(vlan(100)&YT921X_VLAN_CTRL_PORTn(8));
  assert(vlan(100)&YT921X_VLAN_CTRL_PORTn(0));
  assert(!direct_vlan(0,100,false));

  reset();priv.qinq=true;standalone(0);
  v.vid=200;v.obj.orig_dev=&brdev[0];
  assert(!yt921x_8021q_bridge_vlan(&priv,3,&v,true,NULL));
  assert(priv.bridge_vlan_members[200]&BIT(3));
  before=writes;assert(direct_vlan(0,200,true)==-EBUSY);assert(writes==before);
  assert(!priv.direct_vlan_members[200]);assert(!priv.direct_vlan_count[0]);
  assert(!(vlan(200)&(YT921X_VLAN_CTRL_PORTn(0)|YT921X_VLAN_CTRL_PORTn(8))));
  priv.bridge_vlan_members[300]=BIT(8);
  before=writes;assert(direct_vlan(0,300,true)==-EBUSY);assert(writes==before);
  assert(!priv.direct_vlan_members[300]);
  puts("PASS: bridge VLANs and direct customer VLANs reject each other in both orders");

  reset();priv.qinq=true;standalone(0);
  before=writes;assert(!direct_vlan(0,0,true));assert(writes==before);
  assert(!priv.direct_vlan_members[0]);assert(!priv.direct_vlan_count[0]);
  assert(!(vlan(0)&(YT921X_VLAN_CTRL_PORTn(0)|YT921X_VLAN_CTRL_PORTn(8))));
  assert(!direct_vlan(0,0,false));assert(writes==before);
  int bad[]={3072,3073,3074,3075,3088,3104,3120,3584,3600,3616,3632,4095,4096,65535};
  for(unsigned int n=0;n<ARRAY_SIZE(bad);n++) {
   before=writes;assert(direct_vlan(0,bad[n],true)==-EBUSY);assert(writes==before);
   assert(!priv.direct_vlan_count[0]);
  }
  int good[]={3071,3076,3500,4094};
  for(unsigned int n=0;n<ARRAY_SIZE(good);n++) {
   reset();priv.qinq=true;standalone(0);
   assert(!direct_vlan(0,good[n],true));
   assert(priv.direct_vlan_members[good[n]]==BIT(0));assert(priv.direct_vlan_count[0]==1);
   assert(vlan(good[n])&YT921X_VLAN_CTRL_PORTn(0));
   assert(vlan(good[n])&YT921X_VLAN_CTRL_PORTn(8));
   assert(!direct_vlan(0,good[n],false));
   assert(!priv.direct_vlan_members[good[n]]);assert(!priv.direct_vlan_count[0]);
  }
  struct switchdev_obj_port_vlan f={{NULL},100,BRIDGE_VLAN_INFO_UNTAGGED};
  before=writes;assert(yt921x_8021q_bridge_vlan(&priv,0,&f,true,NULL)==-EINVAL);
  assert(writes==before);assert(!priv.direct_vlan_members[100]);
  puts("PASS: VID0 is a no-op, invalid VIDs reject, and valid high customer VIDs round-trip");

  reset();priv.qinq=true;standalone(0);assert(!tag(0,3072));
  assert(!direct_vlan(0,100,true));
  assert(!yt921x_8021q_filtering(&priv,0,true,NULL));
  assert(!priv.bridge_vlan_filtering[0]);assert(pvid(0)==3072);
  assert(vlan(100)&YT921X_VLAN_CTRL_PORTn(0));
  priv.ds.ports[0].bridge=&bridges[0];userdev[0].bridge_port=1;
  before=writes;assert(yt921x_8021q_filtering(&priv,0,true,NULL)==-EBUSY);
  assert(writes==before);assert(!priv.bridge_vlan_filtering[0]);
  assert(priv.direct_vlan_members[100]==BIT(0));assert(vlan(100)&YT921X_VLAN_CTRL_PORTn(0));
  standalone(0);assert(!direct_vlan(0,100,false));
  assert(!yt921x_8021q_filtering(&priv,0,true,NULL));
  puts("PASS: standalone filtering preserves direct leaves/native PVID; customer bridge awareness remains blocked");

  reset();priv.qinq=true;assert(!tag(0,3072));
  v.vid=100;assert(!yt921x_8021q_bridge_vlan(&priv,0,&v,true,NULL));
  assert(!yt921x_8021q_filtering(&priv,0,true,NULL));
  assert(priv.bridge_vlan_filtering[0] && pvid(0)==100);
  standalone(0);assert(!yt921x_8021q_standalone(&priv,0));
  assert(!priv.bridge_vlan_filtering[0] && pvid(0)==3072);
  assert(!(vlan(100)&YT921X_VLAN_CTRL_PORTn(0)));
  assert(!yt921x_8021q_filtering(&priv,0,true,NULL));
  assert(!priv.bridge_vlan_filtering[0] && pvid(0)==3072);
  puts("PASS: aware-bridge leave and standalone filtering reset retain the native transport domain");

  reset();priv.qinq=true;standalone(0);assert(!direct_vlan(0,100,true));
  before=writes;assert(yt921x_direct_vlan_join_check(&priv,0,NULL)==-EBUSY);
  assert(writes==before);assert(!yt921x_direct_vlan_join_check(&priv,1,NULL));
  puts("PASS: shared bridge/LAG join guard rejects ports owning direct customer VLANs before writes");

  reset();priv.qinq=true;standalone(0);assert(!tag(0,3072));
  writes=0;assert(!direct_vlan(0,100,true));int addwrites=writes;
  for(int fail=1;fail<=addwrites;fail++) {
   reset();priv.qinq=true;standalone(0);assert(!tag(0,3072));
   registers[YT921X_PORTn_CTRL(0)/4]=YT921X_PORT_RX_MAC_EN|YT921X_PORT_TX_MAC_EN;
   writes=0;fail_write=fail;
   assert(direct_vlan(0,100,true)==-EIO);
   assert(priv.bridge_vlan_fault[0]);
   assert(priv.direct_vlan_members[100]==BIT(0));assert(priv.direct_vlan_count[0]==1);
   assert(!(registers[YT921X_PORTn_CTRL(0)/4] & (YT921X_PORT_RX_MAC_EN|YT921X_PORT_TX_MAC_EN)));
   assert(direct_vlan(0,100,false)==-EIO);
   standalone(1);before=writes;
   assert(direct_vlan(1,100,true)==-EBUSY);assert(writes==before);
  }
  printf("PASS: all %d direct-VLAN add write failure points latch the port and retain ownership\n",addwrites);

  reset();priv.qinq=true;standalone(0);assert(!tag(0,3072));
  assert(!direct_vlan(0,100,true));
  writes=0;assert(!direct_vlan(0,100,false));int delwrites=writes;
  for(int fail=1;fail<=delwrites;fail++) {
   reset();priv.qinq=true;standalone(0);assert(!tag(0,3072));
   assert(!direct_vlan(0,100,true));
   registers[YT921X_PORTn_CTRL(0)/4]=YT921X_PORT_RX_MAC_EN|YT921X_PORT_TX_MAC_EN;
   writes=0;fail_write=fail;
   assert(direct_vlan(0,100,false)==-EIO);
   assert(priv.bridge_vlan_fault[0]);
   assert(priv.direct_vlan_members[100]==BIT(0));assert(priv.direct_vlan_count[0]==1);
   assert(!(registers[YT921X_PORTn_CTRL(0)/4] & (YT921X_PORT_RX_MAC_EN|YT921X_PORT_TX_MAC_EN)));
   assert(direct_vlan(0,100,false)==-EIO);
  }
  printf("PASS: all %d direct-VLAN delete write failure points latch the port and retain ownership\n",delwrites);
 }

 {
  reset();priv.qinq=true;priv.tag_8021q=true;standalone(0);assert(!tag(0,3072));
  priv.ds.ports[0].bridge=&bridges[0];userdev[0].bridge_port=true;brdev[0].vlan_filtering=true;
  userdev[0].brflags=BR_ISOLATED;priv.ports[0].hairpin=true;
  bool tx=true;struct dsa_bridge bridge={&brdev[0],2};
  assert(!yt921x_dsa_port_bridge_join(&priv.ds,0,bridge,&tx,NULL));
  assert(priv.ports[0].isolated && !priv.ports[0].hairpin);
  assert(!tx && priv.bridge_vlan_filtering[0] && bridge_join_calls==1);
  v.vid=100;assert(!yt921x_8021q_bridge_vlan(&priv,0,&v,true,NULL));
  assert(pvid(0)==100 && (vlan(100)&YT921X_VLAN_CTRL_PORTn(0)));
  puts("PASS: actual bridge join enables customer filtering when DSA skips its unchanged standalone filtering state");

  reset();priv.qinq=true;priv.tag_8021q=true;standalone(0);assert(!tag(0,3072));
  priv.ds.ports[0].bridge=&bridges[0];userdev[0].bridge_port=true;
  assert(!yt921x_dsa_port_bridge_join(&priv.ds,0,bridge,&tx,NULL));
  assert(!priv.bridge_vlan_filtering[0] && pvid(0)==3104);
  puts("PASS: actual unaware bridge join preserves the shared native bridge PVID");

  reset();priv.qinq=true;priv.tag_8021q=true;standalone(0);assert(!direct_vlan(0,100,true));
  priv.ds.ports[0].bridge=&bridges[0];int previous=writes;
  assert(yt921x_dsa_port_bridge_join(&priv.ds,0,bridge,&tx,NULL)==-EBUSY);
  assert(writes==previous && bridge_join_calls==0);
  puts("PASS: actual bridge callback rejects direct VLAN ownership before tagger or hardware work");
 }

 {
  /* Private-SVID domains: VLAN-unaware QinQ bridge ports. */
  reset();priv.qinq=true;
  assert(!tag(0,3072));assert(!tag(1,3073));
  assert(!yt921x_tag_8021q_vlan_add(&priv.ds,8,3072,0));
  assert(!yt921x_tag_8021q_vlan_add(&priv.ds,8,3073,0));
  u64 taint=YT921X_VLAN_CTRL_STP_ID(5)|YT921X_VLAN_CTRL_PRIO_EN|YT921X_VLAN_CTRL_PRIO(3)|
             YT921X_VLAN_CTRL_BYPASS_1X_AC|YT921X_VLAN_CTRL_METER_EN|FIELD_PREP(YT921X_VLAN_CTRL_METER_ID_M,7);
  registers[(YT921X_VLANn_CTRL(3072)+4)/4]|=taint>>32;
  registers[YT921X_VLANn_CTRL(3072)/4]|=(u32)taint;
  u32 pvid_before[4];
  for(int p=0;p<4;p++) pvid_before[p]=registers[YT921X_PORTn_VLAN_CTRL(p)/4];
  registers[YT921X_PORTn_VLAN_CTRL1(0)/4]=YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_TAGGED;
  registers[YT921X_PORTn_VLAN_CTRL1(1)/4]=YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_UNTAGGED;
  registers[YT921X_PORTn_VLAN_CTRL1(2)/4]=YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_TAGGED|YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_UNTAGGED;
  registers[YT921X_LOOK_UP_VLAN_SEL/4]=BIT(5)|BIT(9);
  registers[YT921X_VLAN_EGR_FILTER/4]=BIT(5);
  flushes=0;writes=0;
  assert(!yt921x_qinq_svid_sync(&priv));
  assert(writes>0);
  assert(flushes==4&&!last_flush_static);
  u16 b0=dsa_tag_8021q_bridge_vid(2),b1=dsa_tag_8021q_bridge_vid(3);
  assert(b0!=b1);
  assert(vlan(3072)==(root_expect(0x113,3,b0,true)|(taint&~YT921X_QINQ_VTU_FIELDS)));
  assert(vlan(3073)==root_expect(0x113,3,b0,true));
  assert(vlan(3074)==root_expect(0x114,4,3074,false));
  assert(vlan(3075)==root_expect(0x118,8,b1,true));
  assert(registers[YT921X_LOOK_UP_VLAN_SEL/4]==(BIT(5)|BIT(9)|BIT(0)|BIT(1)|BIT(3)));
  assert(registers[YT921X_VLAN_EGR_FILTER/4]==(BIT(5)|BIT(2)));
  assert(!vlan(35));
  for(int p=0;p<4;p++) assert(registers[YT921X_PORTn_VLAN_CTRL(p)/4]==pvid_before[p]);
  assert(registers[YT921X_PORTn_VLAN_CTRL1(0)/4]==YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_TAGGED);
  assert(registers[YT921X_PORTn_VLAN_CTRL1(1)/4]==YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_UNTAGGED);
  assert(registers[YT921X_PORTn_VLAN_CTRL1(2)/4]==(YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_TAGGED|YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_UNTAGGED));
  puts("PASS: unaware QinQ ports share one SVID FID domain and preserve unrelated VTU/PVID state");

  /* DSA clears dp->bridge before the leave callback. */
  priv.tag_8021q=true;
  standalone(1);
  yt921x_dsa_port_bridge_leave(&priv.ds,1,(struct dsa_bridge){&brdev[0],2});
  assert(bridge_leave_calls==1);
  assert(root_members(3072)==(BIT(0)|BIT(4)|BIT(8)));
  assert(root_untag(3072)==BIT(0));
  assert(root_members(3073)==(BIT(1)|BIT(4)|BIT(8)));
  assert(root_untag(3073)==BIT(1));
  assert(root_fid(3073)==3073);
  assert(!(vlan(3073)&YT921X_VLAN_CTRL_SVL_EN));
  assert(!(registers[YT921X_LOOK_UP_VLAN_SEL/4]&BIT(1)));
  assert(registers[YT921X_VLAN_EGR_FILTER/4]&BIT(1));
  puts("PASS: actual bridge leave shrinks the peer SVID domain back to native roots");

  priv.ds.ports[1].bridge=&bridges[0];userdev[1].bridge_port=1;
  assert(!yt921x_qinq_svid_sync(&priv));
  assert(root_members(3072)==0x113&&root_untag(3072)==3);
  assert(root_members(3073)==0x113&&root_untag(3073)==3);
  assert(root_fid(3072)==b0&&root_fid(3073)==b0);
  puts("PASS: peer roots expand again when the unaware bridge port returns");

  /* Two independent bridges never merge FIDs or membership. */
  reset();priv.qinq=true;
  assert(!yt921x_qinq_svid_sync(&priv));
  assert(root_fid(3072)==b0&&root_fid(3073)==b0);
  assert(root_fid(3075)==b1&&b0!=b1);
  assert(!(root_members(3072)&BIT(3)));
  assert((root_members(3075)&BIT(3))&&!(root_members(3075)&(BIT(0)|BIT(1))));
  bridges[1].num=2;writes=0;
  assert(yt921x_qinq_svid_sync(&priv)==-EBUSY);
  assert(writes==0&&!priv.bridge_vlan_fault[0]);
  priv.bridge_vlan_filtering[3]=true;
  assert(yt921x_8021q_filtering(&priv,3,false,NULL)==-EBUSY);
  assert(priv.bridge_vlan_fault[3] && priv.bridge_vlan_filtering[3]);
  bridges[1].num=3;
  puts("PASS: separate bridges keep distinct FIDs and a shared FID is rejected before writes");

  /* Aware and direct-mode roots keep C-VLAN lookup and egress filtering. */
  reset();priv.qinq=true;
  brdev[0].vlan_filtering=true;priv.bridge_vlan_filtering[0]=true;
  assert(!tag(0,3072));
  assert(!direct_vlan(2,200,true));
  assert(!yt921x_qinq_svid_sync(&priv));
  assert(vlan(3072)==root_expect((BIT(0)|BIT(4)|BIT(8)),BIT(0),3072,false));
  assert(vlan(3074)==root_expect((BIT(2)|BIT(4)|BIT(8)),BIT(2),3074,false));
  assert(vlan(200)==root_expect((BIT(2)|BIT(8)),0,200,false));
  assert(!(registers[YT921X_LOOK_UP_VLAN_SEL/4]&(BIT(0)|BIT(2))));
  assert((registers[YT921X_VLAN_EGR_FILTER/4]&(BIT(0)|BIT(2)))==(BIT(0)|BIT(2)));
  puts("PASS: aware and direct roots keep C-VLAN lookup, normal FID and egress membership");
 }

 {
  /* The single-tag transport must never touch the SVID domain fields. */
  reset();
  writes=0;reads=0;
  assert(!yt921x_qinq_svid_sync(&priv));
  assert(writes==0&&reads==0);
  assert(!tag(0,3072));
  registers[YT921X_LOOK_UP_VLAN_SEL/4]=BIT(5);
  registers[YT921X_VLAN_EGR_FILTER/4]=BIT(5);
  assert(!yt921x_8021q_filtering(&priv,0,false,NULL));
  assert(registers[YT921X_LOOK_UP_VLAN_SEL/4]==BIT(5));
  assert(registers[YT921X_VLAN_EGR_FILTER/4]==BIT(5));
  assert(!priv.bridge_vlan_filtering[0]);
  puts("PASS: non-QinQ filtering never enters the SVID lookup domain mode");

  /* QinQ CPU setup clears only its own ingress membership bit. */
  reset();priv.qinq=true;
  registers[YT921X_VLAN_IGR_FILTER/4]=BIT(0)|BIT(1)|BIT(10)|BIT(5);
  assert(!yt921x_8021q_port_enter(&priv,8));
  assert(!(registers[YT921X_VLAN_IGR_FILTER/4]&BIT(8)));
  assert((registers[YT921X_VLAN_IGR_FILTER/4]&(BIT(0)|BIT(1)|BIT(10)|BIT(5)))==(BIT(0)|BIT(1)|BIT(10)|BIT(5)));
  assert(!yt921x_8021q_port_enter(&priv,4));
  assert(!(registers[YT921X_VLAN_IGR_FILTER/4]&(BIT(4)|BIT(8))));
  assert((registers[YT921X_VLAN_IGR_FILTER/4]&(BIT(0)|BIT(1)|BIT(10)|BIT(5)))==(BIT(0)|BIT(1)|BIT(10)|BIT(5)));
  assert(!(registers[YT921X_LOOK_UP_VLAN_SEL/4]&(BIT(4)|BIT(8))));
  assert(!registers[YT921X_VLAN_EGR_FILTER/4]);
  assert(registers[YT921X_PORTn_VLAN_CTRL1(8)/4]&YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_UNTAGGED);
  puts("PASS: QinQ CPU setup clears only CPU ingress membership bits and keeps C-VLAN lookup");
 }

 {
  /* The global debugfs mode applies to C-lookup rows, including standalone. */
  svid_setup();
  assert(!yt921x_qinq_svid_sync(&priv));
  assert(!yt921x_vlan_add(&priv,2,35,false));
  u64 native0 = vlan(3072), native1 = vlan(3073), native3 = vlan(3075);
  u64 flags = YT921X_VLAN_CTRL_FID_M | YT921X_VLAN_CTRL_SVL_EN;
  u64 customer = vlan(35), standalone_root = vlan(3074);
  assert(yt921x_proc_apply_vlan_fid_mode(&priv,1,3104)==-EINVAL);
  assert(!yt921x_proc_apply_vlan_fid_mode(&priv,1,7));
  assert(vlan(3072)==native0 && vlan(3073)==native1 && vlan(3075)==native3);
  assert(vlan(3074)==((standalone_root & ~flags) | YT921X_VLAN_CTRL_FID(7) | YT921X_VLAN_CTRL_SVL_EN));
  assert(vlan(35)==((customer & ~flags) | YT921X_VLAN_CTRL_FID(7) | YT921X_VLAN_CTRL_SVL_EN));
  assert(!yt921x_proc_apply_vlan_fid_mode(&priv,0,0));
  assert(vlan(3072)==native0 && vlan(3073)==native1 && vlan(3075)==native3);
  assert(vlan(3074)==standalone_root && vlan(35)==customer);

  reset();
  assert(!yt921x_vlan_add(&priv,2,35,false));
  assert(!yt921x_proc_apply_vlan_fid_mode(&priv,1,7));
  assert(root_fid(35)==7 && (vlan(35)&YT921X_VLAN_CTRL_SVL_EN));
  puts("PASS: debugfs SVL/IVL transitions preserve native QinQ bridge FIDs");
 }

 {
  /* Fault injection over every read, write and flush of the shared transaction. */
  svid_setup();reads=0;writes=0;
  assert(!yt921x_qinq_svid_sync(&priv));
  int sw=writes,sr=reads;
  assert(sr<64&&sw>0);
  u32 rr[64];
  for(int i=0;i<sr;i++) rr[i]=read_regs[i];
  bool saw_vtu_read=false,saw_gate_read=false;
  for(int i=0;i<sr;i++) {
   if(rr[i]==YT921X_VLANn_CTRL(3072)) saw_vtu_read=true;
   if(i>=4&&rr[i]==YT921X_PORTn_VLAN_CTRL1(0)) saw_gate_read=true;
  }
  assert(saw_vtu_read&&saw_gate_read);
  for(int fail=1;fail<=sw;fail++) {
   svid_setup();writes=0;fail_write=fail;
   assert(yt921x_qinq_svid_sync(&priv)==-EIO);
   assert_users_closed();
   assert(registers[YT921X_PORTn_VLAN_CTRL1(0)/4]&YT921X_PORT_VLAN_CTRL1_SVLAN_DROP_TAGGED);
  }
  printf("PASS: all %d shared-transaction write failure points latch every user port\n",sw);
  for(int fail=1;fail<=sr;fail++) {
   svid_setup();reads=0;fail_read=fail;
   assert(yt921x_qinq_svid_sync(&priv)==-EIO);
   assert_users_closed();
  }
  printf("PASS: all %d shared-transaction read failure points (snapshot, update_bits, reg64) latch every user port\n",sr);
  for(int fail=1;fail<=4;fail++) {
   svid_setup();flushes=0;fail_flush=fail;
   assert(yt921x_qinq_svid_sync(&priv)==-EIO);
   assert_users_closed();
  }
  puts("PASS: all shared-transaction flush failure points latch every user port");
 }

 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='yt921x-transport-') as temporary:
    directory=Path(temporary)
    source=directory/'transport.c'
    source.write_text(preamble+'\n'+''.join(defines)+'\n'+mc_code+'\n'+namespace+'\n'+'\n'.join(functions)+'\n'+acl+'\n'+transport+'\n'+join_stubs+'\n'+join.group(0)+'\n'+fid_mode.group(0)+'\n'+tests)
    executable=directory/'transport-test'
    subprocess.run(['cc','-std=gnu11','-O1','-g','-fsanitize=address,undefined',str(source),'-o',str(executable)],check=True)
    # LeakSanitizer cannot run under the traced execution sandbox. This
    # keeps address and undefined behavior checks enabled.
    environment = dict(os.environ)
    environment['ASAN_OPTIONS'] = environment.get('ASAN_OPTIONS', '') + ':detect_leaks=0'
    subprocess.run([str(executable)], check=True, env=environment)
