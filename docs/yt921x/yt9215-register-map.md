# YT9215 Register Map (CR881x Baseline, Unified)

## Scope
This document is the canonical, deduplicated register map for CR881x.

- Purpose: one place for `symbol/address -> stock value -> usage -> value semantics`.
- Deep probe history and raw trial logs stay in:
  - `docs/yt921x/yt9215-register-map-changelog.md`
  - `docs/yt921x/live/*`

## Conventions
- `Stock value`: baseline read in stable runtime on CR881x (if available).
- `dynamic / see probes`: depends on bridge/VLAN/conduit/runtime state.
- `offset only`: value is an offset under a base register (not an absolute MMIO).
- Confidence:
  - `High`: symbol + behavior + live reads align.
  - `Medium`: symbol aligns, some behavior still inferred.
  - `Low`: only positional/probe hint.

## Coverage Gaps (Undocumented / Missing Semantics)
- Canonical unresolved blocks are kept in the unified table as `UNKNOWN_*` rows.
- Current unresolved rows:
  - `UNKNOWN_1802C0_180308`
  - `UNKNOWN_18030C_180334` (writable island, semantics not deterministic yet)
  - `UNKNOWN_180338_180388`
  - `UNKNOWN_18051C_18053C`
  - `UNKNOWN_1805D4_18068C`
  - `UNKNOWN_1806B8`
  - `UNKNOWN_355000_355028`
- Additional discovered-but-not-fully-mapped addresses are tracked in:
  - `docs/yt921x/yt9215-discovered-register-inventory-2026-03-16.md`
- Rule for promotion from unknown to named:
  - require repeatable write/read behavior plus dataplane/control-plane evidence.

## Port Identity (CR881x)
| Port | Role |
|---|---|
| `p0` | `lan1` |
| `p1` | `lan2` |
| `p2` | `lan3` |
| `p3` | `wan` |
| `p4` | `cpu2` (`eth0`, secondary conduit) |
| `p8` | `cpu1` (`eth1`, primary conduit) |
| `p10` | internal `mcu` |

## Special Values And Bit Semantics
| Value / bits | Meaning |
|---|---|
| `0xdeadbeef` | gated/unmapped read window (no decoded function yet) |
| `0xdeaddead` | hazardous global state observed during unsafe `YT921X_FUNC` bit-5 probe |
| `0x000007ff` | 11-bit all-port mask (`p0..p10`) |
| `0x0000003f` | 6-bit local mask pattern seen in unknown matrix block |
| `YT921X_PORTn_ISOLATION` | negative logic: bit `1` = block `src->dst`, bit `0` = allow |
| `YT921X_PORTn_VLAN_CTRL` | `PVID = (reg >> 6) & 0xFFF` |
| `YT921X_VLANn_CTRL(v)` stride | `0x188000 + 8 * VID`; word0 membership, word1 egress-untag |
| `YT921X_ACT_UNK_ACTn(port,x)` | `x=0` flood, `x=1` trap-to-CPU, `x=2` drop, `x=3` copy (unsafe in tag path) |
| `YT921X_CPU_COPY` | bit0 ext-CPU, bit1 int-CPU, bit2 force-int-port |
| `YT921X_FDB_RESULT` | bit15 `DONE`, bit14 `NOTFOUND`, bit13 `OVERWRITED`, bits11:0 index |

