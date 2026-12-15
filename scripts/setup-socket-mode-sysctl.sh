#!/usr/bin/env bash
# Purpose:
#   Configure, persist, and verify Linux kernel sysctl settings required to run
#   lme-receiver in standard UDP socket mode (receiver_mode: "socket").
#
# rp_filter failure mode:
#   With rp_filter=1 (strict reverse path filtering), fib_validate_source() drops asymmetrically routed
#   LME multicast packets after AF_PACKET capture (tcpdump sees UDP 61000) and after IGMP joins succeed,
#   leaving rx_frames=0 (CHANNEL_BLACKOUT, TcpExtIPReversePathFilter rising). Set rp_filter=0 on all, default, and every interface.
#
# Usage:
#   sudo ./scripts/setup-socket-mode-sysctl.sh [--dry-run] [-h|--help]

set -euo pipefail

export PATH="${PATH}:/usr/sbin:/sbin"

readonly SYSCTL_CONF="/etc/sysctl.d/99-lme.conf"
readonly TARGET_IGMP_MAX_MEMBERSHIPS="64"
readonly TARGET_RMEM_MAX="8388608"
readonly TARGET_RMEM_DEFAULT="8388608"
readonly TARGET_RP_FILTER="0"

usage() {
    cat <<'EOF'
Usage: sudo ./scripts/setup-socket-mode-sysctl.sh [--dry-run] [-h|--help]

Configure and persist Linux kernel sysctl prerequisites for lme-receiver socket mode:
  - net.ipv4.igmp_max_memberships = 64
  - net.core.rmem_max             = 8388608
  - net.core.rmem_default         = 8388608
  - net.ipv4.conf.all.rp_filter     = 0
  - net.ipv4.conf.default.rp_filter = 0
  - net.ipv4.conf.<iface>.rp_filter = 0  (for every non-loopback interface in /sys/class/net)

Options:
  --dry-run   Print detected interfaces, sysctl -w commands, and /etc/sysctl.d/99-lme.conf
              contents without modifying runtime kernel state or files on disk.
  -h, --help  Show this help text and exit.
EOF
}

DRY_RUN=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        --dry-run)
            DRY_RUN=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "ERROR: Unknown argument: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

if [[ "${DRY_RUN}" -eq 0 && "${EUID}" -ne 0 ]]; then
    echo "ERROR: ${0} must be run as root (current EUID=${EUID}). Re-run with sudo, or pass --dry-run." >&2
    exit 1
fi

if ! command -v sysctl >/dev/null 2>&1; then
    echo "ERROR: 'sysctl' command not found in PATH (${PATH})." >&2
    exit 1
fi

# Auto-detect all non-loopback network interfaces from /sys/class/net in deterministic C-locale order.
# Using -d follows interface symlinks while skipping regular files such as bonding_masters.
INTERFACES=()
while IFS= read -r entry; do
    [[ -n "${entry}" && -d "${entry}" ]] || continue
    iface="${entry##*/}"
    [[ "${iface}" == "lo" ]] && continue
    [[ -f "/proc/sys/net/ipv4/conf/${iface}/rp_filter" ]] || continue
    INTERFACES+=("${iface}")
done < <(LC_ALL=C compgen -G "/sys/class/net/*" | LC_ALL=C sort || true)

if [[ "${#INTERFACES[@]}" -eq 0 ]]; then
    echo "WARN: No non-loopback interfaces detected under /sys/class/net." >&2
fi

SETTINGS_KEYS=(
    "net.ipv4.igmp_max_memberships"
    "net.core.rmem_max"
    "net.core.rmem_default"
    "net.ipv4.conf.all.rp_filter"
    "net.ipv4.conf.default.rp_filter"
)
SETTINGS_VALUES=(
    "${TARGET_IGMP_MAX_MEMBERSHIPS}"
    "${TARGET_RMEM_MAX}"
    "${TARGET_RMEM_DEFAULT}"
    "${TARGET_RP_FILTER}"
    "${TARGET_RP_FILTER}"
)

for iface in "${INTERFACES[@]}"; do
    # In sysctl keys, dots inside VLAN/subinterface names map to '/' under /proc/sys/net/ipv4/conf/.
    sysctl_iface="${iface//./\/}"
    SETTINGS_KEYS+=("net.ipv4.conf.${sysctl_iface}.rp_filter")
    SETTINGS_VALUES+=("${TARGET_RP_FILTER}")
done

