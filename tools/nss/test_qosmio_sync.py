#!/usr/bin/env python3
"""Run IGS reply and IPQ50xx boot clock checks on patched Qosmio sources."""
import argparse
from pathlib import Path
import subprocess
import tempfile

from test_qinq_node_lifetime import extract_function


MOCK = r'''
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x, v) ((x) = (v))
#define smp_store_release(p, v) (*(p) = (v))
#define smp_load_acquire(p) (*(p))
#define NSS_TX_SUCCESS 0
#define spin_lock_bh(p) assert(!(*(p))++)
#define spin_unlock_bh(p) assert((*(p))-- == 1)
#define down(p) spin_lock_bh(&(p)->held)
#define up(p) spin_unlock_bh(&(p)->held)
#define wake_up(p) (++*(p))
#define wait_event_timeout(wq, cond, t) (cond)
#define nss_igs_error(...) ((void)0)
#define nss_igs_get_context() NULL
struct semaphore { int held; };
typedef int spinlock_t, wait_queue_head_t;
enum nss_cmn_response { NSS_CMN_RESPONSE_ACK, NACK };
enum nss_ifb_if_config { NSS_IFB_SET_IGS_NODE, NSS_IFB_SET_NEXTHOP };
struct net_device;
struct nss_if_msg { struct { unsigned long app_data; int response; } cm; };
#define nss_ifb_config_msg_fill(...) 0
'''

REPLIES = r'''
static unsigned long stale;
static int sends;
static int nss_if_tx_msg(void *ctx, struct nss_if_msg *msg)
{
    assert(msg_response.sem.held && !msg_response.lock && msg_response.cond);
    if (++sends == 1) {
        stale = msg->cm.app_data;
        return NSS_TX_SUCCESS; /* no reply */
    }
    if (sends == 3)
        return -EIO;
    assert(msg->cm.app_data != stale);
    msg->cm.response = NSS_CMN_RESPONSE_ACK;
    nss_ifb_wake_up_cb((void *)stale, msg);
    assert(msg_response.cond);
    msg->cm.response = sends == 2 ? NACK : NSS_CMN_RESPONSE_ACK;
    nss_ifb_wake_up_cb((void *)msg->cm.app_data, msg);
    assert(!msg_response.cond);
    msg->cm.response = NACK;
    nss_ifb_wake_up_cb((void *)msg->cm.app_data, msg);
    return NSS_TX_SUCCESS;
}
'''

CLOCK = r'''
#define NSS_CORE_STATE_INITIALIZED 1
#define IS_ERR_OR_NULL(p) (!(p))
#define clk_get_rate(p) (*(p))
#define mutex_lock spin_lock_bh
#define mutex_unlock spin_unlock_bh
#define dev_warn(...) ((void)0)
typedef uint32_t u32;
typedef int nss_tx_status_t;
struct nss_ctx_instance { int state; };
static struct { int wq_lock; } nss_top_main;
static struct { bool initialized; } nss_runtime_samples;
static struct { u32 current_freq; int auto_scale; } nss_cmd_buf;
static u32 rate_hz = 1000000000, *nss_core0_clk = &rate_hz;
static int sleeps, messages, fail_at;
static void msleep(int delay)
{
    assert(delay == 100 && !nss_top_main.wq_lock);
    sleeps++;
}
static int nss_freq_change(struct nss_ctx_instance *ctx, u32 rate, bool stats, int end)
{
    assert(ctx->state == NSS_CORE_STATE_INITIALIZED && nss_top_main.wq_lock);
    assert(rate == rate_hz && stats);
    messages++;
    if (messages == 1)
        assert(!end);
    return messages == fail_at || fail_at < 0 ? -EIO : NSS_TX_SUCCESS;
}
'''

CHECKS = r'''
static void check_clock(int ready, int failure, int tx, int delays)
{
    struct nss_ctx_instance ctx = { .state = ready };
    sleeps = messages = 0;
    fail_at = failure;
    boot(&ctx);
    assert(messages == tx && sleeps == delays && !nss_top_main.wq_lock);
}

int main(void)
{
    assert(nss_ifb_config_msg_tx_sync(NULL, 1, NSS_IFB_SET_IGS_NODE, NULL) < 0);
    assert(nss_ifb_config_msg_tx_sync(NULL, 1, NSS_IFB_SET_NEXTHOP, NULL) < 0);
    assert(nss_ifb_config_msg_tx_sync(NULL, 1, NSS_IFB_SET_NEXTHOP, NULL) < 0);
    assert(!nss_ifb_config_msg_tx_sync(NULL, 1, NSS_IFB_SET_IGS_NODE, NULL));
    assert(!msg_response.sem.held && !msg_response.lock && msg_response.wq == 2);
    puts("PASS: IGS timeout, stale ACK, NACK, send failure, fast and duplicate replies");

    check_clock(0, 0, 0, 2);
    check_clock(1, 0, 2, 0);
    check_clock(1, 1, 3, 1);
    check_clock(1, 2, 4, 1);
    check_clock(1, -1, 3, 2);
    rate_hz = 0;
    check_clock(1, 0, 0, 2);
    puts("PASS: IPQ50xx bounded clock retries, early exit and unavailable clock");
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--clients-dir', type=Path, required=True)
    parser.add_argument('--driver-dir', type=Path, required=True)
    args = parser.parse_args()
    ifb = (args.clients_dir / 'nss_qdisc/igs/nss_ifb.c').read_text()
    hal = (args.driver_dir / 'nss_hal/nss_hal.c').read_text()
    pvt = (args.driver_dir / 'nss_hal/ipq50xx/nss_hal_pvt.c').read_text()
    start = ifb.index('static struct nss_ifb_msg_response {')
    end = ifb.index('} msg_response;', start) + len('} msg_response;')
    boot = hal.split('nss_bootwait();\n#ifdef NSS_HAL_IPQ50XX_SUPPORT', 1)[1].split('#endif', 1)[0]
    source = '\n'.join((MOCK, ifb[start:end], extract_function(ifb, 'nss_ifb_wake_up_cb'),
                        REPLIES, extract_function(ifb, 'nss_ifb_config_msg_tx_sync'),
                        CLOCK, extract_function(pvt, 'nss_hal_ipq50xx_sync_clock'),
                        'static void boot(struct nss_ctx_instance *nss_ctx)', boot, CHECKS))
    with tempfile.TemporaryDirectory(prefix='qosmio-sync-') as tmp:
        binary = Path(tmp) / 'check'
        subprocess.run(['cc', '-std=gnu11', '-Wall', '-Werror', '-x', 'c', '-',
                        '-o', str(binary)], input=source, text=True, check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
