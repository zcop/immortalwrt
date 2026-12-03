# NSS + DSA features: CR881x and AX3000

Reviewed: 2026-12-03. Hardware evidence covers Xiaomi CR8812DX with YT9215S
and Redmi AX3000 with QCA8337. Both use IPQ5018/QCN6122, native Qosmio NSS,
firmware 12.2, LOW NSS memory and the 256 MiB ath11k allocation profiles.

The daily-use NSS baseline is **DONE** for the tested CR881x and AX3000
home-router profiles. Normal development and release builds use `master`.
Future NSS experiments use `nss-experiment`.

This table describes this tree's implementation and recorded device tests.
Results span several images; they are not a complete retest of the latest
commit or a long-term reliability qualification.

- **Confirmed:** device traffic, ECM rules and NSS packet counters demonstrate
  acceleration. For switch rows, packet/register checks demonstrate switch offload.
- **Partial:** operation is demonstrated, with the stated coverage or performance gap.
- **Unvalidated:** no sufficient device evidence; this does not establish a failure.
- **Excluded:** the current adapter does not admit the interface hierarchy or flow.
- **Disabled:** the NSS manager is not selected in the provided profiles.

The QinQ controller blocks new rule lookups while reconciling a topology
change. If firmware can allocate only some VLAN nodes, ECM can use a verified
exact port/VLAN pair. Resolving an unspecified VID requires a complete
collection. In debugfs, `qca-nss-qinq/status` lists `unconfirmed_release_if`
when firmware release of an interface could not be confirmed. A subsequent
allocation of that ID to this controller clears the entry.

## Routing and wireless

| Feature | CR881x / YT9215S | AX3000 / QCA8337 |
| --- | --- | --- |
| Automatic NSS/ECM/QinQ startup | Confirmed | Confirmed |
| Exact DSA port identity through private QinQ tags | Confirmed | Confirmed |
| IPv4 NAT/TCP | Confirmed | Confirmed |
| IPv4 routed UDP | Confirmed, including bidirectional qualification | Confirmed, including bidirectional qualification |
| IPv6 routed TCP | Confirmed | Confirmed |
| IPv6 routed UDP | Confirmed in bounded tests | Partial: acceleration confirmed; ordinary non-PPPoE default-policy external-peer coverage remains open |
| Routing through native VLAN-unaware bridges | Confirmed | Confirmed |
| Standalone customer VLAN uppers, such as `wan.35` | Confirmed, including VID35/4094 cases | Confirmed: WAN VID35/4094 and LAN2 VID35 |
| VLAN-aware bridge VLAN uppers | Confirmed | Confirmed; cold boot with this configuration remains open |
| Customer VLAN uppers on VLAN-unaware bridges | Confirmed | Excluded by the QCA resolver |
| Single-session PPPoE on native WAN | Confirmed: IPv4 NAT and routed IPv6 | Confirmed: IPv4 NAT and routed IPv6 |
| Concurrent PPPoE on one native WAN | Confirmed: eight concurrent IPv4 NAT/TCP sessions; all seven surviving streams completed across one reconnect and ECM recreated their acceleration rules. | Confirmed: eight concurrent IPv4 NAT/TCP sessions. The seven surviving TCP streams completed across one session reconnect, with ECM rule recreation. |
| Concurrent PPPoE across physical WAN ports | Confirmed: four IPv4 NAT/TCP sessions on WAN and four on LAN3 with separate peers. All seven surviving streams completed across one LAN3 session reconnect, with ECM rule recreation. | Confirmed: four IPv4 NAT/TCP sessions on WAN and four on LAN3 with separate peers. The seven surviving TCP streams completed across one session reconnect, with ECM rule recreation. |
| PPPoE over one customer VLAN | Confirmed: VLAN35; one VLAN4094 session with IPv4 NAT/TCP in both directions. VLAN4094 IPv6 remains open. | Confirmed: VLAN35/4094; tagged TCP checks paced at 100 Mbps |
| PPPoE PAP/CHAP, wrong-password rejection and reconnect | Confirmed with a controlled access concentrator | Confirmed with a controlled access concentrator |
| PPPoE IPv4/IPv6 bidirectional UDP | Confirmed | Confirmed on native WAN and VLAN35/4094 under the default classifier policy |
| PPPoE DHCPv6-PD, renewal and renumbering | Confirmed | Confirmed, including installed-image traffic checks |
| MTU boundaries and IPv6 Packet Too Big | Confirmed | Confirmed |
| 5 GHz Wi-Fi STA/client routed IPv4 | Confirmed, including cold first association/data and live traffic. Peak throughput and sustained-load reliability unqualified | Confirmed, including cold first association/data; peak capacity unvalidated |
| 2.4 GHz Wi-Fi STA/client routed IPv4 | Partial: offload demonstrated; severe throughput limits in the test fixture | Partial: TCP/UDP offload demonstrated; weak-link performance remains unresolved |
| Wi-Fi AP client traffic | Confirmed with one open AP client per band. Simultaneous routed IPv4 TCP downloads ran for 15 minutes and uploads for one minute. Routed IPv6 TCP passed with one 5 GHz client. | Confirmed: simultaneous routed IPv4 TCP on 2.4 GHz and 5 GHz with one client per band. Routed IPv6 TCP confirmed with one 5 GHz client. |
| Wi-Fi IPv6 | Routed TCP confirmed in both directions with one open 5 GHz AP client. Encrypted AP, STA, 2.4 GHz and UDP coverage remain open. | Confirmed: 5 GHz AP routed TCP; STA, 2.4 GHz and UDP coverage remain open |
| Wi-Fi WDS | Four-address peer interface registered. Forwarding acceleration remains unvalidated. | The shared 5 GHz AP and WDS station triggered a Wi-Fi firmware fault. Station-only WDS association passed. |
| 5 GHz Wi-Fi mesh (802.11s) | Partial. WPA3-SAE peering, rejoin and routed IPv4 TCP NSS offload with a 5 GHz AP on the same channel | Partial. WPA3-SAE peering and rejoin with a 5 GHz AP on the same channel. The routed flow from AX3000 was accelerated by CR881x. |
| Wi-Fi fast roaming (802.11r) | FT-PSK AP setup verified; client handoff unvalidated | FT-PSK AP setup verified; client handoff unvalidated |
| Wi-Fi AP VLAN | Unvalidated | Unvalidated |