render_sysctl_conf() {
    cat <<EOF
# Managed by lme-receiver scripts/setup-socket-mode-sysctl.sh
# Kernel prerequisites for LMEsource v4 UDP multicast reception in socket mode.

# Allow >= 48 multicast group memberships on a single shared-port UDP socket (default: 20).
net.ipv4.igmp_max_memberships = ${TARGET_IGMP_MAX_MEMBERSHIPS}

# Allow 4 MiB SO_RCVBUF requests (kernel doubles to 8 MiB) for LME opening bursts (>100 Mbps).
net.core.rmem_max = ${TARGET_RMEM_MAX}
net.core.rmem_default = ${TARGET_RMEM_DEFAULT}

# Disable reverse path filtering for asymmetric LME multicast source routing.
# Effective value is max(all, <iface>); default only applies to future interfaces.
net.ipv4.conf.all.rp_filter = ${TARGET_RP_FILTER}
net.ipv4.conf.default.rp_filter = ${TARGET_RP_FILTER}
EOF
    for iface in "${INTERFACES[@]}"; do
        sysctl_iface="${iface//./\/}"
        printf 'net.ipv4.conf.%s.rp_filter = %s\n' "${sysctl_iface}" "${TARGET_RP_FILTER}"
    done
}

if [[ "${DRY_RUN}" -eq 1 ]]; then
    echo "[DRY-RUN] Detected non-loopback interfaces (${#INTERFACES[@]}): ${INTERFACES[*]:-<none>}"
    echo
    echo "[DRY-RUN] Runtime commands that would be executed:"
    for i in "${!SETTINGS_KEYS[@]}"; do
        printf '  sysctl -w %s=%s\n' "${SETTINGS_KEYS[$i]}" "${SETTINGS_VALUES[$i]}"
    done
    echo
    echo "[DRY-RUN] Full content that would be written to ${SYSCTL_CONF}:"
    echo "------------------------------------------------------------------------"
    render_sysctl_conf
    echo "------------------------------------------------------------------------"
    echo
    echo "[DRY-RUN] Current live values (no changes applied):"
    printf '  %-44s %-10s %-10s\n' "SETTING" "TARGET" "CURRENT"
    printf '  %-44s %-10s %-10s\n' "--------------------------------------------" "----------" "----------"
    for i in "${!SETTINGS_KEYS[@]}"; do
        key="${SETTINGS_KEYS[$i]}"
        expected="${SETTINGS_VALUES[$i]}"
        current="$(sysctl -n "${key}" 2>/dev/null || echo "<unreadable>")"
        printf '  %-44s %-10s %-10s\n' "${key}" "${expected}" "${current}"
    done
    exit 0
fi

echo "Detected non-loopback interfaces (${#INTERFACES[@]}): ${INTERFACES[*]:-<none>}"
echo "Applying runtime sysctl settings..."
for i in "${!SETTINGS_KEYS[@]}"; do
    sysctl -w "${SETTINGS_KEYS[$i]}=${SETTINGS_VALUES[$i]}" >/dev/null
done

echo "Persisting configuration to ${SYSCTL_CONF}..."
install -d -m 0755 "$(dirname "${SYSCTL_CONF}")"
tmp_conf="$(mktemp "${SYSCTL_CONF}.tmp.XXXXXX")"
trap 'rm -f "${tmp_conf}"' EXIT
render_sysctl_conf >"${tmp_conf}"
chmod 0644 "${tmp_conf}"
mv -f "${tmp_conf}" "${SYSCTL_CONF}"
trap - EXIT

echo
echo "Verifying active kernel sysctl values:"
printf '%-44s %-10s %-10s %-6s\n' "SETTING" "EXPECTED" "ACTUAL" "STATUS"
printf '%-44s %-10s %-10s %-6s\n' "--------------------------------------------" "----------" "----------" "------"

MISMATCHES=0
for i in "${!SETTINGS_KEYS[@]}"; do
    key="${SETTINGS_KEYS[$i]}"
    expected="${SETTINGS_VALUES[$i]}"
    actual="$(sysctl -n "${key}" 2>/dev/null || echo "<error>")"
    if [[ "${actual}" == "${expected}" ]]; then
        status="OK"
    else
        status="FAIL"
        MISMATCHES=$((MISMATCHES + 1))
    fi
    printf '%-44s %-10s %-10s %-6s\n' "${key}" "${expected}" "${actual}" "${status}"
done

echo
if [[ "${MISMATCHES}" -ne 0 ]]; then
    echo "ERROR: ${MISMATCHES} sysctl setting(s) did not match expected values." >&2
    exit 1
fi

echo "All ${#SETTINGS_KEYS[@]} socket-mode sysctl settings applied, persisted to ${SYSCTL_CONF}, and verified."