## Unified Register Table
| Symbol | Address/formula | Stock value | Usage / value meaning | Confidence |
|---|---|---|---|---|
| `YT921X_RST` | `0x80000` | dynamic / see probes | Global reset control (HW/SW bits). | Medium |
| `YT921X_FUNC` | `0x80004` | 0x0000080b | Global function control; baseline stable. Hazard: bit5 probe caused 0xdeaddead + management collapse. | High |
| `YT921X_CHIP_ID` | `0x80008` | 0x90020001 | Chip identifier register. | High |
| `YT921X_EXT_CPU_PORT` | `0x8000c` | 0x0000c008 | Select tagged CPU conduit. 0x0000c008 => p8; 0x0000c004 => p4. | High |
| `YT921X_CPU_TAG_TPID` | `0x80010` | 0x00009988 | CPU-tag TPID register; default 0x9988. | High |
| `YT921X_PVID_SEL` | `0x80014` | 0x00000000 | Global PVID select path; low bits latch, no gate-unlock effect found. | High |
| `UNKNOWN_80040` | `0x80040` | dynamic / see probes | Core control word present in live inventory and stock table decode (`tbl id 0x05`); semantics unknown. | Low |
| `UNKNOWN_80044` | `0x80044` | dynamic / see probes | Core control word present in live inventory and stock table decode (`tbl id 0x06`); semantics unknown. | Low |
| `YT921X_SYS_CLK` | `0x0e0040` | dynamic / see probes | System clock selector used by meter/shaper conversion logic (`YT921X_SYS_CLK_SEL_M`). | Medium |
| `YT921X_SERDES_CTRL` | `0x80028` | 0x00000041 | Header-defined register/formula; behavior not yet fully profiled. | Medium |
| `YT921X_IO_LEVEL` | `0x80030` | dynamic / see probes | Pad IO voltage level control. | Medium |
| `YT921X_MAC_ADDR_HI2` | `0x80080` | dynamic / see probes | Global MAC address registers. | Medium |
| `YT921X_MAC_ADDR_LO4` | `0x80084` | dynamic / see probes | Global MAC address registers. | Medium |
| `YT921X_SERDESn(port)` | `(0x8008c + 4 * ((port) - 8))` | dynamic / see probes | Serdes lane mode and forced-link/speed/pause controls. | Medium |
| `YT921X_PORTn_CTRL(port)` | `(0x80100 + 4 * (port))` | dynamic / see probes | Per-port admin MAC control (link/duplex/pause/speed bits). | Medium |
| `YT921X_PORTn_STATUS(port)` | `(0x80200 + 4 * (port))` | dynamic / see probes | Per-port runtime link/MAC status. | Medium |
| `YT921X_PON_STRAP_FUNC` | `0x80320` | dynamic / see probes | Power-on strap function/value/capture registers. | Medium |
| `YT921X_PON_STRAP_VAL` | `0x80324` | dynamic / see probes | Power-on strap function/value/capture registers. | Medium |
| `YT921X_PON_STRAP_CAP` | `0x80328` | dynamic / see probes | Power-on strap function/value/capture registers. | Medium |
| `YT921X_MDIO_POLLINGn(port)` | `(0x80364 + 4 * ((port) - 8))` | dynamic (p8=0x1a, p9=0x12 sample) | Serdes polling summary (link/duplex/speed code fields). | Medium |
| `UNKNOWN_80380` | `0x80380` | dynamic / see probes | Core/serdes-adjacent control word present in live inventory (`tbl id 0x12`); semantics unknown. | Low |
| `UNKNOWN_80384` | `0x80384` | dynamic / see probes | Core/serdes-adjacent control word present in live inventory (`tbl id 0x13`); semantics unknown. | Low |
| `YT921X_SENSOR` | `0x8036c` | dynamic / see probes | Sensor control register (`bit18` temp enable). Driver enables it only when DT property `motorcomm,temp-sensor-supported` (or `temp-sensor-supported`) is present. | Medium |
| `YT921X_TEMP` | `0x80374` | dynamic / see probes | Sensor/temperature path registers. | Medium |
| `YT921X_CHIP_MODE` | `0x80388` | 0x00000002 | Chip mode profile selection/readback. | Medium |
| `YT921X_XMII_CTRL` | `0x80394` | 0x00000000 | XMII global/per-port mode and delay control. | Medium |
| `YT921X_XMIIn(port)` | `(0x80400 + 8 * ((port) - 8))` | dynamic / see probes | XMII global/per-port mode and delay control. | Medium |
| `YT921X_MACn_FRAME(port)` | `(0x81008 + 0x1000 * (port))` | dynamic / see probes | Per-port max frame-size control field. | Medium |
| `YT921X_EEEn_VAL(port)` | `(0xa0000 + 0x40 * (port))` | dynamic / see probes | EEE per-port/global controls. | Medium |
| `YT921X_EEE_CTRL` | `0xb0000` | dynamic / see probes | EEE per-port/global controls. | Medium |
| `YT921X_MIB_CTRL` | `0xc0004` | 0x00000001 | MIB control: bit30 clean, bits6:3 port-id, bit1 one-port op, bit0 all-port op. | High |
| `YT921X_MIBn_DATA0(port)` | `(0xc0100 + 0x100 * (port))` | dynamic / see probes | Base of per-port MIB data window; use offsets below. | Medium |
| `YT921X_MIB_DATA_RX_BROADCAST` | `0x00` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_PAUSE` | `0x04` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_MULTICAST` | `0x08` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_CRC_ERR` | `0x0c` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_ALIGN_ERR` | `0x10` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_UNDERSIZE_ERR` | `0x14` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_FRAG_ERR` | `0x18` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_PKT_SZ_64` | `0x1c` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_PKT_SZ_65_TO_127` | `0x20` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_PKT_SZ_128_TO_255` | `0x24` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_PKT_SZ_256_TO_511` | `0x28` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_PKT_SZ_512_TO_1023` | `0x2c` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_PKT_SZ_1024_TO_1518` | `0x30` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_PKT_SZ_1519_TO_MAX` | `0x34` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_GOOD_BYTES` | `0x3c` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_BAD_BYTES` | `0x44` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_OVERSIZE_ERR` | `0x4c` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_DROPPED` | `0x50` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_BROADCAST` | `0x54` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_PAUSE` | `0x58` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_MULTICAST` | `0x5c` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_UNDERSIZE_ERR` | `0x60` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_PKT_SZ_64` | `0x64` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_PKT_SZ_65_TO_127` | `0x68` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_PKT_SZ_128_TO_255` | `0x6c` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_PKT_SZ_256_TO_511` | `0x70` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_PKT_SZ_512_TO_1023` | `0x74` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_PKT_SZ_1024_TO_1518` | `0x78` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_PKT_SZ_1519_TO_MAX` | `0x7c` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_GOOD_BYTES` | `0x84` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_COLLISION` | `0x8c` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_EXCESSIVE_COLLISION` | `0x90` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_MULTIPLE_COLLISION` | `0x94` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_SINGLE_COLLISION` | `0x98` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_PKT` | `0x9c` | offset only / live cross-checked | Driver raw TX-packet counter. Vendor `fal_tiger_stat_mib_port_get()` synthesizes `TX_OK_PKT` from TX size buckets `0x64..0x7c`; use that sum for independent total-TX accounting. Raw `+0x9c` matched the sum in a 64-ping CR881x check on 2026-11-10. | High |
| `YT921X_MIB_DATA_TX_DEFERRED` | `0xa0` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_LATE_COLLISION` | `0xa4` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_RX_OAM` | `0xa8` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_MIB_DATA_TX_OAM` | `0xac` | offset only | MIB counter offset under YT921X_MIBn_DATA0(port). | High |
| `YT921X_LED_GLB_CTRL` | `0x000d0000` | stock-path reverse mapped | LED global control from `fal_tiger_led_*`: mode `[1:0]` (parallel/serial), loop-detect blink-rate `[20:19]`, config-done bit `21`. | Medium |
| `YT921X_LED_CTRL_0_BASE` | `0x000d0004` | stock-path reverse mapped | LED action table base for LED0 (`addr = base + 4 * macid`). | Medium |
| `YT921X_LED_CTRL_1_BASE` | `0x000d0040` | stock-path reverse mapped | LED action/blink table base for LED1 (`addr = base + 4 * macid`). | Medium |
| `YT921X_LED_CTRL_2_BASE` | `0x000d0080` | stock-path reverse mapped | LED force-mode/rate table base for LED2 (`addr = base + 4 * macid`). | Medium |
| `YT921X_LED_SERIAL_CTRL` | `0x000d0100` | stock-path reverse mapped | Serial LED control: active mode + pin count selection. | Medium |
| `YT921X_LED_PAR_OUTPUT_CTRL` | `0x000d01c4` | stock-path reverse mapped | Parallel LED output-port mask control (stock uses `0x3ff` for full parallel output). | Medium |
| `YT921X_LED_PAR_POS_INVERT_CTRL` | `0x000d01c8` | stock-path reverse mapped | Parallel LED polarity/invert control. | Medium |
| `YT921X_EDATA_CTRL` | `0xe0000` | dynamic / see probes | EDATA command/data path for extended data operations. | Medium |
| `YT921X_EDATA_DATA` | `0xe0004` | 0x00000003 (sample) | EDATA command/data path for extended data operations. | Medium |
| `YT921X_EXT_MBUS_OP` | `0x6a000` | dynamic / see probes | MBUS op trigger (start bit). | Medium |
| `YT921X_INT_MBUS_OP` | `0xf0000` | dynamic / see probes | MBUS op trigger (start bit). | Medium |
| `YT921X_EXT_MBUS_CTRL` | `0x6a004` | dynamic (0x00000900 sample) | MBUS command fields (port/reg/type/op). | Medium |
| `YT921X_INT_MBUS_CTRL` | `0xf0004` | dynamic (0x006a0908 sample) | MBUS command fields (port/reg/type/op). | Medium |
| `YT921X_EXT_MBUS_DOUT` | `0x6a008` | dynamic / see probes | MBUS write-data register. | Medium |
| `YT921X_INT_MBUS_DOUT` | `0xf0008` | dynamic / see probes | MBUS write-data register. | Medium |
| `YT921X_EXT_MBUS_DIN` | `0x6a00c` | dynamic / see probes | MBUS read-data register. | Medium |
| `YT921X_INT_MBUS_DIN` | `0xf000c` | dynamic / see probes | MBUS read-data register. | Medium |
| `YT921X_PORTn_EGR(port)` | `(0x100000 + 4 * (port))` | dynamic / see probes | Per-port egress control (shared with stock `tbl 0xd9` QoS remark port-control bits in current reverse). | Medium |
| `YT921X_TPID_EGRn(x)` | `(0x100300 + 4 * (x))` | dynamic / see probes | Egress TPID profile table. | Medium |
| `YT921X_IPM_DSCPn(n)` | `(0x180000 + 4 * (n))` | dynamic / see probes | DSCP to internal-priority map table. | Medium |
| `YT921X_IPM_PCPn(map, dei, pcp)` | `(0x180100 + 4 * (16 * (map) + 8 * (dei) + (pcp)))` | dynamic / see probes | PCP/DEI to internal-priority map table. | Medium |
| `YT921X_PORTn_QOS(port)` | `(0x180180 + 4 * (port))` | dynamic / see probes | Per-port QoS source-selection + default priority enable. | Medium |
| `YT921X_PORTn_PRIO_ORD(port)` | `(0x180200 + 4 * (port))` | dynamic / see probes | Per-port application priority order selection. | Medium |
| `YT921X_VLAN_IGR_FILTER` | `0x180280` | dynamic (0x0/0x7 in 3-LAN profile) | Ingress VLAN filter enable mask. 0x0 off; 0x7 enables p0..p2 in current 3-LAN profile. | High |
| `YT921X_CTRLPKT_ARP_ACT` | `0x00180284` | `0x00000000` | Control-packet ARP action table (`tbl id 0x74`); stock API-backed and now driver debug-wired via `ctrlpkt show/set arp`. | High |
| `YT921X_CTRLPKT_ND_ACT` | `0x00180288` | `0x00000000` | Control-packet ND action table (`tbl id 0x75`); stock API-backed and now driver debug-wired via `ctrlpkt show/set nd`. | High |
| `YT921X_CTRLPKT_LLDP_EEE_ACT` | `0x0018028c` | `0x000007ff` | Control-packet LLDP-EEE action table (`tbl id 0x76`); stock API-backed and now driver debug-wired via `ctrlpkt show/set lldp_eee`. | High |
| `YT921X_CTRLPKT_LLDP_ACT` | `0x00180290` | `0x00000000` | Control-packet LLDP action table (`tbl id 0x77`); stock API-backed and now driver debug-wired via `ctrlpkt show/set lldp`. | High |
| `YT921X_PORTn_ISOLATION(port)` | `(0x180294 + 4 * (port))` | dynamic / see probes | Directional block mask (negative logic): bit d=1 blocks src->dst d, bit d=0 allows. | High |
| `YT921X_STPn(n)` | `(0x18038c + 4 * (n))` | dynamic / see probes | STP state word per instance. STP0 is active runtime bank. | High |
| `YT921X_PORTn_LEARN(port)` | `(0x1803d0 + 4 * (port))` | dynamic / see probes | Per-port learning policy and limits. | High |
| `YT921X_AGEING` | `0x180440` | 0x0000003c | FDB aging interval register. | High |
| `YT921X_FDB_IN0` | `0x180454` | dynamic (0xccd84354 sample) | FDB input word0 (MAC high bits / key payload for add/del/get). | Medium |
| `YT921X_FDB_IN1` | `0x180458` | dynamic (0x70011c7a sample) | FDB input word1 (status bits + FID/VID `[27:16]` + MAC low bits). | Medium |
| `YT921X_FDB_IN2` | `0x18045c` | dynamic (0x04000000 sample) | FDB input word2 (egress mask/copy/prio/new-VID fields for command payload). | Medium |
| `YT921X_FDB_OP` | `0x180460` | dynamic / see probes | FDB command register: op `[3:1]` (add/del/get/flush), start bit0, index/mode/flush selectors. | High |
| `YT921X_FDB_RESULT` | `0x180464` | dynamic (0x00008f05 sample) | FDB result: bit15 DONE, bit14 NOTFOUND, bit13 OVERWRITED, index `[11:0]` (sample index `0x0f05`). | High |
| `YT921X_L2_PORT_LEARNLIMIT_CNT` | `0x00180404` | stock-path only | L2 per-port learn-limit counter/control table (`tbl id 0x7f`). | Medium |
| `YT921X_L2_SYSTEM_LEARNLIMIT` | `0x00180438` | stock-path only | L2 system learn-limit table (`tbl id 0x80`). | Medium |
| `YT921X_L2_FDB_UCAST_CNT` | `0x0018043c` | stock-path only | L2 unicast FDB counter table (`tbl id 0x81`). | Medium |
| `YT921X_L2_FDB_AGING_PORT_EN` | `0x00180448` | stock-path only | L2 per-port FDB aging enable table (`tbl id 0x83`). | Medium |
| `YT921X_MCAST_STATIC_ROUTER_PORT` | `0x00180468` | stock-path only | Static multicast router-port control (`tbl id 0x89`), port-mask field macro `YT921X_MCAST_STATIC_ROUTER_PORT_M`. | Medium |
| `YT921X_MCAST_DYNAMIC_ROUTER_PORT` | `0x0018046c` | stock-path only | Dynamic multicast router-port aging/allow control (`tbl id 0x8a`), allow-mask field macro `YT921X_MCAST_DYNAMIC_ROUTER_PORT_ALLOW_M`. | Medium |
| `YT921X_MCAST_ROUTER_PORT_AGE_A` | `0x00180474` | stock-path only | Dynamic router-port aging profile A (`tbl id 0x8c`). | Medium |
| `YT921X_MCAST_ROUTER_PORT_AGE_B` | `0x00180478` | stock-path only | Dynamic router-port aging profile B (`tbl id 0x8d`). | Medium |
| `YT921X_MCAST_FWD_POLICY` | `0x0018047c` | stock-path only | Global multicast/IGMP/MLD policy (`tbl id 0x8e`): `YT921X_MCAST_FWD_POLICY_REPORT_LEAVE_ROUTER_FWD_CTRL` (bit11), `YT921X_MCAST_FWD_POLICY_REPORT_LEAVE_FWD` (bit10), `YT921X_MCAST_FWD_POLICY_IGMP_FORCE_ROUTER_DST` (bit9), `YT921X_MCAST_FWD_POLICY_MLD_OPMODE_M` (`[8:7]`), `YT921X_MCAST_FWD_POLICY_IGMP_OPMODE_M` (`[6:5]`), `YT921X_MCAST_FWD_POLICY_FAST_LEAVE` (bit4), bypass bits `YT921X_MCAST_FWD_POLICY_BYPASS_IPV6_00XX`/`_224_0_0_X`/`_224_0_1_X`/`_239_255_255_X` (`[3:0]`). | High |
| `YT921X_MCAST_PORT_POLICY` / `YT921X_MCAST_PORT_POLICYn(port)` | `0x00180480` | stock-path only | Per-port multicast policy (`tbl id 0x8f`): `YT921X_MCAST_PORT_POLICY_BYPASS_FLOW_METER` (bit7), `YT921X_MCAST_PORT_POLICY_BYPASS_PORT_METER` (bit6), `YT921X_MCAST_PORT_POLICY_BYPASS_STORM` (bit5), `YT921X_MCAST_PORT_POLICY_LEAVE_ALLOW` (bit4), `YT921X_MCAST_PORT_POLICY_REPORT_ALLOW` (bit3), `YT921X_MCAST_PORT_POLICY_QUERY_ALLOW` (bit2), `YT921X_MCAST_PORT_POLICY_VLAN_LEAKY` (bit1), `YT921X_MCAST_PORT_POLICY_IGMP_BYPASS_ISO` (bit0). | High |
| `YT921X_MCAST_DYNAMIC_ROUTER_PORT_STAT` | `0x001804bc` | stock-path only | Dynamic multicast router-port state (`tbl id 0x93`). | Medium |
| `YT921X_FDB_OUT0` | `0x1804b0` | dynamic / see probes | Header-defined register/formula; behavior not yet fully profiled. | Medium |
| `YT921X_FDB_OUT1` | `0x1804b4` | dynamic / see probes | FDB payload word1: status + FID/VID + MAC low bits. | Medium |
| `YT921X_FDB_OUT2` | `0x1804b8` | dynamic / see probes | FDB payload word2: egress mask/copy-to-cpu/priority/new-VID fields. | Medium |
| `YT921X_MCAST_LEARNLIMIT` | `0x00180500` | stock-path only | Multicast learn-limit controls (`tbl id 0x96`): enable + max groups. | Medium |
| `YT921X_L2_FDB_MCAST_CNT` | `0x00180504` | stock-path only | L2 multicast FDB counter table (`tbl id 0x97`). | Medium |
| `YT921X_FILTER_UNK_UCAST` | `0x180508` | dynamic / see probes | Unknown-unicast destination-port mask (`[10:0]` => p0..p10). | Medium |
| `YT921X_FILTER_UNK_MCAST` | `0x18050c` | dynamic / see probes | Unknown-multicast destination-port mask (`[10:0]` => p0..p10). | Medium |
| `YT921X_FILTER_MCAST` | `0x180510` | 0x00000400 (safe baseline) | Multicast flood/filter mask. 0x400 safe baseline; 0x7ff correlated with blackhole in bad runtime. | High |
| `YT921X_FILTER_BCAST` | `0x180514` | 0x00000400 (safe baseline) | Broadcast flood/filter mask. 0x400 safe baseline; 0x7ff correlated with blackhole in bad runtime. | High |
| `YT921X_VLAN_IGR_TRANSPARENT` | `0x00180518` | stock-path reverse mapped | Ingress-VLAN transparent control (`tbl id 0x9c`) from stock `fal_tiger_vlan_ingrTransparent_set` path. | Medium |
| `YT921X_VLAN_EGR_FILTER` | `0x180598` | dynamic / see probes | Per-port VLAN egress filter enable mask. | Medium |
| `YT921X_MCAST_IPMC_BYPASS_ISO` | `0x001805a4` | stock-path only | IP multicast bypass-port-isolation control (`tbl id 0xa0`). | Medium |
| `YT921X_LAG_GROUPn(n)` | `(0x1805a8 + 4 * (n))` | dynamic / see probes | LAG group member-port mask and member count. | Medium |
| `YT921X_LAG_MEMBERnm(n, m)` | `(0x1805b0 + 4 * (4 * (n) + (m)))` | dynamic / see probes | LAG member slot to physical port mapping. | Medium |
| `YT921X_LAG_LEARNLIMIT` | `0x00180808` | stock-path only | LAG learn-limit control table (`tbl id 0xaf`). | Medium |
| `YT921X_CPU_COPY` | `0x180690` | 0x00000001 | CPU copy policy: bit0 copy to ext CPU, bit1 to int CPU, bit2 force-int-port path. | Medium |
| `YT921X_PORT_CASCADE_CTRL` | `0x001806b4` | stock-path reverse mapped | Port cascade/uplink behavior control (`tbl id 0xa8`) seen in stock `fal_tiger_port_cascade_set` path. | Medium |
| `YT921X_MCAST_ROUTER_PORT_AGE_C` | `0x001806bc` | stock-path only | Extended dynamic-routerport aging control (`tbl id 0xaa`). | Medium |
| `YT921X_MCAST_VLAN_TABLE` | `0x00180700` | stock-path only | Multicast VLAN (MVR-like) add/get/del table (`tbl id 0xab`). | Medium |
| `YT921X_RMA_CTRLn(n)` | `(0x1805d0 + 4 * (n))` | stock-path only | Reserved-multicast action/bypass control table (`tbl id 0xa3`) used by `fal_tiger_rma_action_*` and bypass policy calls. | Medium |
| `YT921X_ACT_UNK_UCAST` | `0x180734` | 0x00020000 | Per-port unknown-ucast action in 2-bit fields: `00` flood, `01` trap, `10` drop, `11` copy (unsafe). | Medium |
| `YT921X_ACT_UNK_MCAST` | `0x180738` | 0x00420000 | Per-port unknown-mcast action in 2-bit fields; bit22/bit23 are bypass-drop controls for IGMP/RMA classes. | Medium |
| `YT921X_FDB_HW_FLUSH` | `0x180958` | dynamic / see probes | HW FDB flush policy; bit0 enables auto flush on link-down. | Medium |
| `YT921X_VLANn_CTRL(vlan)` | `(0x188000 + 8 * (vlan))` | dynamic / see probes | VTU entry base (8 bytes/VID): member ports `[17:7]`, FID `[34:23]`, untag ports `[50:40]`, plus STP/prio/learn controls. | High |
| `YT921X_TPID_IGRn(x)` | `(0x210000 + 4 * (x))` | dynamic / see probes | Ingress TPID profile table. | Medium |
| `YT921X_PORTn_IGR_TPID(port)` | `(0x210010 + 4 * (port))` | dynamic / see probes | Per-port ingress TPID selector mask. | Medium |
| `YT921X_VLAN_IGR_TRANS_CTRL` | `0x002100e0` | stock-path only | Ingress VLAN translation control/lookup path (`tbl id 0x20`). | Medium |
| `YT921X_LAG_HASH` | `0x210090` | dynamic / see probes | Global LAG hash key-select bits (MAC/IP/L4/src-port). | Medium |
| `YT921X_UDFn_CTRL(n)` | `(0x210094 + 4 * n)` | dynamic / acl-udf-mapped | ACL UDF selector control table used by current ACL UDF path. Field offsets: type `[8:7]` (`ETH/L3/L4`), byte offset `[6:0]`. | High |
| `YT921X_PORTn_VLAN_CTRL(port)` | `(0x230010 + 4 * (port))` | dynamic / see probes | Per-port default VLAN control. PVID = (value >> 6) & 0xFFF. | High |
| `YT921X_PORTn_VLAN_CTRL1(port)` | `(0x230080 + 4 * (port))` | 0x00000000 (sampled) | VLAN range/drop control: range-en bit8, profile `[7:4]`, drop tagged/untagged bits for C/S-VLAN at `[3:0]`. | High |
| `YT921X_VLAN_TRANS_UNTAG_PVID_IGNORE` | `0x00230108` | stock-path only | VLAN translation untag-PVID-ignore control (`tbl id 0x2f`). | Medium |
| `YT921X_VLAN_TRANS_RANGE_PROFILE` | `0x00230200` | stock-path only | VLAN translation range-profile table (`tbl id 0x30`). | Medium |
| `YT921X_VLAN_IGR_TRANS_TABLE0` | `0x00230400` | stock-path only | Ingress VLAN translation table bank0 (`tbl id 0x32`). | Medium |
| `YT921X_VLAN_IGR_TRANS_TABLE1` | `0x00230600` | stock-path only | Ingress VLAN translation table bank1 (`tbl id 0x33`). | Medium |
| `YT921X_LOOP_DETECT_TOP_CTRL` | `0x00080230` | stock-path only | Stock loop-detect control table (`tbl id 0x0d`). Decoded fields: `f5=1@18` enable, `f6=16@2` TPID, `f8=1@0` generate-way, `f4/f3/f2` unit-id slices. | Medium |
| `YT921X_LOOP_DETECT_ACT_CTRL` | `0x00080320` | stock-path/debugfs path | Loop-detect action/control table (`tbl id 0x0e`) exposed in debug table map. Semantics are not fully decoded. | Medium |
| `YT921X_LOOP_DETECT_FLAG` | `0x00080324` | stock-path/debugfs path | Loop-detect status/flag table (`tbl id 0x0f`) exposed in debug table map. Semantics are not fully decoded. | Medium |
| `YT921X_LOOP_DETECT_TIMER` | `0x00080328` | stock-path/debugfs path | Loop-detect timer table (`tbl id 0x10`) exposed in debug table map. Semantics are not fully decoded. | Medium |
| `YT921X_WOL_CTRL` | `0x0021011c` | stock-path only | WoL control table (`tbl id 0x2a`, confirmed by `fal_tiger_wol_*` disassembly). Field usage: `f1` = WoL enable (`wol_ctrl_set/get`), `f0` = WoL EtherType (`wol_ethertype_set/get`). | High |
| `YT921X_ACL_RULE_CTRL` | `0x00201000` | stock-path only | ACL rule control block (`tbl id 0x34`) used by stock ACL create/update path. | Medium |
| `YT921X_ACL_PORT_CTRL` | `0x00202000` | stock-path only | ACL per-port enable block (`tbl id 0x35`) used by `fal_tiger_acl_port_en_{set,get}`. | Medium |
| `YT921X_ACL_BLOCK_CTRL` | `0x00202004` | stock-path only | ACL block command/control block (`tbl id 0x36`) used in stock ACL rule programming flow. | Medium |
| `YT921X_ACL_RULE_DATA` / `YT921X_ACLn_ENTRY(blk)` | `0x00203000` | stock-path only | ACL rule key/mask/action data block (`tbl id 0x37`) used by stock ACL create/delete paths. | Medium |
| `YT921X_ACLn_ACT(n)` | `(0x1c0000 + 0x10 * (n))` | driver-wired | ACL action SRAM base used by current tc flower action programming path. | High |
| `YT921X_ACLn_KEYm(blk, off)` | `(0x204000 + 0x200 * (off) + 8 * (blk))` | driver-wired | ACL key SRAM matrix (`off=0..7`) used by current ACL key programming flow. | High |
| `YT921X_ACLn_MASKm(blk, off)` | `(0x205000 + 0x200 * (off) + 8 * (blk))` | driver-wired | ACL mask SRAM matrix (`off=0..7`) used by current ACL mask programming flow. | High |
| `YT921X_DOT1X_PORT_BASED` | `0x0018059c` | stock-path only | 802.1X port-based enable/auth status control (`tbl id 0x9e`) used by stock `fal_tiger_dot1x_portBased*`. | Medium |
| `YT921X_DOT1X_BYPASS_CTRL` | `0x001805a0` | stock-path only | 802.1X direction + tx/rx bypass control (`tbl id 0x9f`) used by stock `fal_tiger_dot1x_*_bypass*` and direction/auth orchestration. | Medium |
| `YT921X_ACL_UNMATCH_PERMIT` | `0x001806a0` | stock-path only | ACL unmatched-permit policy (`tbl id 0xa5`) used by `fal_tiger_acl_unmatch_permit_en_{set,get}`. | Medium |
| `YT921X_STORM_RATE_IO` | `0x00220100` | stock-path only | Stock storm table (`tbl id 0xc6`) used by `fal_tiger_storm_ctrl_rate_set/get` as rate/timeslot input side. | Medium |
| `YT921X_STORM_MC_TYPE_CTRL` | `0x00220140` | stock-path only | Stock storm multicast-type mask table (`tbl id 0xc9`), decoded `11@0` port/type mask field. | Medium |
| `YT921X_STORM_CONFIG` | `0x00220200` | stock-path only | Stock storm global config (`tbl id 0xcc`), decoded fields: `f4=bit0` enable, `f3=bit1` mode, `f2=bit2` include-gap, plus rate fields `f1=10@3`, `f0=19@13`. | Medium |
| `UNKNOWN_220400` | `0x00220400` | stock-path only / live-readable | Stock table `0xcd`, between storm and ingress meter blocks; live CR881x reads show a 33-word readable window (`0x220400..0x220480`) that was all-zero in an idle runtime, but semantics remain unknown. | Low |
| `YT921X_RATE_IGR_BW_CTRL` | `0x00220104` | dynamic / policer-mapped | Ingress-meter timeslot table (`tbl id 0xc7`), decoded `field0=12@w0:0` (`meter_timeslot`); driver alias macro: `YT921X_METER_SLOT`; used by current `port_policer` path. | High |
| `YT921X_RATE_IGR_BW_ENABLE` | `0x00220108` | dynamic / policer-mapped | Ingress-meter per-port control (`tbl id 0xc8`): `field0=bit4` enable, `field1=[3:0]` meter-id. Live path notes: ingress port policer binds via this meter-id but profile is taken from `0xce` upper bank (`meter_id + 64`). | High |
| `YT921X_RATE_METER_CONFIG` | `0x00220800` | dynamic / policer-mapped | Ingress-meter config base (`tbl id 0xce`), 3-word entries with decoded CIR/CBS/token/mode fields; ingress port-policer uses upper bank entries (`index >= 64`). | High |
| `YT921X_RATE_METER_CONFIGn(n)` | `(0x220800 + 0x10 * n)` | dynamic / policer-mapped | Meter entry stride (`0x10` per meter id). Driver alias macro: `YT921X_METERn_CTRL(n)`. Word0/1/2 fields decoded in stock field map. Older ingress port-policer path uses upper-bank entries (`n = meter_id + 64`), while current ACL police offload also programs this block directly and, on live CR881x, a tested ACL police rule populated entry `n = 0` with nonzero values that cleared again on rule delete. | High |
| `UNKNOWN_INGRESS_COUNTER_BANK` | `0x00221000` | stock-path only / live-readable | Stock table `0xcf`, 8-byte stride with 75 entries, adjacent to ingress meter and ACL flow-stat blocks; likely accounting-related but not decoded. Live CR881x reads of the first entries were all-zero in an idle runtime. | Low |
| `YT921X_FLOWSTATn_STAT(n)` | `(0x221400 + 8 * n)` | stock-path only / mainline-evidenced / live-readable | ACL flow-stat counter block (`tbl id 0xd0`), 64 entries, 64-bit counter per slot; current mainline stats patch uses byte mode. Live CR881x reads showed the window present and readable, with sampled entries still zero in an idle runtime. | High |
| `YT921X_FLOWSTATn_CTRL(n)` | `(0x221c00 + 4 * n)` | stock-path only / mainline-evidenced / live-readable | ACL flow-stat control block (`tbl id 0xd1`), 64 entries; current driver uses enable + type=FLOW and selects byte-vs-packet interpretation via `PKT_MODE`. Default remains `PKT_MODE=0` (byte mode); optional packet mode is now a boot-time driver choice because the hardware counter is single-mode rather than simultaneous byte+packet. Live CR881x testing showed the same counter behaving as bytes in mode `0x8` and packets in mode `0xc`. | High |
| `YT921X_BUFFER_FLOW_CTRL_GLOBAL` | `0x002801D0` | driver-programmed / live-readable | Stock-derived YT9215S buffer/flow-control setup writes `0xC8`; confirmed live on CR881x on 2026-11-10. Vendor init also masks low 10 bits of four words at `+4*i`. Exact resource units remain unvalidated. | Medium |
| `YT921X_BUFFER_FLOW_CTRL_PORTn(n)` | `(0x00281000 + 8 * n)` | driver-programmed / live-readable | Driver reproduces Siflower setup for MAC rows 0..9: word0 `0x80402850`, word1 `0x26765` for row 4 and `0x26f1b` otherwise. Live row 8 is ordinary, not special. Vendor init modifies word0 bits `[8:0]` and packs a variable named `ceiling` into word0 `[31:29]` plus word1 `[7:0]`; units and remaining fields are not established. | Medium |
| `UNKNOWN_300000` | `0x00300000` | stock-path only / live-readable | Stock table `0xd2`, before queue-map and mirror QoS tables. Live CR881x reads show a precise 64-word window (`0x300000..0x3000fc`) with uniform `0x00000007` values, immediately followed by a gated boundary at `0x300100` and the known queue-map block at `0x300200`; likely QoS/global lookup state, semantics still unknown. | Medium |
| `YT921X_QOS_QUEUE_MAP_UCAST` | `0x00300200` | dynamic / mqprio-mapped | Queue map base (`tbl id 0xd3`): internal prio `0..7` to unicast qid (`3-bit` each slot). | High |
| `YT921X_QOS_QUEUE_MAP_MCAST` | `0x00300280` | dynamic / mqprio-mapped | Queue map base (`tbl id 0xd4`): internal prio `0..7` to multicast qid (`2-bit` each slot). | High |
| `YT921X_QOS_FLUSH_CFG` | `0x00300400` | dynamic / scheduler-flush | Global queue-flush command/status register (`tbl id 0xd7`). The request and queue ID form a command; this is not a per-port strict-priority bitmap. | High |
| `YT921X_QOS_FORCEAC_UCASTQUE_PORT_Q(port, q)` | `(0x00301000 + 0x40 * port + 8 * q)` | driver-programmed / live-readable | Unicast queue admission table. Driver writes word0/1 `0x40020`/`0` for MAC rows 0..9 and queues 0..7; live rows 2 and 8 match. Vendor per-queue forced-drop API uses word1 bit 26, which is clear here. Other threshold fields and units remain partial. | Medium |
| `YT921X_QOS_GROUPAC_GROUP(idx)` | `(0x00303000 + 4 * idx)` | driver-programmed subset / live-readable | Group admission table; old document name `YT921X_QOS_GROUPAC_PORT` overstated the index-to-port mapping. Vendor macro takes a group index. Stock-derived driver writes `0x78` at indices 0..3 and 8 (the latter from the `i == 5` branch), not index 5. Live values match; other sampled groups read `0x178`. Group membership and threshold units remain unvalidated. | Medium |
| `UNKNOWN_308000` | `0x00308000` | stock-path only / live-readable | Stock table `0xd8`, 132 entries, adjacent to queue-map and scheduler cluster; sampled live CR881x entries were zero in an idle runtime. | Low |
| `YT921X_QOS_SCHED_DWRR` | `0x00341000` | dynamic / ets-mapped (subset) | DWRR scheduler config (`tbl id 0xe6`), programmed by current ETS/mqprio scheduler path. | Medium |
| `YT921X_QOS_SCHED_DWRR_MODE0` | `0x00342000` | dynamic / ets-mapped (subset) | DWRR mode bank0 (`tbl id 0xe7`), used by current ETS/mqprio scheduler path. | Medium |
| `YT921X_QOS_SCHED_DWRR_MODE1` | `0x00343000` | dynamic / ets-mapped (subset) | DWRR mode bank1 (`tbl id 0xe8`), used by current ETS/mqprio scheduler path. | Medium |
| `YT921X_QSCH_SHP_SLOT_TIME` | `0x00340008` | dynamic / queue-tbf-mapped | Queue scheduler slot-time word (`tbl id 0xe4`), driver alias macro: `YT921X_QUEUE_SHAPE_SLOT`; currently ensured/set by queue `tc tbf` path. | Medium |
| `YT921X_PORT_SHAPE_SLOT` | `0x0034000c` | dynamic / port-tbf-mapped | Port scheduler slot-time word (`tbl id 0xe5`) used by stock port shaping path. | Medium |
| `YT921X_QSCH_SHP_CFG` | `0x0034c000` | dynamic / queue-tbf-mapped | Queue shaper config base (`tbl id 0xe9`), per-flow shaper words used by queue `tc tbf`. | High |
| `YT921X_QSCH_METER_CFG` / `YT921X_QSCH_METER_WORD0(idx)` | `0x0034f000` | dynamic / queue-tbf-mapped (token subset) | Queue meter config base (`tbl id 0xea`), token-path subset used by current queue `tc tbf` implementation. | Medium |
| `YT921X_QOS_REMARK_PORT_CTRL` | `0x00100000` | dynamic / remark-default-mapped | Per-port remark control (`tbl id 0xd9`): stock `fal_tiger_qos_remark_port_{set,get}` use field IDs `4/1/3/0/2`; CPRI/SPRI toggles use `f7/f8`; egr TPID index API uses `f5/f6`. Live CR881x reads on user ports showed `0x000001c1`, matching the current driver default enablement of `DSCP_EN | CPRI_EN | SPRI_EN | SPRI_SEL`. | Medium |
| `YT921X_QOS_REMARK_PORT` | `0x00100080` | stock-path decoded / not actively programmed | Egress port VLAN policy (`tbl id 0xda`): decoded `egr_port_vlan_ctrlnm_field` with mode fields `[29:27]`/`[14:12]` and default-VID fields `[26:15]`/`[11:0]`; stock `egrTagMode` uses field IDs `2/4`, `egrDefaultVid` uses `3/5`. | Medium |
| `YT921X_QOS_REMARK_DSCP` | `0x00100100` | dynamic / remark-default-mapped | Egress DSCP remark table (`tbl id 0xdb`); stock DSCP set/get path uses field ID `0` with dynamic table index. Live CR881x reads matched the current driver default formula `idx = (prio << 2) | dp`: for internal priority `5`, entries `idx 20..23` (`0x100150..0x10015c`) all contained `0x28`, i.e. DSCP 40 / CS5. | Medium |
| `YT921X_QOS_REMARK_CPRI_SPRI` | `0x00100200` | dynamic / remark-default-mapped | Egress CPRI/SPRI remark table (`tbl id 0xdc`); stock CPRI/SPRI paths use fields `1` and `0` (paired with `0xd9:f7/f8`). Live CR881x reads matched the current driver default identity mapping: for internal priority `5`, CPRI entries `0x100250..0x10025c` and SPRI entries `0x1002d0..0x1002dc` all contained `0x0b`, i.e. `PRIO_VAL(5) | PRIO_EN`. | Medium |
| `YT921X_VLAN_EGR_TRANS_TABLE0` | `0x00100320` | stock-path only | Egress VLAN translation table bank0 (`tbl id 0xde`). | Medium |
| `YT921X_VLAN_EGR_TRANS_TABLE1` | `0x001003a0` | stock-path only | Egress VLAN translation table bank1 (`tbl id 0xdf`). | Medium |
| `YT921X_VLAN_EGR_TRANS_TABLE2` | `0x00100420` | stock-path only | Egress VLAN translation table bank2 (`tbl id 0xe0`). | Medium |
| `YT921X_VLAN_EGR_TRANSPARENT` | `0x001004a8` | stock-path only | Per-port egress VLAN transparent control (`tbl id 0xe1`). | Medium |
| `YT921X_MIRROR` | `0x300300` | dynamic / see probes | Mirror routing (`tbl id 0xd5`): ingress-src mask `[26:16]`, egress-src mask `[14:4]`, destination port `[3:0]`; stock API uses fields `f2/f0/f1`. | High |
| `YT921X_MIRROR_PRIO_MAP` | `0x300304` | stock-path decoded / not actively programmed | Mirror QoS map control (`tbl id 0xd6`): igrMirror uses fields `1/0`, egrMirror uses fields `3/2`. | Medium |
| `YT921X_PSCH_SHPn_EBS_EIR(port)` | `(0x354000 + 8 * (port))` | dynamic (tc-validated) | Backport-only helper: shaper EBS/EIR word. Used with `tc tbf` offload mapping on `wan`. | High |
| `YT921X_PSCH_SHPn_CTRL(port)` | `(0x354004 + 8 * (port))` | dynamic (tc-validated) | Backport-only helper: shaper enable/mode control word. | High |
| `YT921X_PSCH_METER_CFG` | `0x00357000` | stock-path reverse mapped | Port-shaper meter config companion (`tbl id 0xec`) used by stock `fal_tiger_rate_shaping_port_mode_set`. | Medium |
| `UNKNOWN_198000_1A6000` | `0x198000-0x1a6000` | stock-path only | Stock tables `0xbc..0xc3`, each with 0x10 stride and 0x200 entries, between VTU and ACL action SRAM; semantics unknown. | Low |
| `UNKNOWN_1802C0_180308` | `0x1802c0-0x180308` | `0xdeadbeef` | Gated window A; reads gated, no stable unlock sequence confirmed. | Low |
| `UNKNOWN_180270` | `0x180270` | `0x00000000` | Standalone live-observed register near VLAN ingress controls; semantics unknown. | Low |
| `UNKNOWN_18030C_180334` | `0x18030c-0x180334` | `0x00000000` | Writable 11-word table (`& 0x7ff` values persist); function still unknown. | Medium |
| `UNKNOWN_180338_180388` | `0x180338-0x180388` | `0xdeadbeef` | Gated window B; reads gated, no stable unlock sequence confirmed. | Low |
| `UNKNOWN_1803CC` | `0x1803cc` | `0x000007ff` | Writable gate-candidate or learning-neighbor register; repeated probes found no definite unlock or dataplane function. | Low |
| `UNKNOWN_1803FC` | `0x1803fc` | `0x00000000` | Standalone register at the end of the `0x1803c0..0x1803fc` live-probed block; semantics unknown. | Low |
| `UNKNOWN_180470` | `0x180470` | dynamic / see probes | Adjacent L2 or multicast-control word seen in raw dumps; likely part of the router-port or multicast cluster but not decoded. | Low |
| `UNKNOWN_18051C_18053C` | `0x18051c-0x18053c` | mostly `0x00000000` | Unknown policy sub-block near flood/action regs; low-bit sweeps showed no deterministic path effect. | Low |
| `UNKNOWN_1805D4_18068C` | `0x1805d4-0x18068c` | mostly `0x0000003f` (`0x1805d4/0x1805d8=0x0000023f`) | Unknown mask matrix; no deterministic coupling to tested known-ucast/UU/MC paths. | Low |
| `UNKNOWN_1806B8` | `0x1806b8` | `0x000007ff` | Threshold-like candidate; A/B sweeps showed no stable limiter effect. | Low |
| `UNKNOWN_355000_355028` | `0x355000-0x355028` | mostly `0x00000000` | QoS-neighbor island; no deterministic effect from low-bit sweeps. | Low |

## Write Recipes (Value -> Effect)
Concrete examples from CR881x live tests.

| Target register | Apply this value | Observed effect | Restore / safe value |
|---|---|---|---|
| `YT921X_EXT_CPU_PORT` (`0x08000c`) | `0x0000c008` | CPU tagged path uses `p8` (`eth1` primary conduit). | `0x0000c008` |
| `YT921X_EXT_CPU_PORT` (`0x08000c`) | `0x0000c004` | CPU tagged path switches to `p4` (`eth0`). | `0x0000c008` |
| `YT921X_VLAN_IGR_FILTER` (`0x180280`) | `0x00000000` | VLAN ingress filtering off for user ports. | profile-dependent (`0x00000007` in 3-LAN vf=1 profile) |
| `YT921X_VLAN_IGR_FILTER` (`0x180280`) | `0x00000007` | Enables ingress VLAN filtering on `p0..p2` (lan1..lan3). | `0x00000000` when vf=0 |
| `YT921X_PORTn_ISOLATION(p0)` (`0x180294`) | `0x000006fb` (from `0x6f9`) | Sets bit1=1, blocks `p0 -> p1` (lan1 to lan2) directionally. | `0x000006f9` |
| `YT921X_PORTn_ISOLATION(p1)` (`0x180298`) | `0x000006fb` (from `0x6fa`) | Sets bit0=1, blocks `p1 -> p0` (lan2 to lan1) directionally. | `0x000006fa` |
| `YT921X_FILTER_MCAST` (`0x180510`) | `0x00000400` | Stable/safe multicast filter baseline on this board. | `0x00000400` |
| `YT921X_FILTER_BCAST` (`0x180514`) | `0x00000400` | Stable/safe broadcast filter baseline on this board. | `0x00000400` |
| `YT921X_FILTER_MCAST/BCAST` (`0x180510/14`) | `0x000007ff` | Correlated with traffic blackhole in bad runtime profile. | set both back to `0x00000400` |
| `YT921X_ACT_UNK_UCAST` (`0x180734`) | `field(port)=00/01/10/11` | Per-port unknown-ucast action: flood / trap / drop / copy(unsafe). | board baseline `0x00020000` |
| `YT921X_ACT_UNK_MCAST` (`0x180738`) | `field(port)=00/01/10/11` | Per-port unknown-mcast action: flood / trap / drop / copy(unsafe). | board baseline `0x00420000` |
| `YT921X_CPU_COPY` (`0x180690`) | `0x00000001` | Copy/trap to external CPU path enabled (baseline). | `0x00000001` |
| `YT921X_CTRLPKT_ARP_ACT` (`0x180284`) | `0x00000000` | ARP control-packet policy baseline on CR881x. | `0x00000000` |
| `YT921X_CTRLPKT_ND_ACT` (`0x180288`) | `0x00000000` | ND control-packet policy baseline on CR881x. | `0x00000000` |
| `YT921X_CTRLPKT_LLDP_EEE_ACT` (`0x18028c`) | `0x000007ff` | LLDP-EEE control-packet mask baseline on CR881x. | `0x000007ff` |
| `YT921X_CTRLPKT_LLDP_ACT` (`0x180290`) | `0x00000000` | LLDP control-packet policy baseline on CR881x. | `0x00000000` |
| `YT921X_FDB_HW_FLUSH` (`0x180958`) | `bit0=1` | Enable auto FDB flush on link-down events. | policy-dependent |
| `YT921X_PORTn_VLAN_CTRL(p)` (`0x230010 + 4*p`) | set CVID field: `value = (value & ~0x0003ffc0) | (VID << 6)` | Changes port PVID/CVID. Example: `VID=100` writes `0x1900` into `[17:6]`. | restore prior snapshot value |
| `YT921X_VLANn_CTRL(vid)` (`0x188000 + 8*vid`) | word0 membership bits + word1 untag bits | Programs VLAN member ports and egress-untag behavior for that VID. | restore original 2-word pair |
| `YT921X_STORM_CONFIG` (`0x220200`) | `bit0=1` (`f4`) | Stock enables hardware storm engine on this control bit (from `fal_tiger_storm_ctrl_enable_set`). | keep other bits unchanged |
| `YT921X_STORM_CONFIG` (`0x220200`) | `bit1=mode` (`f3`), `bit2=include_gap` (`f2`) | Stock mode/include-gap toggles map to these fields (`fal_tiger_storm_ctrl_rate_mode_set`, `...include_gap_set`). | preserve `f0/f1` |
| `YT921X_LOOP_DETECT_TOP_CTRL` (`0x00080230`) | `f5=1`, `f6=tpid`, `f8=gen_way` | Stock loop-detect enable/tpid/generate-way path fields (`fal_tiger_loop_detect_*_set`). | preserve `f4/f3/f2` unless changing unit-id |
| `YT921X_FUNC` (`0x080004`) bit5 | set bit5 | Hazardous on CR881x runtime: `0xdeaddead` readback + management collapse. | avoid; reboot recovery |

## Read-Modify-Write Snippets (Mask/Set/Clear)
Use these to avoid clobbering unrelated bits.

| Register | Keep-mask / field | Set/Clear operation | Example |
|---|---|---|---|
| `YT921X_EXT_CPU_PORT` (`0x08000c`) | clear `GENMASK(3,0)` then set port id | `v = (v & ~0x0000000f) | port; v |= BIT(15) | BIT(14)` | set tagged CPU to `p8`: `port=8` -> `0x0000c008` |
| `YT921X_VLAN_IGR_FILTER` (`0x180280`) | per-port bit `BIT(port)` | enable: `v |= BIT(port)`; disable: `v &= ~BIT(port)` | enable `p0..p2`: `v |= 0x00000007` |
| `YT921X_PORTn_ISOLATION(src)` (`0x180294 + 4*src`) | per-dst bit `BIT(dst)` (negative logic) | block `src->dst`: `v |= BIT(dst)`; allow: `v &= ~BIT(dst)` | block `p0->p1`: `v=0x6f9 -> 0x6fb` |
| `YT921X_FILTER_UNK_UCAST` (`0x180508`) | ports field `[10:0]` | `v = (v & ~0x000007ff) | (mask & 0x7ff)` | send unknown-ucast to `p10`: `mask=0x400` |
| `YT921X_FILTER_UNK_MCAST` (`0x18050c`) | ports field `[10:0]` | `v = (v & ~0x000007ff) | (mask & 0x7ff)` | flood to `p0..p2,p8`: `mask=0x107` |
| `YT921X_FILTER_MCAST` (`0x180510`) | ports field `[10:0]` | `v = (v & ~0x000007ff) | (mask & 0x7ff)` | safe baseline: `mask=0x400` |
| `YT921X_FILTER_BCAST` (`0x180514`) | ports field `[10:0]` | `v = (v & ~0x000007ff) | (mask & 0x7ff)` | safe baseline: `mask=0x400` |
| `YT921X_MCAST_FWD_POLICY` (`0x18047c`) | router/report/opmode/bypass fields | set/clear fieldwise: bit11 `REPORT_LEAVE_ROUTER_FWD_CTRL`, bit10 `REPORT_LEAVE_FWD`, bit9 `IGMP_FORCE_ROUTER_DST`, `[8:7]` MLD opmode, `[6:5]` IGMP opmode, bit4 `FAST_LEAVE`, bits `[3:0]` bypass classes | preserve opmode fields unless explicitly changing parser mode |
| `YT921X_MCAST_PORT_POLICYn(port)` (`0x180480 + 4*port`) | per-port IGMP/MLD policy bits `[7:0]` | enable controls by setting bits: meter/storm bypass `[7:5]`, report/query/leave allow `[4:2]`, VLAN leaky bit1, isolation bypass bit0 | baseline profile for strict snooping should be documented per board runtime |
| `YT921X_CPU_COPY` (`0x180690`) | low bits `[2:0]` | ext CPU: `v |= BIT(0)`; int CPU: `v |= BIT(1)`; force-int: `v |= BIT(2)`; clear with `&= ~BIT(n)` | baseline ext-only: `v = (v & ~0x7) | 0x1` |
| `YT921X_CTRLPKT_*_ACT` (`0x180284/88/8c/90`) | full word policy value | write via debug command: `ctrlpkt set <arp|nd|lldp_eee|lldp> <val>`; inspect with `ctrlpkt show` | baseline: arp=`0x0`, nd=`0x0`, lldp_eee=`0x7ff`, lldp=`0x0` |
| `YT921X_ACT_UNK_UCAST` (`0x180734`) | per-port action field `2*port+1:2*port` | `v = (v & ~(0x3 << (2*port))) | (act << (2*port))` | `act=2` drops unknown-ucast on that port |
| `YT921X_ACT_UNK_MCAST` (`0x180738`) | per-port action field `2*port+1:2*port` + bypass bits 22/23 | action set as above; bypass IGMP: `v |= BIT(22)`; bypass RMA: `v |= BIT(23)` | baseline on CR881x: `0x00420000` |
| `YT921X_FDB_HW_FLUSH` (`0x180958`) | bit0 | enable link-down auto-flush: `v |= BIT(0)`; disable: `v &= ~BIT(0)` | set bit0 for automatic stale FDB cleanup |
| `YT921X_PORTn_VLAN_CTRL(p)` (`0x230010 + 4*p`) | CVID field `[17:6]`, SVID field `[29:18]` | CVID: `v = (v & ~0x0003ffc0) | ((cvid & 0xfff) << 6)`; SVID: `v = (v & ~0x3ffc0000) | ((svid & 0xfff) << 18)` | set `CVID=100`: inject `0x00001900` |
| `YT921X_PORTn_VLAN_CTRL1(p)` (`0x230080 + 4*p`) | range/drop bits `[8:0]` | enable range: `v |= BIT(8)`; profile: `v = (v & ~0x000000f0) | ((id & 0xf) << 4)`; drop bits set/clear individually | drop C-VLAN untagged: `v |= BIT(0)` |
| `YT921X_VLANn_CTRL(vid)` word0 (`0x188000 + 8*vid`) | member field `[17:7]` | `w0 = (w0 & ~0x0003ff80) | ((member_mask & 0x7ff) << 7)` | VLAN members `p0,p1,p8`: `mask=0x103` |
| `YT921X_VLANn_CTRL(vid)` word1 (`0x188004 + 8*vid`) | untag field `[18:8]` (maps global bits `[50:40]`) | `w1 = (w1 & ~0x0007ff00) | ((untag_mask & 0x7ff) << 8)` | untag egress on `p0,p1`: `mask=0x003` |
| `YT921X_MIRROR` (`0x300300`) | igr-src `[26:16]`, egr-src `[14:4]`, dst `[3:0]` | `v = (v & ~0x07ff7fff) | ((igr&0x7ff)<<16) | ((egr&0x7ff)<<4) | (dst&0xf)` | mirror ingress `p0` to `p8`: `igr=0x001,dst=8` |
| `YT921X_MIRROR_PRIO_MAP` (`0x300304`) | igrMirror fields `1/0`, egrMirror fields `3/2` | stock path writes/reads field pairs via `fal_tiger_qos_intPri_map_{igr,egr}Mirror_{set,get}` | decoded from stock disassembly; driver wiring pending |
| `YT921X_STORM_CONFIG` (`0x220200`) | `f4:bit0`, `f3:bit1`, `f2:bit2`, `f1:[12:3]`, `f0:[31:13]` | `v=(v&~BIT(0))|en`; `v=(v&~BIT(1))|(mode<<1)`; `v=(v&~BIT(2))|(ig<<2)`; `v=(v&~GENMASK(12,3))|((f1&0x3ff)<<3)`; `v=(v&~GENMASK(31,13))|((f0&0x7ffff)<<13)` | stock uses table-api field IDs `4/3/2/1/0` |
| `YT921X_STORM_MC_TYPE_CTRL` (`0x220140`) | mask `[10:0]` | `v = (v & ~0x000007ff) | (mask & 0x7ff)` | driven by stock table `0xc9` field `0` |
| `YT921X_LOOP_DETECT_TOP_CTRL` (`0x00080230`) | `f5:bit18`, `f6:[17:2]`, `f8:bit0`, `f4:[20:19]`, `f3:[22:21]`, `f2:[24:23]` | `enable: v=(v&~BIT(18))|(en<<18)`; `tpid: v=(v&~GENMASK(17,2))|((tpid&0xffff)<<2)`; `gen: v=(v&~BIT(0))|(g<<0)`; unit-id: set `f4/f3/f2` | stock table id `0x0d` |
| `YT921X_WOL_CTRL` (`0x21011c`) | `f1:bit0` (enable), `f0:[15:0]` (ethertype) | enable: set `f1=1`; disable: `f1=0`; EtherType path writes/reads `f0` (`u16`) | stock table id `0x2a` (`fal_tiger_wol_ctrl_*`, `fal_tiger_wol_ethertype_*`) |
| `YT921X_RATE_IGR_BW_ENABLE` (`0x220108`) | `enable:bit4`, `meter_id:[3:0]` | `v=(v&~BIT(4))|(en<<4); v=(v&~GENMASK(3,0))|(meter_id&0xf)` | current `port_policer` path uses this table (`tbl 0xc8`), then resolves profile in `0xce` as `meter_id + 64` |
| `YT921X_RATE_IGR_BW_CTRL` (`0x220104`) | `meter_timeslot:[11:0]` | `v=(v&~GENMASK(11,0))|(timeslot&0xfff)` | current `port_policer` path uses this table (`tbl 0xc7`) |
| `YT921X_RATE_METER_CONFIGn(n)` (`0x220800+0x10*n`) | decoded fields across words 0/1/2 | set with field RMW per decoded map (`meter_config_tblm_field` entries 0..13) | current `port_policer` path uses this table (`tbl 0xce`) with ingress binding in upper bank (`n = meter_id + 64`); current ACL police offload also writes the same block directly via `YT921X_METERn_CTRL(n)` and live CR881x reads confirmed a tested ACL rule populated `n = 0` |
| `YT921X_QOS_QUEUE_MAP_UCASTn(port)` (`0x300200+4*port`) | 8 slots, each `3-bit` (`prio0..7`) | `v = Σ((qid[i] & 0x7) << shift_i)` where shifts=`28,24,20,16,12,8,4,0` | current `mqprio` offload programs this |
| `YT921X_QOS_QUEUE_MAP_MCASTn(port)` (`0x300280+4*port`) | 8 slots, each `2-bit` (`prio0..7`) | `v = Σ((qid[i] & 0x3) << shift_i)` where shifts=`14,12,10,8,6,4,2,0` | current driver mirrors ucast map into this table |
| `YT921X_QOS_FLUSH_CFG` / scheduler tables (`0x300400`, `0x341000..0x343000`) | queue-flush command plus scheduler policy fields (driver-wired subset) | `0x300400` is the single-entry global flush/status command. Flow-map indices are packed as `idx = port*8 + qid` (ucast) and `idx = 88 + port*4 + qid` (mcast). DWRR mode tables use `idx = port*12 + priority`; table `0xe6` stores C/E priority and weight fields, while `0xe7`/`0xe8` store the byte/packet unit bit. | current `ets`/`mqprio` programs the safe subset; packet-level strict/weighted contention remains unaccepted |
| `YT921X_QSCH_SHP_SLOT_TIME` / `YT921X_QSCH_SHP_CFG` / `YT921X_QSCH_METER_CFG` (`0x340008`, `0x34c000`, `0x34f000`) | queue shaper fields | stock call-path correlation: `0xe4:f0` slot-time, `0xe9:f3/f4` conversion params, `0xe9:f6/f8` token levels, `0xea:f0` paired mode bit(s) | queue `tbf` path is active; remaining `0xe9/0xea` fields are still partially inferred |
| `YT921X_QOS_REMARK_PORT_CTRL` / `DSCP` / `CPRI_SPRI` (`0x100000`, `0x100100`, `0x100200`) | remark control and maps | stock field usage: `0xd9` port path `f4/f1/f3/f0/f2`, CPRI `f7`, SPRI `f8`, egrTPID `f5/f6`; `0xdb` DSCP path uses `f0`; `0xdc` CPRI/SPRI map uses `f1/f0` | initialized by driver defaults rather than rewritten during ACL rule add/remove; live CR881x steady-state reads matched the default mapping used by `skbedit priority` dataplane tests, including priority `5 -> DSCP 40 (CS5)` and identity CPRI/SPRI rewrite for priority `5` |

## Header Constants (Non-MMIO)
These exist in the current driver header but are not MMIO register addresses.

| Symbol | Value | Meaning |
|---|---|---|
| `YT921X_RATE_METER_STRIDE` | `0x10` | Stride between ingress-meter entries under `YT921X_RATE_METER_CONFIGn(n)`. |
| `YT921X_QSCH_SHP_ENTRY_STRIDE` | `0x10` | Stride between queue-shaper entries under `YT921X_QSCH_SHP_WORD0/1/2(qid)`. |
| `YT921X_LOOP_DETECT_DEFAULT_TPID` | `0x9989` | Default TPID constant used by stock loop-detect setup logic. |
| `YT921X_EDATA_EXTMODE` | `0xfb` | EDATA extended-mode command value used by debug/proc helpers. |
| `YT921X_EDATA_LEN` | `0x100` | EDATA helper buffer length constant. |
| `YT921X_FRAME_SIZE_MAX` | `0x2400` | Max frame size constant (9216 bytes). |

## Notes And Usage Links
Use these for full procedure, A/B deltas, and raw captures.

- Changelog:
  - `docs/yt921x/yt9215-register-map-changelog.md`
- Port identity and role mapping:
  - `docs/yt921x/live/yt_port_identity_map_cr881x_2026-03-29.md`
- Isolation matrix directional proof:
  - `docs/yt921x/live/yt_180294_host2host_directional_pulse_summary_2026-03-29.md`
  - `docs/yt921x/live/yt_port_isolation_directional_check_2026-03-23.md`
- VTU/PVID and VLAN behavior:
  - `docs/yt921x/live/yt_vlan_vtu_stride_pvid_probe_fix_summary_2026-03-24.md`
  - `docs/yt921x/live/yt_port_vlan_ctrl_full_ports_vf_toggle_2026-03-29.md`
  - `docs/yt921x/live/yt_egress_tagging_vtu_vs_ctrl1_2026-03-29.md`
  - `docs/yt921x/live/yt_br_wan_bind_pvid_probe_2026-03-29.md`
- CPU copy / UU / MC action probes:
  - `docs/yt921x/live/yt_cpu_copy_180690_sweep_2026-03-29.md`
  - `docs/yt921x/live/yt_uu_cpu8_action_matrix_2026-03-29.md`
  - `docs/yt921x/live/yt_bum_boundary_probe_uu_2026-03-29.md`
- Stock QoS reverse mapping:
  - `docs/yt921x/live/yt_stock_qos_driver_map_2026-03-30.md`
  - `docs/yt921x/live/yt_stock_mirror_remark_field_usage_2026-03-31.md`
  - `docs/yt921x/live/yt_acl_flowstat_and_qos_unknown_live_probe_2026-06-14.md`
- Gated windows and gate-candidate sweeps:
  - `docs/yt921x/live/yt_gated_stock_map_probe_20260319_063619.txt`
  - `docs/yt921x/live/yt_gate_candidate_18028c_1803cc_probe_summary_2026-03-24.md`
  - `docs/yt921x/live/yt_80004_combo_gate_probe_bits8_10_11_12_summary_2026-03-24.md`
- Table-id/window scans and MCU/MIB follow-up:
  - `docs/yt921x/live/yt_tbl_info_id_scan_2026-03-29.md`
  - `docs/yt921x/live/yt_p10_mcu_trap_mib_ab_uart_2026-03-30.md`
- Stock reverse (table-id decode + disassembly mapping):
  - `docs/yt921x/yt9215-stock-behavior-reverse-2026-03-30.md`
