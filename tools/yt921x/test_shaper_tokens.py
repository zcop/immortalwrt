#!/usr/bin/env python3
"""Check the production port and queue shaper conversion against bit/s bounds."""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / "tools/nss"))
from test_yt921x_queue_index import extract_function, extract_define

driver = root / "target/linux/generic/files/drivers/net/dsa"
source = (driver / "yt921x_qos_tc.c").read_text()
header = (driver / "yt921x_enhanced.h").read_text()
code = r"""
#include <stdint.h>
#include <errno.h>
#include <assert.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#define U64_MAX UINT64_MAX
#define GENMASK(h,l) ((~0u << (l)) & (~0u >> (31 - (h))))
#define div_u64(a,b) ((a)/(b))
#define div64_u64(a,b) ((a)/(b))
#define DIV_ROUND_CLOSEST_ULL(a,b) (((a)+(b)/2)/(b))
"""
for field in ("YT921X_TOKEN_RATE_C", "YT921X_PSCH_EIR_MAX", "YT921X_PSCH_EBS_MAX"):
    code += extract_define(header, field) + "\n"
for name in ("ldexpu64", "rate2token", "burst2token", "yt921x_tbf_rate_to_token",
             "yt921x_tbf_burst_to_token", "yt921x_tbf_tokens",
             "yt921x_tbf_token_to_rate_kbps", "yt921x_tbf_token_to_burst_bytes"):
    code += extract_function(source, name) + "\n"
code += r"""
int main(void)
{
    u32 cir, cbs;
    u8 level;

    assert(!yt921x_tbf_tokens(1250, 16384, 5120, &level, &cir, &cbs));
    assert(yt921x_tbf_token_to_rate_kbps(cir, 5120, level) == 10);
    assert(yt921x_tbf_token_to_burst_bytes(cbs, level) == 16384);
    assert(yt921x_tbf_tokens(1, 16384, 5120, &level, &cir, &cbs) == -EOPNOTSUPP);
    assert(yt921x_tbf_tokens(UINT64_MAX, 16384, 5120, &level, &cir, &cbs) == -EOPNOTSUPP);
    assert(yt921x_tbf_tokens(1250, UINT32_MAX, 5120, &level, &cir, &cbs) == -EOPNOTSUPP);
    for (int i = 0; i <= 7; i++) {
        u64 denom = 8ULL * 5120 * 2048;
        u64 min = ((1000000000ULL << (2*i)) + denom - 1) / denom;

        assert(yt921x_tbf_rate_to_token(min - 1, 5120, i, &cir) == -EOPNOTSUPP);
        assert(!yt921x_tbf_rate_to_token(min, 5120, i, &cir) && cir == 1);
        assert(!yt921x_tbf_rate_to_token(min + 1, 5120, i, &cir) && cir == 1);
    }
    return 0;
}
"""
with tempfile.TemporaryDirectory() as directory:
    exe = Path(directory) / "tokens"
    subprocess.run(["cc", "-Wall", "-Werror", "-fsanitize=undefined",
                    "-fno-sanitize-recover", "-x", "c", "-", "-o", exe],
                   input=code, text=True, check=True)
    subprocess.run([exe], check=True)
print("PASS: TBF token minima, overflow and 10 kbit/s round trip")
