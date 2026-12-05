#!/usr/bin/env bash
# Deploy Sigil Flipper UI (sigil_ui) + CLI (sigil) to CardputerZero over SSH.
#   SIGIL_SSH_PASS=... tools/deploy.sh [--run]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEVICE="${SIGIL_DEVICE:-user@cardputerzero.local}"
REMOTE_DIR="${SIGIL_REMOTE_DIR:-~/sigil}"

CLI_BIN="${ROOT}/dist/device/sigil"
UI_BIN="${ROOT}/dist/device/sigil_ui"

[[ -f "${CLI_BIN}" && -f "${UI_BIN}" ]] || {
    echo "missing device binaries in dist/device/; run: tools/build.sh device" >&2
    exit 1
}

SSH=(ssh -o StrictHostKeyChecking=accept-new)
if [[ -n "${SIGIL_SSH_PASS:-}" ]]; then
    export SSHPASS="${SIGIL_SSH_PASS}"
    SSH=(sshpass -e "${SSH[@]}")
fi

retry() {
    local attempt
    for attempt in 1 2 3 4; do
        if "$@"; then return 0; fi
        sleep 1
    done
    echo "ssh failed after 4 attempts: $*" >&2
    return 1
}

retry "${SSH[@]}" "${DEVICE}" "mkdir -p ${REMOTE_DIR}/ui ${REMOTE_DIR}/saved ${REMOTE_DIR}/keys"
retry "${SSH[@]}" "${DEVICE}" "cat > ${REMOTE_DIR}/sigil" < "${CLI_BIN}"
retry "${SSH[@]}" "${DEVICE}" "cat > ${REMOTE_DIR}/ui/sigil_ui" < "${UI_BIN}"
retry "${SSH[@]}" "${DEVICE}" "cat > ${REMOTE_DIR}/ui/run.sh" < "${ROOT}/device-ui/run.sh"
if [[ -f "${ROOT}/keys/mct-extended-std.keys" ]]; then
    retry "${SSH[@]}" "${DEVICE}" "cat > ${REMOTE_DIR}/keys/mct-extended-std.keys" < "${ROOT}/keys/mct-extended-std.keys"
fi
retry "${SSH[@]}" "${DEVICE}" "chmod +x ${REMOTE_DIR}/sigil ${REMOTE_DIR}/ui/sigil_ui ${REMOTE_DIR}/ui/run.sh"

if [[ "${1:-}" == "--run" ]]; then
    "${SSH[@]}" "${DEVICE}" "cd ${REMOTE_DIR} && ./sigil selftest"
fi

echo "Deployed CLI (${REMOTE_DIR}/sigil) and Flipper UI (${REMOTE_DIR}/ui/sigil_ui) to ${DEVICE}"
