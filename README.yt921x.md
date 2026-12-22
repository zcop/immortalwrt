# YT921x Enhanced DSA Driver README

This document is the feature-focused README for the YT921x switch driver used in this tree.

Scope:
- Driver: `target/linux/generic/files/drivers/net/dsa/yt921x*.{c,h}`
- Taggers: `target/linux/generic/files/net/dsa/tag_yt921x_enhanced.c`,
  `tag_yt921x_8021q.c` and `tag_yt921x_qinq.c`, selected by profile/mode
- Validation baseline: Xiaomi CR881x runtime in this workspace

The CR881x board exposes four external YT9215S copper ports, `lan1` through
`lan3` and `wan`, all using 1G internal PHYs. Its 2.5G link is the internal
YT9215S port 8 to the IPQ5018 GMAC1 CPU trunk. It is not an external 2.5G user
port. The CR881x board DTS enables no USB controller. Feature work and
qualification below are limited to this board topology.

The enhanced driver is built as `yt921x_driver.ko`, using
`motorcomm,yt9215-enhanced` on the local CR881x DTS. Its private tagger module
is `tag_yt921x_enhanced.ko`. The upstream YT921x/YT922x backports remain
separate; the enhanced module parameters and on-wire formats are unchanged.

The native Qosmio NSS/QinQ profile starts automatically on Linux 6.18.60 and
retains DSA port identity. Normal development and release builds use `master`.
Future NSS experiments use `nss-experiment`. See
[current acceptance status](docs/cr881x/nss-qosmio-dsa-slices.md#current-acceptance-status)
and the [daily packet-delivery matrix](docs/cr881x/nss-qinq-daily-traffic.md).
The DONE baseline below is preserved; it does not imply every native-QinQ
combination has been retested. End-to-end9K and two-member LACP are optional
peer-dependent qualification items, and strict/weighted scheduler packet
acceptance remains open.

Key register-map references:
- Canonical map: `docs/yt921x/yt9215-register-map.md`
- Register-map changelog: `docs/yt921x/yt9215-register-map-changelog.md`
- Discovered inventory (includes unresolved addresses): `docs/yt921x/yt9215-discovered-register-inventory-2026-03-16.md`

Important:
- The first major section below is organized in the same feature-family style as the YT9215S datasheet.
- The rest of this README maps those families to implemented driver surfaces.

## YT9215S Key Features (Datasheet Form)

Source: `Collection-Data/motorcom~yt9215s.pdf`
Status semantics used below:
- `DONE`: Implemented and validated on live CR881x dataplane/control-plane tests.
- `CODE READY`: Implemented in driver with user/kernel control surface, but this board cannot fully validate end-to-end behavior.
- `TODO`: Not implemented yet, or implemented partially without sufficient validation.

Board-specific validation note:
- CR881x does not expose per-port LED wiring from YT9215S, so LED-controller code can be `CODE READY` without board-level visual validation.

### High performance nonblocking switch
- 7-port switch architecture - DONE
- Integrated 5x 10/100/1000 PHY - DONE
- IEEE 802.3x flow control/backpressure support - DONE

### Interface
- Embedded 5-port copper PHY block - DONE
- Embedded SerDes interface (2.5G/1G class modes) - DONE
- Embedded extension MAC interface (RGMII/MII/RMII class) - DONE

### Advanced features
- LED output modes - CODE READY
- MDIO/I2C slave and master control interfaces - TODO (MDIO master path is present; I2C/slave path remains unimplemented)
- Interrupt signaling toward external CPU - TODO (board wiring/topology dependent; not wired on current CR881x DTS)
- EEPROM-assisted configuration - TODO (board design dependent; no active EEPROM config path on current CR881x)
- Jumbo frame support (up to 9K class) - DONE

### IEEE 802.3ad link aggregation
- Two LAG groups supported by silicon feature set - DONE

### Security filtering
- Per-port learning control - DONE
- Per-port aging control - DONE
- Unknown DA filtering mask controls - DONE
- Port isolation - DONE
- Broadcast/multicast/unknown-DA storm-control feature family - DONE (live A/B/C validation confirms hardware enforcement with global gate + timeslot init)

### Control, management and statistics
- YT861x internal copper PHYs expose per-pair cable diagnostics through
  `ethtool --cable-test <user-netdev>`. The test temporarily interrupts the link.
- RFC-family MIB coverage (including bridge/RMON classes) - DONE
- Temperature sensor telemetry (DT-gated per board) - CODE READY
- OAM and EEE LLDP feature family - CODE READY
- Loop detection feature family - DONE
- Loop prevention/enforcement feature family - DONE (enforced via corrected STP hardware state mapping and physical loop test)

### Packet process engine
- 802.1Q VLAN with 4K table class - DONE
- Untag/tag decision controls - DONE
- VLAN forwarding/policy controls - DONE
- Port/tag/protocol-based VLAN modes - DONE (runtime controls and VLAN domain/PVID translation path validated)
- Per-port egress VLAN tag/untag controls - DONE
- STP family (802.1D/s/w) - DONE
- MVR feature - DONE
- IVL/SVL/IVL+SVL modes - DONE
- 802.1ad stacking VLAN - DONE
- VLAN translation families (1:1 / 2:1 / 2:2 / N:1 / 1:N) - DONE
- 802.1X access-control (port-based) - DONE
- 802.1X access-control (MAC-based) - DONE
- 802.1X access-control (guest VLAN) - DONE
- ACL rule engine with multi-slice extension model - DONE
- ACL advanced datasheet parity beyond current mapped shapes - TODO
- IGMP/MLD snooping core - DONE
- IGMP/MLD fast-leave - DONE through bridge MDB updates. Linux handles per-port fast leave and the switch has a global control.
- IGMP/MLD router-port policy parity (unknown multicast data path) - DONE
- IGMP/MLD router-port policy parity (IGMP/MLD control frames) - DONE (resolved via Linux bridge snooping/control-plane architecture; `temp offload` verified)
- Mirror feature families (port-based and flow-based) - DONE
- Reserved multicast control family - DONE
- WoL feature family - CODE READY

### Quality of service (QoS)
- Egress Traffic Management (Scheduling & Shaping via `tc mqprio` / `tc ets` / `tc tbf`) - PARTIAL (`mqprio`, queue/port shaping and the ETS transaction path are implemented. Queue selection and shaping have live evidence; strict/weighted ETS contention remains unaccepted)
- Active Queue Management (WRED/RED) - UNSUPPORTED / hardware limitation (no validated silicon support for probabilistic drop math path on this target)
- Buffer Management (tail-drop limit tuning) - TODO (stock-derived buffer/flow-control and queue/group admission defaults are programmed at `0x2801d0`, `0x281000`, `0x301000` and `0x303000`; complete threshold units, queue occupancy/drop accounting and a Linux tuning interface remain unvalidated)
- trTCM class policing families - DONE (ingress policer dataplane path validated on CR881x; release path is enabled. Current DSA core in this tree limits active port policer scope to one port at a time.)
- Multi-source traffic classification - DONE
- 8 unicast queues + 4 multicast queues per port class - DONE

### Microprocessor
- Integrated RISC-V microprocessor in silicon feature set - DONE

## Hardware Offload Highlights

- VLAN offload:
  - bridge VLAN filtering
  - per-port VLAN add/del (PVID/untagged semantics via DSA VLAN path)
  - hardware FDB/MDB forwarding domains tied to VLAN context
- L2 forwarding offload:
  - hardware FDB learning/aging path and fast-age operations
  - MDB hardware multicast replication path
- ACL offload:
  - ingress `tc flower` offload with hardware actions
  - egress port mirroring uses a separate hardware path
  - UDF-backed TTL/hop-limit matching path
- QoS bandwidth offload:
  - queue bandwidth shaping via `tc tbf` offload path
  - shaper telemetry/conversion path aligned to token-level + slot-time model
  - ingress bandwidth policing via DSA policer path (release-enabled; current DSA core limits active scope to one port policer at a time)
  - hardware queue scheduling policies via `mqprio`/`ets`
- Bridge dataplane controls offload:
  - STP/MST state programming
  - bridge flag programming where hardware semantics are supported

## Capability Inventory (Broader Than 13 Targets)

### Switch Bring-Up and Buses
- MDIO-managed switch probing and reset/setup pipeline
- Optional internal MDIO child bus init (`mdio`)
- Optional external MDIO child bus init (`mdio-external`)

### Port and Link Management
- Port setup/enable/disable
- Conduit retarget (`port_change_conduit`)
- MTU control (`port_change_mtu`, `port_max_mtu`)
- Phylink MAC ops (`mac_config`, `mac_link_up`, `mac_link_down`)
- Interface capability advertisement (`phylink_get_caps`)

### L2 Bridge and Forwarding
- Bridge join/leave
- Bridge flags (`learning`, mcast/bcast flood, hairpin, isolation) with strict pre-checks
- STP/MST (`port_stp_state_set`, `port_mst_state_set`, `vlan_msti_set`)
- VLAN filtering/add/del
- FDB add/del/dump, fast age, ageing time
- MDB add/del (hardware multicast group programming)
- LAG join/leave (bounded hardware support)
- Port mirror add/del

### Statistics and Telemetry
- ethtool stats strings/count/data
- MAC/CTRL/RMON/pause statistics surfaces
- 64-bit per-port stats path

### QoS, Trust, and DCB Surfaces
- DCB default priority get/set
- Application trust profile get/set
- DSCP priority mapping add/del/get
- TC offload families:
  - `flower` (ACL)
  - `mqprio`
  - `ets`
  - `tbf`
  - ingress policer add/del path (release; current DSA core limits active scope to one port policer at a time)

CR881x validation scope: unicast PCP0/5 queue selection and queue TBF have
packet-level evidence. Complete ETS/SP scheduling remains open: the experimental
priority-group correction removes the false `0x300400` SP-address assumption,
but strict/weighted contention tests still fail. See
[Slice26](docs/cr881x/nss-qosmio-dsa-slices.md#slice26-in-progress-scheduler-priority-groups)
for the source checks, measured limits and preserved validated fallback.

### ACL Engine Offload (`tc flower`)
- Ingress ACL offload via `tc flower`; general hardware egress flower is rejected with `EOPNOTSUPP` (egress mirroring and shaping use separate hardware paths)
- Lower numeric TC preferences take precedence. The switch exposes 512 order values.
  Use preferences 128 through 65408 in steps of 128, or 65535 for the lowest
  precedence. Other preferences fall back to software or fail with `skip_sw`.
- Actions implemented:
  - drop
  - redirect
  - mirror
  - trap
  - skbedit priority
  - pedit DSCP rewrite (`ip dsfield`, `ip6 traffic_class`)
  - constrained csum-chain acceptance for IPv4 header update form
- Parser behavior is intentionally strict:
  - unsupported shapes are rejected (`-EOPNOTSUPP`/`-EINVAL`)
  - resource exhaustion returns clean `-ENOSPC` (no silent wrap/corruption)

CR881x native QinQ supports the tested flow and port mirrors, including WAN
egress mirroring with an NSS-accelerated flow. Redirect delivered frames within
`br-lan`; redirect to standalone WAN installed in hardware and delivered zero
frames in that fixture. QinQ `tc flower` traps steer to the ingress port's
assigned CPU conduit without a blackhole meter. Linux receives the trapped
frame on the ingress netdev.
Generic forward-and-copy to the CPU has no `tc flower` mapping in this driver.

### ACL UDF Surfaces
- ICMPv4 and ICMPv6 type/code masks share one L4 selector. Supply the matching
  IP family and exact ICMP protocol. Echo identifier matching is unsupported.
- UDF-backed `ip_ttl` / IPv6 hop-limit match path
- UDF selector remap/refcount lifecycle handling
- Strict guardrails for unsupported combined shapes

### Tagger and CPU Conduit Behavior
- Custom DSA tag protocol (`DSA_TAG_PROTO_YT921X`)
- Tagged primary CPU conduit path
- Secondary conduit raw-frame fallback handling
- RX source-port decode and forwarded-mark integration

### Advanced/Engineering Surfaces (Debug Build)
- Full low-level register and table command surface:
  - `reg/int/ext` read-write
  - `tbl info/read/write`
  - `field get/set`
  - raw range dump
- Additional engineering controls exposed via debug commands:
  - unknown flood/action controls
  - ctrlpkt controls (ARP/ND/LLDP/EEE-LLDP)
  - 802.1X VLAN bypass controls
  - RMA policy controls
  - loop-detect register controls
  - WoL register controls
  - storm guard controls
  - ACL chain helper controls

## User-Facing APIs

Primary:
- `bridge` (VLAN/FDB/MDB/bridge flags)
- `tc` (`flower`, `mqprio`, `ets`, `tbf`, policer-related setup paths)
- Standard DSA netdevices/ports
- `devlink` runtime params for VLAN ingress parser mode bits (`vlan_mode_port`, `vlan_mode_ctag`, `vlan_mode_stag`, `vlan_mode_proto`)

Runtime VLAN parser mode (`devlink`) example:
```bash
# discover the devlink handle first
devlink dev show

# show current values
devlink dev param show <handle> name vlan_mode_port
devlink dev param show <handle> name vlan_mode_ctag
devlink dev param show <handle> name vlan_mode_stag
devlink dev param show <handle> name vlan_mode_proto

# set runtime value (true/false)
devlink dev param set <handle> name vlan_mode_ctag value true cmode runtime
devlink dev param set <handle> name vlan_mode_proto value false cmode runtime
```

Behavioral rule:
- Unsupported hardware semantics are intentionally rejected with explicit fast-fail (`-EOPNOTSUPP`, `-EINVAL`, `-ENOSPC`) to avoid silent partial offload.
- Temperature sensor enable is DT-gated (`motorcomm,temp-sensor-supported` / `temp-sensor-supported`); boards without this property keep the sensor path disabled.

## Debug-Only Surfaces

When built with debug support, the driver exposes low-level command interfaces (for bring-up/reverse-engineering/validation), including register/table field inspection and selected control helpers.

Design intent:
- Keep production user path on standard Linux APIs (`bridge`, `tc`, ethtool/DSA paths)
- Keep exploratory silicon knobs behind debug gating

## Known Limits

- Some `tc flower` key combinations that exceed silicon block shape or unsupported match geometry are rejected by design.
- Per-port unknown-unicast flood semantics do not map 1:1 to hardware in all cases; unsupported bridge flag semantics are rejected instead of partially emulated.
- Active queue management (WRED/RED) is not available on this target. Buffer/admission defaults have documented addresses, but tail-drop threshold tuning and full field semantics remain unfinished; the mapped `0x34xxxx` scheduler/shaper blocks must not be treated as unidentified BMU controls.

## Native QinQ compatibility on CR881x

The CPU transport uses an outer S-tag for port identity and one inner C-tag
for the bridge or customer VLAN. PHY negotiation and the switch's physical
port and queue counts use the same hardware as standard DSA.

- Bridge VLANs share the switch table with private transport VIDs. Customer
  membership, PVID, tag stripping and PCP preservation work on admitted VIDs.
  Native QinQ carries one customer C-tag. The LAN and WAN CPU paths support
  IP MTU 1500. For customer S+C through the CPU, use the
  [standard DSA profile](docs/cr881x/standard-dsa-qinq-fallback.md).
- VLAN-unaware bridges use private SVID lookup with a shared bridge FID.
  Learning, port isolation, known multicast replication, bridge-managed IGMP/MLD fast leave
  and router-port forwarding work in that configuration.
- CIST blocking and per-VLAN MST blocking stop switched traffic. The driver
  also maps the Linux `disabled` state to hardware discard so a live link
  stops forwarding. Older builds that program hardware state 0 bypass this
  check.
- CPU-bound control frames can use a different conduit from data. WAN EAPOL
  reaches the WAN netdev through CPU8. This verifies control-frame delivery.
  Bridged 802.1X authentication, guest VLAN assignment and per-action RMA
  forwarding remain open in native QinQ.
- Ingress ACLs, mirrors, policing and the tested port and queue shapers can
  coexist with the reserved QinQ steering rules. Strict and weighted scheduler
  behavior under contention still needs packet validation.
- QinQ rejects joining a LAG when the port has direct customer VLAN uppers.
  Two-link LACP, end-to-end jumbo traffic and vendor-specific MVR and VLAN
  translation combinations require their own validation.

## Useful References

- Live reverse-engineering notes: `docs/yt921x/live/`
