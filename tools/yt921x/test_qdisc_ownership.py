#!/usr/bin/env python3
"""Compile production qdisc ownership and class validation with fake shapers."""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / "tools/nss"))
from test_yt921x_queue_index import extract_function

driver = root / "target/linux/generic/files/drivers/net/dsa"
source = (driver / "yt921x_qos_tc.c").read_text()
code = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#define YT921X_QSCH_SHP_QUEUES 8
#define YT921X_PRIO_NUM 8
#define TC_PRIO_MAX 15
#define TC_H_ROOT UINT32_MAX
#define TC_H_MIN(h) ((h) & 65535)
#define TC_H_MAJ(h) ((h) & ~65535u)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define hweight8 __builtin_popcount
#define __ffs __builtin_ctz
#define rtnl_dereference(p) (p)

struct ops { const char *id; };
struct Qdisc { u32 handle; struct ops *ops; };
struct net_device { struct Qdisc *qdisc; int real_num_tx_queues; };
struct yt921x_tbf_owner { u32 handle, parent; bool stale; };
#define dev_warn(...) ((void)0)
#define BIT(i) (1U<<(i))
struct yt921x_port {
    unsigned mqprio_users;
    u32 ets_handle;
    u8 ets_band_queues[8];
    struct yt921x_tbf_owner root_tbf, queue_tbf[8];
};
struct yt921x_priv { struct yt921x_port ports[1]; struct {struct net_device *user;} ds; };
struct tc_mqprio_qopt_offload {
    bool preemptible_tcs;
    struct {u8 num_tc, prio_tc_map[16]; u16 count[16], offset[16];} qopt;
};
enum {TC_TBF_REPLACE, TC_TBF_DESTROY, TC_TBF_GRAFT, TC_TBF_STATS};
struct tc_tbf_qopt_offload { u32 handle, parent, command; };
#define dsa_to_port(ds,p) (ds)
static u32 root_handle, queue[8];
static int error, remove_error;
#define yt921x_tbf_add(p,n,o) (error ? error : (root_handle=(o)->handle,0))
#define yt921x_tbf_del(p,n) (root_handle=0,0)
#define yt921x_qsch_tbf_add(p,n,i,o) (error ? error : (queue[i]=(o)->handle,0))
#define yt921x_qsch_tbf_del(p,n,i) (remove_error ? remove_error : (queue[i]=0,0))
"""
for name in ("mqprio_build_prio_qid_map", "qsch_queue_from_parent", "tbf_queue", "tbf_remove", "ets_prune_tbf", "setup_tbf"):
    code += extract_function(source, "yt921x_" + name) + "\n"
code += r"""
int main(void)
{
    struct ops ops = { "mqprio" };
    struct Qdisc sch = { 0x10000, &ops };
    struct net_device dev = { &sch, 8 };
    struct yt921x_priv p = { .ds.user = &dev };
    struct yt921x_port *pp = &p.ports[0];
    struct tc_mqprio_qopt_offload m = { .qopt = {
        .num_tc=2, .count={1,1}, .offset={3,2}, .prio_tc_map={1}
    }};
    u8 map[8];
    struct tc_tbf_qopt_offload a = { 0x20000, TC_H_ROOT, TC_TBF_REPLACE }, b = a;

    assert(!yt921x_mqprio_build_prio_qid_map(&m, map) && map[0]==2 && map[1]==3);
    m.qopt.prio_tc_map[15] = 2;
    assert(yt921x_mqprio_build_prio_qid_map(&m, map) == -EINVAL);
    m.qopt.prio_tc_map[15] = m.qopt.prio_tc_map[0] = 0;
    m.qopt.count[1] = 2;
    assert(yt921x_mqprio_build_prio_qid_map(&m, map) == -EOPNOTSUPP);
    m.qopt.count[1] = 1;
    m.qopt.offset[1] = 3;
    assert(yt921x_mqprio_build_prio_qid_map(&m, map) == -EINVAL);

    assert(!yt921x_setup_tbf(&p, 0, &a));
    b.handle = 0x30000;
    error = -EIO;
    assert(yt921x_setup_tbf(&p, 0, &b) == -EIO);
    b.command = TC_TBF_DESTROY;
    assert(!yt921x_setup_tbf(&p, 0, &b) && root_handle == a.handle);
    error = 0;
    b.command = TC_TBF_REPLACE;
    assert(!yt921x_setup_tbf(&p, 0, &b));
    a.command = TC_TBF_DESTROY;
    assert(!yt921x_setup_tbf(&p, 0, &a) && root_handle == b.handle);
    a.command = TC_TBF_STATS;
    assert(yt921x_setup_tbf(&p, 0, &a) == -EOPNOTSUPP);
    b.command = TC_TBF_GRAFT;
    assert(!yt921x_setup_tbf(&p, 0, &b) && root_handle == b.handle);
    b.command = TC_TBF_DESTROY;
    assert(!yt921x_setup_tbf(&p, 0, &b) && !root_handle);

    a.command = TC_TBF_REPLACE;
    pp->mqprio_users = 1;
    a.parent = 0x990003;
    assert(yt921x_setup_tbf(&p, 0, &a) == -EOPNOTSUPP && !queue[2]);
    a.parent = 0x10003;
    assert(!yt921x_setup_tbf(&p, 0, &a) && queue[2] == a.handle);
    pp->mqprio_users = 0;
    a.command = TC_TBF_DESTROY;
    assert(!yt921x_setup_tbf(&p, 0, &a) && !queue[2]);
    ops.id = "ets";
    pp->ets_handle = sch.handle;
    a.command = TC_TBF_REPLACE;
    pp->ets_band_queues[2] = 0x60;
    assert(yt921x_setup_tbf(&p, 0, &a) == -EOPNOTSUPP);
    pp->ets_band_queues[2] = 0x40;
    assert(!yt921x_setup_tbf(&p, 0, &a) && queue[6] == a.handle);
    assert(!yt921x_ets_prune_tbf(&p,0,sch.handle) && queue[6]==a.handle);
    pp->ets_band_queues[2]=0x60;
    assert(!yt921x_ets_prune_tbf(&p,0,sch.handle) && !queue[6]);
    a.command=TC_TBF_STATS;
    assert(yt921x_setup_tbf(&p,0,&a)==-EOPNOTSUPP);
    pp->ets_band_queues[2]=0x20;
    a.command=TC_TBF_REPLACE;
    assert(!yt921x_setup_tbf(&p,0,&a) && queue[5]==a.handle);
    error=-EOPNOTSUPP;remove_error=-EIO;
    assert(yt921x_setup_tbf(&p,0,&a)==-EOPNOTSUPP);
    a.command=TC_TBF_STATS;
    assert(yt921x_setup_tbf(&p,0,&a)==-EOPNOTSUPP);
    remove_error=0;
    a.command=TC_TBF_DESTROY;
    assert(!yt921x_setup_tbf(&p,0,&a) && !queue[5]);
    a.parent=TC_H_ROOT;a.command=TC_TBF_REPLACE;error=0;
    assert(!yt921x_setup_tbf(&p,0,&a) && root_handle==a.handle);
    error=-ERANGE;
    assert(yt921x_setup_tbf(&p,0,&a)==-ERANGE && !root_handle);
    return 0;
}
"""
with tempfile.TemporaryDirectory() as directory:
    exe = Path(directory) / "qdisc"
    subprocess.run(["cc", "-Wall", "-Werror", "-fsanitize=undefined",
                    "-fno-sanitize-recover", "-x", "c", "-", "-o", exe],
                   input=code, text=True, check=True)
    subprocess.run([exe], check=True)
print("PASS: MQPRIO layouts, TBF ownership, parent handles and ETS band mapping")