Live CR881x 5 GHz STA confirmation uses active ECM rules and increasing NSS
IPv4 and wifili RX/TX counters during ordinary traffic. Peak throughput and
sustained-load reliability require controlled testing. FCS/REO reception errors
were observed, and their cause remains unisolated.

AX3000 routed AP checks use test Wi-Fi subnets and an external wired peer.
The dual-radio IPv4 run sustained 12 and 64 Mbps of paced download for
15 minutes, followed by a minute at 6 and 24 Mbps upload for the 2.4 GHz and
5 GHz clients, respectively. The exact TCP flows were simultaneously
accelerated in both phases. Wi-Fi NSS counters increased on both radios and
available memory stayed above 28 MiB. See [AX3000 Wi-Fi NSS](ax3000/qinq-bringup.md#wi-fi-nss).

The CR881x 2.4 GHz AP check used a separate Wi-Fi subnet with one WPA2
station. A paced TCP echo crossed the wired LAN and AP via a scoped
destination NAT rule. The exact ECM rule and IPv4/internal-radio counters
confirmed offload with the existing 5 GHz STA uplink active.
See [CR881x Wi-Fi validation](cr881x/nss-qosmio-wifi.md#24-ghz-ap-routed-traffic).

CR881x 5 GHz AP IPv6 acceptance uses a separate routed Wi-Fi subnet and an
external wired peer. Both TCP directions pass byte checks, with exact
`nss_v6` ECM rules and increasing NSS IPv6 and QCN6122 counters. This bounded
open-AP check does not establish encrypted-AP coverage or peak throughput.

The CR881x dual-radio check completed 15-minute paced downloads at 6 and
48 Mbps, followed by one minute of uploads at about 2.9 and 11.3 Mbps.
Both exact data flows were accelerated in every matched sample. Payloads
passed byte checks, both radios' NSS counters increased, and software-forwarded
bytes were negligible. Minimum available memory was about 25.9 MiB, with no
new descriptor allocation failures or radio queue drops. Clients must remain
awake with their test pages visible; client sleep interrupts this browser fixture.

The private outer S-tag identifies the physical DSA port. The inner tag carries
the native forwarding domain or one customer VLAN. Customer S+C QinQ would
require an additional tag and is not an admitted NSS path. CR881x has a separate
[standard DSA customer-QinQ profile](cr881x/standard-dsa-qinq-fallback.md) using
host forwarding.

UDP qualification depends on the tracker and classifier policy. Sparse or
one-way traffic staying in software is not sufficient evidence of a dataplane
failure. PPPoE tests use local access concentrators. ISP interoperability,
concurrent tagged PPPoE, duplicate session ID and peer MAC across physical
ports, and maximum tagged-PPPoE throughput remain unvalidated on hardware.

### 5 GHz mesh

The CR881x and AX3000 NSS profiles select `CONFIG_ATH11K_NSS_MESH_SUPPORT`
and include a mesh-capable wpad. The option selects the NSS mesh manager
and kernel mesh support on IPQ50xx with NSS firmware 12.2 or 12.5. Keep
`nss_offload=1` on ath11k and configure SAE mesh with the same channel
configuration on both nodes.
An AP sharing the radio with mesh needs a distinct interface MAC.

The 12.2 check used channel 149 at 20 MHz. Both QCN6122 radios kept their APs
active and registered mesh encapsulation and decapsulation interfaces with
NSS. Both mesh peers authorized, exchanged IPv4 packets and rejoined after
teardown. TCP streams from AX3000 over routed and bridged mesh backhaul to an
external wired peer reached ECM acceleration mode 2 on CR881x. The bridged
run also increased NSS encapsulation counters on CR881x and decapsulation
counters on AX3000. Satellite Wi-Fi client load, wider channels,
firmware-restart recovery and a live 802.11r handoff remain unvalidated.

To use host forwarding for 802.11s on QCN6122, add
`nss_offload_qcn6122=0` to the existing `ath11k` line in
`/etc/modules.d/ath11k` and reboot:

```text
ath11k nss_offload=1 frame_mode=2 nss_offload_qcn6122=0
```

The option selects the host datapath for every interface on QCN6122. The
IPQ5018 2.4 GHz radio and Ethernet keep their NSS settings. Use a mesh-capable
wpad package such as `wpad-mesh-mbedtls` or `wpad-openssl` for SAE.

The host datapath also passed SAE peering, rejoin, and routed and bridged
mesh backhaul checks at 20 MHz. A concurrent wired IPv4 NAT flow on CR881x
remained NSS-accelerated.

## Other NSS engines

| Feature | CR881x / YT9215S | AX3000 / QCA8337 |
| --- | --- | --- |
| NSS L2 bridge acceleration | Partial: one open 5 GHz AP client ↔ native QinQ port in one VLAN-unaware bridge; IPv4/IPv6 TCP and paced WebRTC UDP confirmed in both directions on WAN and LAN3 conduits. WAN UDP payload and MAC-header checks span separate trials; LAN3 checks pass together. | Partial: 5 GHz AP ↔ native QinQ port in one VLAN-unaware bridge; IPv4/IPv6 TCP and UDP on WAN and LAN conduits confirmed in both directions |
| L2 bridge policy compatibility | Confirmed on WAN and LAN3 conduits with IPv4/IPv6 TCP and ICMP: isolation, VLAN/PVID restrictions, host fallback and native NSS recovery; UDP fallback unvalidated. | Confirmed on LAN conduit with IPv4/IPv6 TCP and ICMP: isolation, VLAN/PVID restrictions, host fallback and native NSS recovery; UDP fallback unvalidated |
| Active ECM rules when a native bridge port is disabled | Dedicated port-state transition with active rules remains unvalidated. | Disabling WAN or LAN2 in the tested Wi-Fi bridge retired active IPv4 and IPv6 rules. IPv6 peer probes stopped and recovered after restoring forwarding. |
| Routed IPv4 IPTV via NSS | Experimental on `nss-experiment`. One stream over native WAN and one over WAN VLAN 35 each reached two wired receivers with the experimental YT921x backend. Leave, rejoin and final NSS rule withdrawal passed. Routed IPTV on `master` uses Linux forwarding. | Partial. One wired receiver passed `igmpproxy` join, leave and rejoin under the default ECM policy. Automatic multi-port membership remains open. |
| NSS WAN QoS | Confirmed simultaneous upload and download shaping for accelerated IPv4 TCP on native WAN, WAN VLAN35, and single-session PPPoE untagged or over VLAN35/4094. Native WAN loaded latency improved. | Confirmed simultaneous upload and download shaping for IPv4 TCP on native WAN, WAN VLAN 35, and single-session PPPoE over VLAN 35. Untagged PPPoE download also passed with NSS CoDel. |
| DS-Lite (TUNIPIP6) | Opt-in. Native QinQ WAN, Ethernet LAN, bidirectional IPv4 UDP across an IPv6 AFTR underlay, inner and outer NSS counters, and software fallback confirmed. | Unvalidated |
| TUN6RD / GRE / L2TPv2 / PPTP / VXLAN | Excluded by current hierarchy mapping; no device acceptance | Excluded by current hierarchy mapping; no device acceptance |
| MAP-T | Disabled, unvalidated | Disabled, unvalidated |
| NSS MATCH / MIRROR managers | Disabled, unvalidated | Disabled, unvalidated |
| RMNET / PVXLAN / CLMAP | No device acceptance | No device acceptance |
| NSS IPsec / TLS / DTLS / CAPWAP | No device acceptance | No device acceptance |
| Bond/LAG acceleration | Unvalidated; no two-member peer test | Unvalidated |

Ordinary Linux VPN, bridge or TLS operation does not establish acceleration by
the corresponding NSS engine. Switch ACL, mirror and multicast tests below
also use a different engine from the NSS managers above.

The initial QinQ L2 path admits known unicast between one Wi-Fi port and one
DSA port in the same VLAN-unaware bridge. Both MACs must currently resolve to
the selected forwarding ports. FDB changes and bridge-port lifecycle/policy
events invalidate rules. For VLAN-filtering bridges, the ported IPv4/IPv6
frontends also recognize one untagged Wi-Fi access VLAN and a wired port
carrying that VID tagged. The live packet interfaces, access PVID, trunk
membership and both VID-qualified FDB entries must agree. The trunk may
carry other VIDs. MST, multiple Wi-Fi VLANs, hairpin, isolated/locked ports
and unsupported hierarchies retain host forwarding. This extension has host
coverage and awaits on-device acceptance. Same-switch LAN traffic retains
switch forwarding. Broadcast and discovery remain on their existing bridge
paths. UDP acceptance uses paced, unreliable
WebRTC data channels with small and 1000-byte application messages under the
default classifier policy; it does not establish raw full-MTU or peak UDP
performance. Multi-client L2 acceptance remains open.

On AX3000, `qca8k.qinq_multicast=1` enables the experimental IPv4 routed
path. Configure the IPTV upstream and downstream in the multicast routing
daemon. The downstream is one VLAN-unaware wired bridge with IGMPv2
snooping and a local querier. Linux supplies the receiver set and the
switch driver supplies the QinQ tags for one NSS output.

The CR881x switch backend is in commit `09146266151` on
`nss-experiment`. To reproduce the tagged test, combine that backend with
the tagged ECM ingress patch and build with
`CONFIG_DSA_YT921X_QINQ_MULTICAST=y`. Such builds pass `qinq_multicast=1` when the driver loads. This reserves ACL block 46 for
up to two IPv4 groups and leaves the ordinary QinQ steering rules in block 47.
Each rule matches CPU8, private S-VID 4000, the native bridge C-VID and the
full IPv4 group address. The driver verifies the destination bitmap and
publishes the path only for the complete receiver set. Membership or policy
changes invalidate the path and trigger reconciliation. Extra groups use Linux
forwarding.
The default profile leaves the experimental backend disabled.

The CR881x check used `igmpproxy` and the default ECM policy. Exact ECM
rules and NSS TX counts confirmed one firmware packet per source packet.
LAN1 and LAN3 both received the numbered payloads when subscribed, and a
LAN3 wire capture confirmed untagged delivery. Leaving stopped LAN3 traffic
while LAN1 continued. The last leave withdrew the firmware rule. Concurrent
streams and startup behavior still need qualification.

ECM resolves the upstream independently. It can use a native QinQ WAN
port, a standalone QinQ WAN port with one live 802.1Q upper, or a separate
registered NSS Ethernet MAC with or without one 802.1Q upper. For tagged
DSA ingress, the outer tag selects the port and the inner tag carries the
customer VID allowed by that switch's direct-VLAN policy. Ingress and egress
must use distinct NSS physical interfaces. On CR881x, WAN VLAN 35 passed
join, explicit IGMPv2 leave, rejoin and final rule withdrawal with two wired
receivers. Each steady-state phase delivered all 250 numbered packets to
each subscribed receiver. The AX3000 tagged ingress and separate-MAC paths
await hardware acceptance. Wi-Fi bridge members use software forwarding.

With the default ECM setting `accel_delay_pkts=1`, a verified one-way IPv4
QinQ multicast path can qualify after two software-forwarded packets. With
bridge fast leave, the last receiver leaving withdrew the NSS rule. With
fast leave disabled, NSS retained the rule while Linux retained the
multicast route and withdrew it when Linux removed the route. Use an ECM
module built against the same kernel configuration as the image.

### DS-Lite on CR881x

Build the NSS profile with `ds-lite`, `kmod-ip6-tunnel` and
`kmod-qca-nss-drv-tunipip6`. Append `qinq_dslite=1` to the existing
`options ecm` line in `/etc/modules.conf` before loading ECM. The
parameter defaults to off. The CR881x NSS device tree enables the tunnel
handler. Bind an IPv4-in-IPv6 tunnel to the standalone `wan` device with
fixed local and remote IPv6 endpoints and `encaplimit none`. The test
used a routed IPv4 LAN and NAT44 at the AFTR.

Verify the IPv6 peer over the WAN first. Send distinct UDP payloads in
both directions and capture IPv6 protocol 4 on the AFTR interface. In
`ecm_dump.sh`, check `accel_mode=2` on both the inner IPv4 tuple and the
outer IPv6 endpoint pair. Compare the per-tunnel inner and outer RX/TX
counters in `/sys/kernel/debug/qca-nss-tunipip6/<device>` before and after
traffic. For the software fallback check, delete the tunnel, unload
`qca_nss_tunipip6`, recreate the Linux tunnel and repeat the payload test.
WAN VLAN uppers, PPPoE underlays, dynamic AFTR selection and throughput
remain unqualified.

### Wired WAN QoS

The AX3000 and CR881x NSS profiles include `nss-wan-qos`. Shaper builds
reserve 1 MiB for the firmware pool at boot. Rate limits are disabled by
default. The service shapes upload at the WAN conduit and download on an NSS
IFB. The service uses NSS FQ-CoDel for upload and for downloads on non-PPPoE
WANs. When `network.wan.proto` is `pppoe`, download uses NSS CoDel. It
requires a routed wired WAN on a dedicated QinQ conduit and rejects existing
custom queues on the conduit. The YT9215S switch shaper has separate per-port
controls.

Set rates in kbit/s, with zero for an uncapped direction.

```sh
uci set nss_wan_qos.wan.enabled=1
uci set nss_wan_qos.wan.upload=100000
uci set nss_wan_qos.wan.download=300000
uci commit nss_wan_qos
/etc/init.d/nss-wan-qos restart
```

Use `tc -s qdisc show dev eth0` and `tc -s qdisc show dev ifb-nss-wan`
to inspect shaping on the default WAN conduit. Disable rate limits and
reload the service to remove its queues. AX3000 WAN VLAN 35 kept both
IPv4 TCP flows accelerated under simultaneous caps and returned to uncapped
rates after the queues were removed.

On AX3000, two alternating on/off comparisons used a lab WAN bottleneck of
100 Mbps in each direction. Under simultaneous accelerated IPv4 TCP upload
and download, 80 Mbps NSS FQ-CoDel caps reduced p95 UDP round-trip latency
from about 113 ms to 3–4 ms. Idle p95 was about 3 ms. This check used the
native WAN with a fixed upstream queue and a small forwarded UDP echo flow.

On CR881x, the same test used an 80 Mbps lab WAN bottleneck and 64 Mbps
NSS FQ-CoDel caps, with a 100 Mbps LAN client link. Across two runs, p95 UDP
round-trip latency fell from 76–112 ms to about 4.7 ms. Simultaneous shaped
TCP upload and download sustained about 60 Mbps each, with ECM acceleration
and activity on both NSS queues.

On CR881x with a gigabit LAN client, tagged WAN VLAN 35 yielded 92 Mbps
upload and 189 Mbps download at 100/200 Mbps caps using FQ-CoDel. One PPPoE
session over VLAN 35 yielded 83/256 Mbps at 100/300 Mbps caps, with FQ-CoDel
on upload and CoDel on download. Both TCP flows were accelerated together,
both queues carried traffic, and uncapped rates returned after removal.

On AX3000 with firmware 12.2, NSS FQ-CoDel on the download IFB counted
roughly twice the packets reported by the NSS IGS node for accelerated
PPPoE. At a 300 Mbps cap, routed IPv4 TCP download reached about 142 Mbps
with FQ-CoDel and 284 Mbps with CoDel on untagged PPPoE. The service selected
CoDel for PPPoE on VLAN 35, where simultaneous 100 Mbps upload and 300 Mbps
download caps yielded 90 and 257 Mbps with both flows still accelerated.
CR881x also passes simultaneous accelerated upload and download on untagged
PPPoE and PPPoE over VLAN4094. With 100/200 Mbps caps, both paths reach about
86/172 Mbps with active FQ-CoDel upload and CoDel download queues. Removing
the queues restores uncapped rates. VLAN4094 coverage is one IPv4 session;
concurrent PPPoE sessions under shaping remain unvalidated.

## Switch offload and driver controls

| Feature | CR881x / YT9215S | AX3000 / QCA8337 |
| --- | --- | --- |
| LAN-to-LAN hardware switching | Confirmed | Confirmed, including customer VLAN35 switching near 1 Gbps |
| Customer VLAN membership, PVID and tagged/untagged egress | Confirmed in the tested matrix | Confirmed, including withdrawal/re-add and filtering transitions |
| FDB/MDB forwarding domains | Confirmed in the tested matrix | Confirmed after the bridge-database isolation fix, including two separate bridges |
| CPU-originated QinQ traffic without a steering match | Dropped in the tested invalid-tag and wrong-conduit cases. | The default CPU rule selects an empty destination. Wrong-port SVID and withdrawn customer membership cases are covered. |
| Same-switch bridged IPTV from WAN to TV ports | Unvalidated | Unvalidated |
| Switch replication of CPU-injected QinQ multicast | Confirmed on `nss-experiment` for one accelerated IPv4 stream to LAN1 and LAN3. The switch delivered one untagged copy per subscribed port during steady forwarding. | An exact ACL bitmap replicated QinQ frames from both host injection and NSS. Changing the bitmap changed the receivers under the same NSS rule. Ordinary MDB lookup did not forward the tested CPU frames. |
| Switch STP/MST forwarding under QinQ | CIST blocking and per-VLAN MST blocking confirmed. | Full STP convergence and per-VLAN MST remain unvalidated. The native bridge port-state test above covers ECM teardown and peer delivery. |
| Hardware ingress ACL/policing, mirroring and TBF shaping | Selected paths confirmed | Comparable QinQ control coverage unvalidated; transport ACLs alone do not establish it |
| Strict-priority / weighted contention | Acceptance incomplete | Unvalidated |

The YT9215S has 48 ACL blocks of eight slots each. Native QinQ reserves block
47 for its four steering rules, leaving 376 slots. On `nss-experiment`, the
opt-in CR881x routed IPTV backend reserves a second block. A rule that needs
several slots must fit in one block. The allocator returns `ENOSPC` when it cannot
fit the rule. Live full-table testing remains open. The QCA8337 uses a
separate allocation for [CPU steering and customer VLAN rows](ax3000/qinq-bringup.md#switch-programming).

The shared QinQ switchdev handler blocks new lookups and requests ECM
invalidation on port VLAN removal. On CR881x beta r5, removing LAN3's tagged
VLAN 35 membership retired the active routed IPv4 UDP rule and stopped
delivery from the wired WAN peer while the bridge VLAN upper stayed up.
Re-adding the membership restored delivery and created a new accelerated
rule for the same flow. The active routed flow test remains open on AX3000.

The full [YT921x driver inventory](../README.yt921x.md) covers additional
switch features. Its DONE baseline does not imply every NSS/QinQ combination
has been retested. Hardware switching can bypass both Linux and NSS; CPU packet
captures alone cannot measure all offloaded traffic.

## Remaining qualification and references

Dual-radio peak capacity, larger client counts on both devices, 802.11r
handoff and long-duration memory testing remain open. Single cold and warm
starts passed in the tested configurations. CR881x on beta r5 recovered SSH,
all eight expected QinQ nodes and NSS-accelerated IPv4 UDP between wired
LAN and WAN peers after five consecutive warm reboots. Repeated warm reboots
and a cold start with a VLAN-aware bridge remain open on AX3000.

- CR881x: [NSS feature details](cr881x/nss-feature-matrix.md),
  [Wi-Fi coverage](cr881x/nss-qosmio-wifi.md),
  [PPPoE coverage](cr881x/nss-pppoe.md) and
  [daily packet delivery](cr881x/nss-qinq-daily-traffic.md).
- AX3000: [QCA8337 QinQ implementation and validation limits](ax3000/qinq-bringup.md).

## Building NSS images

From a fresh checkout of this repository, use the profile for your device.
The example uses the [CR881x profile](../configs/xiaomi_cr881x_nss_qosmio.config).
For AX3000, use the [AX3000 profile](../configs/redmi_ax3000_nss.config).
The feed update applies the repository's NSS patches automatically.

Public releases use the shared profiles and the default feeds. They include
LuCI with the Bootstrap theme. In a fresh checkout, run:

```sh
./scripts/feeds update -a &&
./scripts/feeds install -a &&
cp configs/xiaomi_cr881x_nss_qosmio.config .config &&
make release
```

IPQ50xx builds that enable NSS default to the tested firmware **12.2**.
Both profiles also select LOW NSS memory, QinQ and the ath11k 256 MiB
profiles with small buffers. If you keep an older
`.config`, select firmware 12.2 in `make menuconfig` before building.
`make defconfig` preserves an explicit firmware choice. The build check
rejects firmware 11.4 on IPQ50xx when the NSS driver is selected because
its driver and patch directory lack Linux 6.18 compatibility.

Binary package repositories default to ImmortalWrt snapshots. Custom kernel
modules require the repository produced for the matching firmware build;
`CONFIG_VERSION_REPO` selects a self-hosted build repository. Optional extra
URLs belong in `/etc/apk/repositories.d/customfeeds.list`.

### Private releases

Use a separate build checkout with the same device profile. In that checkout,
copy `feeds.conf.default` to the build-local `feeds.conf` and append these two
lines, substituting absolute paths to clean Git checkouts of the private feeds:

```text
src-link zcoptheme /absolute/path/to/luci-theme-zcop
src-link zcore /absolute/path/to/zcore
```

Save `CONFIG_ZCOP_DASHBOARD=y` in your private device profile, or enable
**Build with the private Zcop dashboard** in `make menuconfig`. Build with
the desired revisions checked out in both feeds:

```sh
./scripts/feeds update -a &&
./scripts/feeds install -a &&
cp /path/to/private-device.config .config &&
make release
```

Automation can use `make release` with either saved profile. An unset or
disabled `CONFIG_ZCOP_DASHBOARD` selects the public edition. Plain `make`
also starts a release build when the private option is enabled. An explicit
`zcop_dashboard=Y` or `N` overrides the profile and saves that choice in
the working `.config`. Use `make release-config` to apply the selection
without compiling.

Private preparation selects and cleans the Zcop theme, dashboard and Zcore
backend. The manifest check verifies their versions and both feed revisions.
Keep the release record with the build's `feeds.buildinfo`.
