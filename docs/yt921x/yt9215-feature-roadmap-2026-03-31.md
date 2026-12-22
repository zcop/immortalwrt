# YT9215S Feature Roadmap (CR881x, 2026-03-31)

Historical roadmap; status reviewed 2026-11-09. The March inventory and home
appliance verdict below are the original baseline, not a qualification of
every native NSS/QinQ feature. Use the [driver README](../../README.yt921x.md)
for the established DONE baseline and
[current NSS acceptance status](../cr881x/nss-qosmio-dsa-slices.md#current-acceptance-status)
for the6.18.60 implementation. The old NSS deferral is superseded: wired
IPv4/IPv6 acceleration works while retaining DSA port identity. Advanced
SP/weighted contention tests still fail, and the
[daily delivery/recovery matrix](../cr881x/nss-qinq-daily-traffic.md) is incomplete.

## Scope
- Platform: Xiaomi CR881x (`ipq5018` + `YT9215S`)
- Tree: `backport-6.12` driver path
- Goal: production-ready home appliance behavior, with clear path for optional advanced features

## March 2026 status

### Implemented Driver Surface (Full)
- Statistics and telemetry:
  - `get_stats64`, `get_strings`, `get_ethtool_stats`, `get_sset_count`
  - `get_eth_mac_stats`, `get_eth_ctrl_stats`, `get_rmon_stats`, `get_pause_stats`
  - QoS runtime telemetry via `ethtool -S` (`qos_*`)
- PHY/EEE and phylink:
  - `set_mac_eee`, `support_eee`
  - phylink `mac_config`, `mac_link_up`, `mac_link_down`, `phylink_get_caps`
- Traffic control:
  - `port_setup_tc` for `mqprio`, `ets`, `tbf` (port + queue)
  - `port_policer_add`, `port_policer_del`
  - `cls_flower_add`, `cls_flower_del`, `cls_flower_stats` (current scoped offload)
- DCB QoS control:
  - `port_get_default_prio`, `port_set_default_prio`
  - `port_get_apptrust`, `port_set_apptrust`
  - `port_get_dscp_prio`, `port_add_dscp_prio`, `port_del_dscp_prio`
- Switching / bridge / VLAN / multicast:
  - `port_bridge_join`, `port_bridge_leave`, `port_bridge_flags`, `port_pre_bridge_flags`
  - `port_vlan_add`, `port_vlan_del`, `port_vlan_filtering`
  - `port_mdb_add`, `port_mdb_del`
- FDB and aging:
  - `port_fdb_add`, `port_fdb_del`, `port_fdb_dump`
  - `port_fast_age`, `set_ageing_time`
- Port features:
  - `port_setup`, `port_enable`, `port_disable`
  - `port_change_conduit`
  - `port_change_mtu`, `port_max_mtu`
  - `get_tag_protocol`
- Topology and advanced switching:
  - LAG: `port_lag_join`, `port_lag_leave`
  - STP/MST: `port_stp_state_set`, `port_mst_state_set`, `vlan_msti_set`
  - Mirror: `port_mirror_add`, `port_mirror_del` (+ mirror QoS map control)
- Chip lifecycle:
  - `setup` and shutdown/remove paths tested on CR881x

### Done (Production-Ready)
- DSA core switching:
  - VLAN add/del/filtering
  - FDB add/del/dump
  - MDB add/del
  - bridge join/leave/flags
  - STP + MST hooks
  - LAG join/leave
- Port and conduit handling:
  - primary/secondary CPU conduit model
  - tested stable on CR881x LAN/WAN topology
- Mirror offload:
  - mirror path wired
  - mirror QoS priority-map control wired
- QoS offload (implemented safe subset; strict/weighted ETS acceptance remains open):
  - `mqprio` queue map offload
  - `ets` priority-group transaction path
  - `tbf` offload at port level
  - `tbf` offload at queue level
  - ingress policer offload
  - DSCP/prio mapping via DCB hooks
  - `tc flower` DSCP classification (`ingress`, exact DSCP + `skbedit priority`)
- QoS telemetry:
  - `ethtool -S <port>` exposes `qos_*` fields
  - includes queue map, scheduler state, shaper state, and policer state

### Done (Documented / Reverse-Engineered)
- Large register map coverage for YT9215S control path
- Stock module table-id and field decode for major QoS/mirror/remark blocks
- Port identity and isolation matrix behavior confirmed on CR881x board wiring

## Next (High Value, Reasonable Risk)
- Expand `flower` coverage:
  - add more safe match/action combinations
  - preserve strict reject behavior for unsupported rules
- Improve QoS runtime observability:
  - add additional hardware counters if stable monotonic queue/drop counters are found
  - keep `ethtool -S` as primary user-visible surface
- Egress remark policy hardening:
  - finalize safe policy defaults for DSCP/PCP rewrite paths
  - expose only mappings with deterministic behavior
- CI/regression matrix:
  - add repeatable `tc` test script set for `mqprio`/`ets`/`tbf`/policer/flower

## Optional (Low Priority for Home Appliance)
- Full stock parity for all QoS subfields in `0xe9/0xea` and related scheduler internals
- Deep tuning of unknown QoS-adjacent islands (example: `0x355000..0x355028`)
- Enterprise feature set expansion (complex trust/remark policy stacks)

## Superseded NSS assessment and remaining exclusions
- NSS was deferred in the March roadmap. The later Qosmio/QinQ integration
  now provides wired IPv4/IPv6 acceleration with DSA. Its measured feature
  boundaries and remaining gates are linked above; it is no longer classified
  as impractical for this topology.
- Unsafe write exploration of unknown critical registers:
  - avoid on production branch unless protected by isolated bring-up branch and UART recovery path

## Original March home appliance verdict
- Mark YT9215S integration as **feature-complete for home deployment**.
- Remaining work is mostly observability depth and optional advanced policy expansion, not baseline functionality.
