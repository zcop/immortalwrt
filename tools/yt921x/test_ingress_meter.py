#!/usr/bin/env python3
"""Behavioral test for the yt921x ingress meter profile helper."""

import re
from test_vlan_fid_mode import extract_function
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PORT_C = ROOT / "target/linux/generic/files/drivers/net/dsa/yt921x_port.c"
REG96 = ROOT / "target/linux/generic/files/drivers/net/dsa/yt921x_core.c"


def extract(src, name):
    match = re.search(r"(?:static\s+)?int\s+" + re.escape(name) + r"\s*\(", src)
    if not match:
        raise SystemExit(f"missing function: {name}")
    brace = src.index("{", match.end())
    depth = 0
    for pos in range(brace, len(src)):
        if src[pos] == "{":
            depth += 1
        elif src[pos] == "}":
            depth -= 1
            if not depth:
                return src[match.start():pos + 1]
    raise SystemExit(f"unterminated function: {name}")


def main():
    source = PORT_C.read_text()
    qos = PORT_C.with_name("yt921x_qos_tc.c").read_text()
    helpers = "\n\n".join([
        extract(REG96.read_text(), "yt921x_save_regs"),
        extract(REG96.read_text(), "yt921x_restore_regs"),
        *(extract_function(qos, n) for n in ("ldexpu64", "rate2token", "token2rate",
                                             "burst2token", "token2burst", "yt921x_meter_tfm")),
        extract(REG96.read_text(), "yt921x_reg96_write"),
        extract(source, "yt921x_stock_ingress_rate_to_cir"),
        extract(source, "yt921x_ingress_byte_meter"),
        extract(source, "yt921x_ingress_packet_meter"),
        extract(source, "yt921x_police_validate"),
        extract(source, "yt921x_dsa_port_policer_add"),
    ])

    harness = r"""
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#define U64_MAX UINT64_MAX
#include <stdio.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;

#define BIT(n) (1U << (n))
#define GENMASK_ULL(h, l) (((~0ULL) << (l)) & (~0ULL >> (63 - (h))))
#define FIELD_PREP(mask, val) ((mask) & ((typeof(mask))(val) << __builtin_ctzll(mask)))
#define FIELD_GET(mask, val) (((val) & (mask)) >> __builtin_ctzll(mask))
#define div_u64(a, b) ((a) / (b))

#define YT921X_RATE_SCALE_PER_SEC 1000000000ULL
#define YT921X_RATE_CIR_MAX GENMASK_ULL(17, 0)
#define YT921X_RATE_TOKEN_UNIT_DEFAULT 5U
#define YT921X_RATE_IGR_METER_BASE 64U
#define YT921X_RATE_METER_CONFIGn(n) (0x220800U + 0x10U * (n))
#define YT921X_RATE_METER_CONFIG_WORD1(n) (YT921X_RATE_METER_CONFIGn(n) + 0x4U)
#define YT921X_RATE_METER_CONFIG_WORD2(n) (YT921X_RATE_METER_CONFIGn(n) + 0x8U)
#define YT921X_RATE_METER_CFG_CIR_M GENMASK_ULL(19, 2)
#define YT921X_RATE_METER_CFG_CIR(x) FIELD_PREP(YT921X_RATE_METER_CFG_CIR_M, (x))
#define YT921X_RATE_METER_CFG_CBS_M GENMASK_ULL(31, 20)
#define YT921X_RATE_METER_CFG_F4_M GENMASK_ULL(9, 7)
#define YT921X_RATE_METER_CFG_F4(x) FIELD_PREP(YT921X_RATE_METER_CFG_F4_M, (x))
#define YT921X_RATE_METER_CFG_F6 BIT(5)
#define YT921X_METER_CTRLc_METER_EN BIT(14)
#define YT921X_METER_CTRLc_COLOR_BLIND BIT(10)
#define YT921X_METER_CTRLc_DROP_M GENMASK_ULL(12, 11)
#define YT921X_METER_CTRLc_DROP_YR FIELD_PREP(YT921X_METER_CTRLc_DROP_M, 1)
#define YT921X_METER_CTRLc_PKT_MODE BIT(5)
#define YT921X_METER_CTRLc_RFC2698 BIT(4)
#define YT921X_METER_CTRLbc_CBS_M GENMASK_ULL(35, 20)
#define YT921X_METER_CTRLbc_CBS(x) FIELD_PREP(YT921X_METER_CTRLbc_CBS_M, (u64)(x))
#define YT921X_METER_BURST_MAX ((1U << 16) - 1)

#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define YT921X_METER_CTRLb_CIR(x) YT921X_RATE_METER_CFG_CIR(x)
#define YT921X_METER_CTRLc_UNIT(x) YT921X_RATE_METER_CFG_F4(x)
#define YT921X_TOKEN_BYTE_C 1
#define YT921X_TOKEN_PKT_C (-6)
#define YT921X_TOKEN_RATE_C (-15)
#define YT921X_METER_PKT_MODE 1
#define YT921X_METER_SINGLE_BUCKET 2
#define YT921X_METER_UNIT_MAX 7
#define YT921X_METER_RATE_MAX YT921X_RATE_CIR_MAX
#define YT921X_FRAME_SIZE_MAX 16383
#define YT921X_STORM_MC_TYPE_CTRL 0
#define YT921X_STORM_MC_TYPE_CTRL_PORTS_M 0x7ff
#define YT921X_STORM_CONFIG 4
#define YT921X_STORM_CONFIG_EN 1
#define YT921X_RATE_IGR_BW_ENABLE 8
#define YT921X_RATE_IGR_BW_ENABLE_EN 16
#define YT921X_RATE_IGR_BW_ENABLE_METER_ID_M 15
#define YT921X_RATE_IGR_BW_ENABLE_METER_ID(p) (p)
#define YT921X_MACn_FRAME(p) (12+4*(p))
#define YT921X_MAC_FRAME_SIZE_M 16383
#define ETH_HLEN 14
#define ETH_FCS_LEN 4
#define lower_32_bits(x) ((u32)(x))
#define upper_32_bits(x) ((u32)((x)>>32))
#define WARN_ON(x) (x)
#define mul_u32_u32(a,b) ((u64)(a)*(b))
#define dev_err_ratelimited(...) ((void)0)
#define dev_warn(dev,...) ((void)(dev))
#define dev_dbg(dev,...) ((void)(dev))
#define NL_SET_ERR_MSG_MOD(e,m) ((void)(e))
#define mutex_lock(m) ((void)(m))
#define mutex_unlock(m) ((void)(m))
#define yt921x_dev(p) ((struct device *)(p))
#define yt921x_to_priv(d) ((d)->priv)
#define yt921x_storm_policer_supported_port(ds,p) ((p)==0)
#define yt921x_stock_ingress_meter_token_level(p,s) (*(s)=64000U,0)
#define yt921x_mtu_fetch(p,n) ((void)(n),1500)
#define yt921x_8021q_fault(p,n) ((p)->fault=true)
struct netlink_ext_ack;
struct yt921x_meter {u32 cir,cbs,ebs;int unit;};
struct yt921x_reg_backup {u32 reg,value;};
struct yt921x_priv {
	bool fault;
	int reg_lock;
	u32 policer_ports,policer_burst[1],policer_mtu[1];
	u64 policer_rate_bytes_per_sec[1],policer_pps[1],policer_burst_pkt[1];
};
struct dsa_switch {struct yt921x_priv *priv;};
enum { FLOW_ACTION_DROP, FLOW_ACTION_ACCEPT, FLOW_ACTION_PIPE };
struct flow_action_police {
	u64 rate_bytes_ps,peakrate_bytes_ps,rate_pkt_ps,burst_pkt;
	u32 avrate,overhead,burst,mtu;
	struct {int act_id;} exceed,notexceed;
};
static struct yt921x_priv priv;
static struct dsa_switch ds={&priv};
static u32 aux[4];
static int fail_step,step;


#define METER_ID 0U
#define METER_BASE YT921X_RATE_METER_CONFIGn(YT921X_RATE_IGR_METER_BASE + METER_ID)
#define W0_INIT 0xdeadbeefU
#define W1_INIT (0x3U | (0x15555U << 2) | (0xabcU << 20))
#define W2_COMMON (BIT(13) | BIT(15) | BIT(31) | BIT(6) | BIT(4) | BIT(5) | (2U << 11))
#define W2_F4_5 (W2_COMMON | (5U << 7) | 0xaU)
#define W2_F4_0 (W2_COMMON | 0xaU)

static u32 committed[3], pending[3];
static int pending_mask, commits, nwrites, nreads;
static int seen[3], all_read_before_write;
static int fail_read_off = -1, fail_write_off = -1;

static int reg_offset(u32 reg, int *off)
{
	if (reg < METER_BASE || reg > METER_BASE + 8U)
		return -EINVAL;
	*off = (int)(reg - METER_BASE);
	return (*off & 3) ? -EINVAL : 0;
}

static int yt921x_reg_read(struct yt921x_priv *priv, u32 reg, u32 *valp)
{
	int off, res;

	(void)priv;
	if (reg <= 12) {
		*valp=aux[reg/4];
		return 0;
	}
	res = reg_offset(reg, &off);
	if (res)
		return res;
	if (off == fail_read_off)
		return -EIO;
	*valp = committed[off / 4];
	seen[off / 4] = 1;
	nreads++;
	return 0;
}

static int yt921x_reg_write(struct yt921x_priv *priv, u32 reg, u32 val)
{
	int off, res;

	(void)priv;
	if (++step == fail_step)
		return -ERANGE;
	if (reg <= 12) {
		aux[reg/4]=val;
		return 0;
	}
	res = reg_offset(reg, &off);
	if (res)
		return res;
	if (off == fail_write_off)
		return -EIO;
	if (!nwrites)
		all_read_before_write = seen[0] && seen[1] && seen[2];
	nwrites++;
	pending[off / 4] = val;
	pending_mask |= 1 << (off / 4);
	if (pending_mask == 7) {
		memcpy(committed, pending, sizeof(committed));
		pending_mask = 0;
		commits++;
	}
	return 0;
}

static int yt921x_reg_update_bits(struct yt921x_priv *p,u32 reg,u32 m,u32 v)
{
	return yt921x_reg_write(p,reg,(aux[reg/4]&~m)|(v&m));
}
#define yt921x_reg_clear_bits(p,r,m) yt921x_reg_update_bits(p,r,m,0)
/* @@HELPERS@@ */

static int failures;
#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		failures++; \
	} \
} while (0)

static void check_eq(const char *what, u32 got, u32 want, int line)
{
	if (got != want) {
		fprintf(stderr, "FAIL %s:%d: %s got 0x%08x want 0x%08x\n",
			__FILE__, line, what, got, want);
		failures++;
	}
}
#define CHECK_EQ(got, want) check_eq(#got, (u32)(got), (u32)(want), __LINE__)

static void reset_io(void)
{
	memset(&priv, 0, sizeof(priv));
	memset(aux, 0, sizeof(aux));
	fail_step = step = 0;
	memset(pending, 0, sizeof(pending));
	pending_mask = commits = nwrites = nreads = 0;
	memset(seen, 0, sizeof(seen));
	all_read_before_write = 0;
	fail_read_off = fail_write_off = -1;
}

static void reset_regs(u32 w0, u32 w1, u32 w2)
{
	reset_io();
	committed[0] = w0;
	committed[1] = w1;
	committed[2] = w2;
}

static int apply(u64 rate, u32 burst)
{
	struct flow_action_police p = {
		.rate_bytes_ps = rate, .burst = burst, .notexceed.act_id = FLOW_ACTION_ACCEPT,
	};

	return yt921x_dsa_port_policer_add(&ds, 0, &p, NULL);
}

static u32 expected_w1(u32 cir, u32 cbs)
{
	return (W1_INIT & 0x3U) | (u32)YT921X_RATE_METER_CFG_CIR(cir) |
	       (((cbs & 0xfffU) << 20) & (u32)YT921X_RATE_METER_CFG_CBS_M);
}

static u32 expected_w2(u32 unit, u32 cbs)
{
	return BIT(13) | BIT(15) | BIT(31) | BIT(6) |
	       YT921X_METER_CTRLc_COLOR_BLIND | YT921X_METER_CTRLc_DROP_YR |
	       YT921X_METER_CTRLc_METER_EN | ((unit & 7U) << 7) |
	       ((cbs >> 12) & 0xfU);
}

static void check_profile(u32 unit, u32 cir, u32 cbs)
{
	CHECK_EQ(committed[0], W0_INIT);
	CHECK_EQ(committed[1], expected_w1(cir, cbs));
	CHECK_EQ(committed[2], expected_w2(unit, cbs));
	CHECK_EQ(nreads, 3);
	CHECK_EQ(nwrites, 3);
	CHECK_EQ(commits, 1);
	CHECK(all_read_before_write);
}

static void test_rate_conversion(void)
{
	u32 cir = 0;

	CHECK_EQ(yt921x_stock_ingress_rate_to_cir(1000000ULL, 64000U, 5U,
						 false, &cir), 0);
	CHECK_EQ(cir, 1024);
	CHECK_EQ(yt921x_stock_ingress_rate_to_cir(12500000ULL, 64000U, 5U,
						 false, &cir), 0);
	CHECK_EQ(cir, 12800);
	CHECK_EQ(yt921x_stock_ingress_rate_to_cir(1ULL, 64000U, 5U,
						 false, &cir), 0);
	CHECK_EQ(cir, 1);
	CHECK_EQ(yt921x_stock_ingress_rate_to_cir(0, 64000U, 5U, false, &cir),
		 -EINVAL);
	CHECK_EQ(yt921x_stock_ingress_rate_to_cir(UINT64_MAX, 64000U, 5U,
						 false, &cir), -ERANGE);
}

static void test_cbs_profiles(void)
{
	reset_regs(W0_INIT, W1_INIT, W2_F4_5);
	CHECK_EQ(apply(1000000ULL, 1024U * 1024U), 0);
	check_profile(5, 1024, 512);

	reset_regs(W0_INIT, W1_INIT, W2_F4_0);
	CHECK_EQ(apply(1000000ULL, 64U * 1024U), 0);
	check_profile(5, 1024, 32);

	reset_regs(W0_INIT, W1_INIT, W2_F4_5);
	CHECK_EQ(apply(1000000ULL, 1U), 0);
	check_profile(5, 1024, 1);
}

static void test_cbs_split_boundary(void)
{
	static const u32 cbs_cases[] = { 4095, 4096, 65535 };
	size_t i;

	for (i = 0; i < sizeof(cbs_cases) / sizeof(cbs_cases[0]); i++) {
		u32 cbs = cbs_cases[i];

		reset_regs(W0_INIT, W1_INIT, W2_F4_5);
		CHECK_EQ(apply(1000000ULL, cbs << 11), 0);
		check_profile(5, 1024, cbs);
		CHECK_EQ((committed[1] >> 20) & 0xfffU, cbs & 0xfffU);
		CHECK_EQ(committed[2] & 0xfU, cbs >> 12);
	}
}

static void test_reject_without_writes(void)
{
	reset_regs(W0_INIT, W1_INIT, W2_F4_5);
	CHECK_EQ(apply(1000000ULL, 0), -EOPNOTSUPP);
	CHECK_EQ(nwrites, 0);
	CHECK_EQ(commits, 0);
	CHECK_EQ(committed[0], W0_INIT);
	CHECK_EQ(committed[1], W1_INIT);
	CHECK_EQ(committed[2], W2_F4_5);

	reset_regs(W0_INIT, W1_INIT, W2_F4_5);
	CHECK_EQ(apply(1000000ULL, 65536U << 11), -ERANGE);
	CHECK_EQ(nwrites, 0);
	CHECK_EQ(commits, 0);
	CHECK_EQ(committed[2], W2_F4_5);
}

static void test_errors(void)
{
	static const int read_offs[] = { 0, 4, 8 };
	size_t i;

	for (i = 0; i < sizeof(read_offs) / sizeof(read_offs[0]); i++) {
		reset_regs(W0_INIT, W1_INIT, W2_F4_5);
		fail_read_off = read_offs[i];
		CHECK_EQ(apply(1000000ULL, 1024U * 1024U), -EIO);
		CHECK_EQ(nwrites, 0);
		CHECK_EQ(commits, 0);
	}

	for (i = 0; i < sizeof(read_offs) / sizeof(read_offs[0]); i++) {
		reset_regs(W0_INIT, W1_INIT, W2_F4_5);
		fail_write_off = read_offs[i];
		CHECK_EQ(apply(1000000ULL, 1024U * 1024U), -EIO);
		CHECK_EQ(nwrites, i + 2);
		CHECK(priv.fault);
		CHECK_EQ(commits, 0);
		CHECK_EQ(committed[0], W0_INIT);
		CHECK_EQ(committed[1], W1_INIT);
		CHECK_EQ(committed[2], W2_F4_5);
	}
}

static void test_packet_mode(void)
{
	struct flow_action_police p = {
		.rate_pkt_ps = 1000, .burst_pkt = 100, .notexceed.act_id = FLOW_ACTION_PIPE,
	};

	for (int i = 1; i <= 6; i++) {
		reset_regs(W0_INIT, W1_INIT, W2_F4_5);
		aux[0] = 0x55; aux[1] = 1; aux[2] = 7;
		priv.policer_rate_bytes_per_sec[0] = 900;
		fail_step = i;
		CHECK_EQ(yt921x_dsa_port_policer_add(&ds, 0, &p, NULL), -ERANGE);
		CHECK(!priv.fault && !priv.policer_pps[0]);
		CHECK_EQ(priv.policer_rate_bytes_per_sec[0], 900);
		CHECK(committed[0] == W0_INIT && committed[1] == W1_INIT && committed[2] == W2_F4_5);
		CHECK(aux[0] == 0x55 && aux[1] == 1 && aux[2] == 7);
	}
	reset_regs(W0_INIT, W1_INIT, W2_F4_5);
	aux[3] = 1522;
	p.mtu = 1517;
	CHECK_EQ(yt921x_dsa_port_policer_add(&ds, 0, &p, NULL), -EOPNOTSUPP);
	CHECK(!step);
	p.mtu = 1518;
	CHECK_EQ(yt921x_dsa_port_policer_add(&ds, 0, &p, NULL), 0);
	CHECK(priv.policer_pps[0] == 1000 && priv.policer_burst_pkt[0] == 100);
	CHECK_EQ(committed[0], 0);
	CHECK(committed[2] & YT921X_METER_CTRLc_PKT_MODE);
	CHECK_EQ(FIELD_GET(YT921X_RATE_METER_CFG_F4_M, committed[2]), 0);
	CHECK_EQ(FIELD_GET(YT921X_RATE_METER_CFG_CIR_M, committed[1]), 134217);
	CHECK_EQ(FIELD_GET(YT921X_METER_CTRLbc_CBS_M, ((u64)committed[2]<<32)|committed[1]), 6400);
}

int main(void)
{
	test_packet_mode();
	test_rate_conversion();
	test_cbs_profiles();
	test_cbs_split_boundary();
	test_reject_without_writes();
	test_errors();

	if (failures) {
		fprintf(stderr, "%d failure(s)\n", failures);
		return 1;
	}
	puts("ingress meter profile: PASS");
	return 0;
}
"""
    harness = harness.replace("/* @@HELPERS@@ */", helpers)
    with tempfile.TemporaryDirectory(prefix="yt921x-meter-") as tmp:
        c_file = Path(tmp) / "test.c"
        exe = Path(tmp) / "test"
        c_file.write_text(harness)
        subprocess.run(["gcc", "-std=gnu11", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-Werror",
                        "-O0", str(c_file), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
