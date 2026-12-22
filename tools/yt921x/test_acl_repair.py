#!/usr/bin/env python3
"""Inject register faults into the YT921x ACL commit and repair paths."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

from test_vlan_fid_mode import DSA_DIR, extract_function

header = (DSA_DIR / "yt921x_enhanced.h").read_text()
core = (DSA_DIR / "yt921x_core.c").read_text()
acl = (DSA_DIR / "yt921x_acl.c").read_text()
definitions = re.findall(r"^#define\s+YT921X_ACL.*", header.replace("\\\n", " "), re.M)
types = header[header.index("struct yt921x_acl_entry {"):header.index("enum yt921x_telemetry_stage")]
code = r"""
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#define U32_MAX UINT32_MAX
#define BIT(n) (1U << (n))
#define GENMASK(h,l) ((~0U << (l)) & (~0U >> (31-(h))))
#define FIELD_PREP(mask,x) (((x) << __builtin_ctz(mask)) & (mask))
#define for_each_set_bit(i,p,n) for ((i)=0; (i)<(n); (i)++) if (*(p) & BIT(i))
#define YT921X_RECORD_ERR(...) ((void)0)
#define dev_err(...) ((void)0)
""" + "\n".join(definitions) + "\n" + types + r"""
struct yt921x_priv { struct yt921x_acl acl; int isolated; };
static u32 regs[0x210000 / 4];
static int op, fail, corrupt;
static int yt921x_reg_read(struct yt921x_priv *p, u32 r, u32 *v) {
    assert(p && r < sizeof(regs));
    *v = regs[r/4] ^ (++op == corrupt);
    return op == fail ? -EIO : 0;
}
static int yt921x_reg_write(struct yt921x_priv *p, u32 r, u32 v) {
    assert(p && r < sizeof(regs));
    regs[r/4] = v; /* a failed write may still have reached the chip */
    return ++op == fail ? -EIO : 0;
}
static void yt921x_8021q_fault(struct yt921x_priv *p, int port) { p->isolated = port; }
"""
for source, names in [(core, ["reg64_read", "reg64_write", "reg96_write"]),
                      (acl, ["acl_enable_word", "acl_commit", "acl_repair"])]:
    for name in names:
        code += extract_function(source, "yt921x_" + name) + "\n"
code += r"""
int main(void) {
    struct yt921x_priv p = {0};
    struct yt921x_acl_entry *e = p.acl.entries + 8;
    const u8 slices = BIT(1) | BIT(3);
    e[0].cookie = 1;
    e[1].cookie = e[3].cookie = 2;
    e[1].action[0] = YT921X_ACL_ACTa_FLOW_STATS_EN;
    e[1].action[1] = 42;
    e[1].key[1] = 11;
    e[3].type = U32_MAX;
    e[3].start = 1;
    e[3].mask[0] = 33;
    assert(!yt921x_acl_commit(&p, 1, slices, BIT(1)));
    int writes = op;
    for (int i = 1; i <= writes; i++) {
        regs[YT921X_ACLn_KEYm(1, 0)/4] = 101;
        regs[YT921X_ACLn_ACT(0)/4] = 202;
        struct yt921x_acl_entry old[8];
        memcpy(old, e, sizeof(old));
        memset(&e[1], 0, sizeof(e[1]));
        memset(&e[3], 0, sizeof(e[3]));
        op = 0; fail = i;
        assert(yt921x_acl_commit(&p, 1, slices, BIT(1)) == -EIO);
        memcpy(e, old, sizeof(old));
        op = fail = 0;
        yt921x_acl_repair(&p, 1, slices, 1, 2);
        assert(!p.acl.fault && !p.isolated);
        assert(regs[YT921X_ACLn_KEYm(1, 0)/4] == 101 && regs[YT921X_ACLn_ACT(0)/4] == 202);
        assert(regs[YT921X_ACLn_KEYm(1, 1)/4+1] == 11 && regs[YT921X_ACLn_MASKm(1, 3)/4] == 33);
        assert(regs[YT921X_ACLn_ACT(9)/4+1] == 42 && regs[YT921X_ACLn_ENTRY(1)/4] == 0x3031);
    }
    int operations = op;
    for (int i = 1; i <= operations + 1; i++) {
        op = p.isolated = 0; p.acl.fault = false;
        fail = i; corrupt = i > operations ? operations : 0;
        yt921x_acl_repair(&p, 1, slices, 1, 2);
        assert(p.acl.fault && p.isolated == 2);
    }
    puts("PASS ACL commit faults, slice and action replay, readback and quarantine");
}
"""
with tempfile.TemporaryDirectory(prefix="yt921x-acl-repair-") as tmp:
    exe = Path(tmp) / "test"
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-x", "c", "-", "-o", exe], input=code, text=True, check=True)
    subprocess.run([exe], check=True)
