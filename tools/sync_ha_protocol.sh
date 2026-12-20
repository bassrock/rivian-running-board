#!/bin/sh
# Copy the wtctl codec and client into the Home Assistant integration (vendored, no PyPI dependency).
# Run after changing tools/wtctl/wtctl/protocol.py or client.py; CI/tests check the copies are in sync.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
src="$root/tools/wtctl/wtctl"
dst="$root/ha/custom_components/wt_running_board"
rev=$(git -C "$root" rev-parse --short HEAD 2>/dev/null || echo unknown)
for f in protocol.py client.py; do
  {
    printf '# Vendored from tools/wtctl/wtctl/%s by tools/sync_ha_protocol.sh (repo rev %s).\n' "$f" "$rev"
    printf '# Do not edit here: change the source and re-run the script.\n'
    cat "$src/$f"
  } > "$dst/$f"
  echo "synced $f"
done
