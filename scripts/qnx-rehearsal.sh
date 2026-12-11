#!/usr/bin/env bash
# Run from a source checkout with a dedicated, already booted QNX quickstart guest.
set -euo pipefail
cd "$(dirname "$0")/.."
target=${1:?usage: scripts/qnx-rehearsal.sh qnxuser@GUEST_IP}
compose=(docker compose -f "${QNX_COMPOSE:-qnx/qemu/compose.yaml}" exec -T qnx)
guest=(ssh -o BatchMode=yes -o ConnectTimeout=5 "$target")
"${guest[@]}" 'test "$(uname -s)" = QNX && test ! -e /dev/clawx && sudo -n true' || {
  echo "Need an idle, dedicated QNX VM with key access and noninteractive sudo." >&2
  exit 1
}
stage=$("${compose[@]}" mktemp -d /tmp/claw-nx.XXXXXX)
dest=$("${guest[@]}" 'mktemp -d /data/home/qnxuser/rehearsal.XXXXXX')
[[ $stage =~ ^/tmp/claw-nx\.[[:alnum:]]+$ && $dest =~ ^/data/home/qnxuser/rehearsal\.[[:alnum:]]+$ ]] || exit 1
echo "SDP: $stage; guest: $dest" >&2
# Only build inputs; never transfer qemu/var, host binaries or .env files.
tar -cf - engine/{include/*.h,src/*.c} qnx/{probe,ingress,buoy,light,outbox,daemon}/{Makefile,*.c} \
  qnx/{ingress,buoy,light,outbox}/*.h qnx/weather_ingress/weather_ingress.py qnx/harness/run_fault_matrix_qnx.py |
  "${compose[@]}" tar -xf - -C "$stage"
"${compose[@]}" bash -ec '
  cd "$1"
  source /root/qnx800/qnxsdp-env.sh
  for d in probe ingress buoy light outbox daemon; do
    make -C qnx/$d x86_64 aarch64le
  done
  make -C qnx/outbox test-x86_64
' _ "$stage" >&2
"${compose[@]}" bash -ec '
  cd "$1/qnx"
  tar -cf - */build/*_x86_64 weather_ingress/weather_ingress.py harness/run_fault_matrix_qnx.py
' _ "$stage" | "${guest[@]}" "cd $dest && tar -xf -"
"${guest[@]}" "cd $dest && python3 -u harness/run_fault_matrix_qnx.py"
