#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only

state=/var/run/nss-wan-qos
ifb=ifb-nss-wan
sys=/sys/class/net

error() {
	logger -t nss-wan-qos "$*"
	echo "$*" >&2
	return 1
}

wan_conduit() {
	local dev port index path link tag

	dev="$(uci -q get network.wan.device)" || return 1
	port="${dev%%.*}"
	case "$port" in ''|*[!a-zA-Z0-9_-]*) return 1 ;; esac
	[ ! -e "$sys/$port/master" ] || return 1
	index="$(cat "$sys/$port/iflink" 2>/dev/null)" || return 1

	for path in "$sys"/*; do
		[ "$(cat "$path/ifindex" 2>/dev/null)" = "$index" ] || continue
		tag="$(cat "$path/dsa/tagging" 2>/dev/null)"
		case "$tag" in qca-qinq|yt921x-qinq) ;; *) return 1 ;; esac
		link="${path##*/}"
		break
	done
	[ -n "$link" ] && [ "$link" != "$port" ] || return 1

	for path in "$sys"/*; do
		case "${path##*/}" in "$port"|"$link") continue ;; esac
		[ "$(cat "$path/iflink" 2>/dev/null)" != "$index" ] || return 1
	done
	echo "$link"
}

valid_rate() {
	case "$1" in ''|*[!0-9]*) return 1 ;; esac
	[ "${#1}" -le 7 ] && [ "$1" -le 1000000 ]
}

valid_overhead() {
	case "$1" in ''|*[!0-9]*) return 1 ;; esac
	[ "${#1}" -le 5 ] && [ "$1" -le 65535 ]
}

clear_queues() {
	local dev queues filters

	[ -r "$state/conduit" ] || return 0
	read -r dev < "$state/conduit"
	if [ -e "$state/ifb" ] && [ -d "$sys/$ifb" ]; then
		queues="$(tc qdisc show dev "$ifb")" || return 1
		if echo "$queues" | grep -Eq '^qdisc (nsstbl|nsshtb) 7076: root'; then
			tc qdisc del dev "$ifb" root || return 1
		fi
	fi
	if [ -d "$sys/$dev" ]; then
		queues="$(tc qdisc show dev "$dev")" || return 1
		if [ -e "$state/ingress" ] && echo "$queues" | grep -q '^qdisc ingress ffff:'; then
			filters="$(tc filter show dev "$dev" parent ffff:)" || return 1
			if echo "$filters" | grep -q "nssmirred.* to device $ifb)"; then
				tc filter del dev "$dev" parent ffff: protocol all pref 49152 || return 1
			fi
			filters="$(tc filter show dev "$dev" parent ffff:)" || return 1
			[ -n "$filters" ] || tc qdisc del dev "$dev" ingress || return 1
		fi
		if [ -e "$state/egress" ] && echo "$queues" | grep -Eq '^qdisc (nsstbl|nsshtb) 7072: root'; then
			tc qdisc del dev "$dev" root || return 1
		fi
	fi
	if [ -e "$state/ifb" ] && [ -d "$sys/$ifb" ]; then
		ip link del dev "$ifb" || return 1
	fi
	rm -f "$state/conduit" "$state/ingress" "$state/egress" "$state/ifb" "$state/settings"
	rmdir "$state"
}

shaper_queue() {
	local dev="$1" parent="$2" handle="$3" kind="$4"
	shift 4
	tc qdisc add dev "$dev" parent "$parent:1" handle "$handle:" "$kind" \
		target 5ms interval 100ms limit 256 set_default "$@"
}

shaper_root() {
	local dev="$1" handle="$2" rate="$3" mtu="$4" overhead="$5" owner="$6"

	if [ "$overhead" -gt 0 ]; then
		tc qdisc add dev "$dev" root handle "$handle:" nsshtb accel_mode 0 || return 1
	else
		tc qdisc add dev "$dev" root handle "$handle:" nsstbl rate "${rate}kbit" \
			burst 128kb mtu "$mtu" || return 1
	fi
	if ! touch "$state/$owner"; then
		tc qdisc del dev "$dev" root handle "$handle:"
		return 1
	fi
	[ "$overhead" -gt 0 ] || return 0
	tc class add dev "$dev" parent "$handle:" classid "$handle:1" nsshtb \
		rate "${rate}kbit" burst 128kb crate "${rate}kbit" cburst 128kb overhead "$overhead"
}

shaper_present() {
	local dev="$1" root="$2" child="$3" kind="$4" overhead="$5" queues bucket=nsstbl

	[ "$overhead" -eq 0 ] || bucket=nsshtb
	queues="$(tc qdisc show dev "$dev")" || return 1
	echo "$queues" | grep -q "^qdisc $bucket $root: root" &&
		echo "$queues" | grep -Eq "^qdisc $kind $child: parent $root:1( |$)"
}

