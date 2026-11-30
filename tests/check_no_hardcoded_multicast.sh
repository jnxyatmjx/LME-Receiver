#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="${1:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}"

# Enforce DESIGN section 3.1 hard rule:
# No C/C++ header or source file in include/, src/, or tests/ may contain:
#   1. Any IPv4 multicast address literal (224.0.0.0 - 239.255.255.255), or
#   2. Fixed LME multicast UDP port literals (61000 or 51000).
MCAST_IP_REGEX='(22[4-9]|23[0-9])\.[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}'
FIXED_PORT_REGEX='(^|[^0-9])(61000|51000)([^0-9]|$)'

FAIL=0

if grep -rnE --include='*.h' --include='*.hpp' --include='*.c' --include='*.cpp' \
    "$MCAST_IP_REGEX" "$ROOT_DIR/include" "$ROOT_DIR/src" "$ROOT_DIR/tests"; then
    echo "ERROR: Hardcoded IPv4 multicast address literal detected in C/C++ source/test files!" >&2
    FAIL=1
fi

if grep -rnE --include='*.h' --include='*.hpp' --include='*.c' --include='*.cpp' \
    "$FIXED_PORT_REGEX" "$ROOT_DIR/include" "$ROOT_DIR/src" "$ROOT_DIR/tests"; then
    echo "ERROR: Hardcoded fixed LME multicast port literal detected in C/C++ source/test files!" >&2
    FAIL=1
fi

if [[ "$FAIL" -ne 0 ]]; then
    exit 1
fi

echo "PASS: Zero hardcoded multicast IPs or fixed multicast ports in include/, src/, tests/."
