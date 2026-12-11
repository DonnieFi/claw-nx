#!/usr/bin/env bash
# Materialize a clean ESP-IDF project without exporting a developer's site secrets.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
source_repo=${1:?usage: prepare.sh /path/to/claw-buoy NEW_DIRECTORY}
dest=${2:?supply a new output directory}
base=677cdbe3684c6de892941a63a85486d0b085e611
git -C "$source_repo" cat-file -e "$base^{commit}"
mkdir -- "$dest"
git -C "$source_repo" archive "$base" firmware/esp-openclaw-node | tar -xf - -C "$dest"
(
  cd "$dest"
  # git apply from a subdirectory of an unrelated checkout can silently skip paths.
  for change in compact lan; do
    patch --no-backup-if-mismatch --batch --forward --fuzz=0 -p1 < "$here/$change.diff"
  done
  main=firmware/esp-openclaw-node/examples/esp32-node/main
  cp -f "$here"/claw_buoy_qnx_lan.{c,h} "$main/"
)