install_queues() {
	local dev="$1" up="$2" down="$3" mtu="$4" down_queue="$5" up_overhead="$6" down_overhead="$7"

	modprobe qca-nss-qdisc || return 1
	if [ "$down" -gt 0 ]; then
		modprobe ifb && modprobe act_nssmirred || return 1
		ip link add "$ifb" type ifb || return 1
		touch "$state/ifb"
		ip link set dev "$ifb" up || return 1
		tc qdisc add dev "$dev" handle ffff: ingress || return 1
		touch "$state/ingress"
		# The redirect registers the IFB as an NSS ingress interface.
		tc filter add dev "$dev" parent ffff: protocol all pref 49152 \
			u32 match u32 0 0 action nssmirred redirect dev "$ifb" fromdev "$dev" || return 1
		shaper_root "$ifb" 7076 "$down" "$mtu" "$down_overhead" ifb || return 1
		if [ "$down_queue" = nsscodel ]; then
			shaper_queue "$ifb" 7076 7077 nsscodel || return 1
		else
			shaper_queue "$ifb" 7076 7077 nssfq_codel flows 256 || return 1
		fi
	fi
	[ "$up" -gt 0 ] || return 0
	shaper_root "$dev" 7072 "$up" "$mtu" "$up_overhead" egress || return 1
	shaper_queue "$dev" 7072 7073 nssfq_codel flows 256
}

apply() {
	local up down up_overhead down_overhead dev queues mtu down_queue=nssfq_codel settings

	if [ "$(uci -q get nss_wan_qos.wan.enabled)" != 1 ]; then
		clear_queues
		return
	fi
	up="$(uci -q get nss_wan_qos.wan.upload)"
	down="$(uci -q get nss_wan_qos.wan.download)"
	valid_rate "$up" && valid_rate "$down" || { error "Invalid WAN rate in kbit/s"; return 1; }
	if [ "$up" -eq 0 ] && [ "$down" -eq 0 ]; then
		clear_queues
		return
	fi
	up_overhead="$(uci -q get nss_wan_qos.wan.upload_overhead)" || up_overhead=0
	down_overhead="$(uci -q get nss_wan_qos.wan.download_overhead)" || down_overhead=0
	valid_overhead "$up_overhead" && valid_overhead "$down_overhead" || {
		error "Invalid WAN overhead in bytes per packet"
		return 1
	}
	dev="$(wan_conduit)" || {
		clear_queues
		error "WAN QoS requires a routed port on a dedicated QinQ conduit"
		return 1
	}
	mtu="$(cat "$sys/$dev/mtu")" || return 1
	mtu=$((mtu + 64))
	# NSS FQ-CoDel charges accelerated PPPoE download traffic twice.
	if [ "$down" -gt 0 ] && [ "$(uci -q get network.wan.proto)" = pppoe ]; then
		down_queue=nsscodel
	fi
	settings="$dev $up $down $mtu $down_queue $up_overhead $down_overhead"
	if [ -r "$state/settings" ] && [ "$(cat "$state/settings")" = "$settings" ]; then
		queues="$(tc qdisc show dev "$dev")" || return 1
		if { [ "$up" -eq 0 ] || shaper_present "$dev" 7072 7073 nssfq_codel "$up_overhead"; } &&
		   { [ "$down" -eq 0 ] || { [ -d "$sys/$ifb" ] &&
			echo "$queues" | grep -q '^qdisc ingress ffff:' &&
			shaper_present "$ifb" 7076 7077 "$down_queue" "$down_overhead"; }; }; then
			return 0
		fi
	fi
	clear_queues || return 1
	queues="$(tc qdisc show dev "$dev")" || return 1
	if [ "$up" -gt 0 ] && echo "$queues" | grep ' root' | grep -vq ' 0: root'; then
		error "Custom root qdisc on $dev"
		return 1
	fi
	if [ "$down" -gt 0 ] && {
		[ -e "$sys/$ifb" ] || echo "$queues" | grep -Eq '^qdisc (ingress|clsact) ';
	}; then
		error "Existing ingress shaper on $dev or device $ifb"
		return 1
	fi
	mkdir -m 700 "$state" || return 1
	echo "$dev" > "$state/conduit"
	if ! install_queues "$dev" "$up" "$down" "$mtu" "$down_queue" "$up_overhead" "$down_overhead"; then
		clear_queues
		error "Failed to configure NSS WAN queues on $dev"
		return 1
	fi
	echo "$settings" > "$state/settings"
}

exec 9>/var/lock/nss-wan-qos.lock
flock -x 9 || exit 1
case "$1" in
	apply) apply ;;
	clear) clear_queues ;;
	*) exit 1 ;;
esac
