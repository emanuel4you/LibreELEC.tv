#!/usr/bin/env bash
set -euo pipefail

REPO_DIR="${1:-$HOME/LibreELEC.tv}"
PKG_DIR="$REPO_DIR/packages/linux-drivers/dreambox-dvb-si2183"
SRC_FILE="$PKG_DIR/sources/si2183_dev.c"
PATCH_DIR="$PKG_DIR/patches"
PATCH_FILE="$PATCH_DIR/0001-g12b-fpga-mux-and-remove-fix.patch"

if [ ! -f "$SRC_FILE" ]; then
  echo "Fehler: $SRC_FILE nicht gefunden." >&2
  exit 1
fi

BACKUP_FILE="${SRC_FILE}.bak.$(date +%Y%m%d_%H%M%S)"
cp -p "$SRC_FILE" "$BACKUP_FILE"
echo "Backup angelegt: $BACKUP_FILE"

mkdir -p "$PATCH_DIR"

# Entfernt doppeltes dvb_frontend_detach() nach dvb_unregister_frontend() in dreambox_dvb_remove()
python3 - "$SRC_FILE" <<'PY'
import pathlib, sys

p = pathlib.Path(sys.argv[1])
lines = p.read_text(encoding="utf-8", errors="replace").splitlines(keepends=True)

in_remove = False
out = []
removed = 0

for line in lines:
    if "dreambox_dvb_remove(" in line:
        in_remove = True
    if in_remove and "dvb_frontend_detach(" in line:
        removed += 1
        continue
    out.append(line)

if removed == 0:
    sys.exit(2)

p.write_text("".join(out), encoding="utf-8")
print(f"Entfernte dvb_frontend_detach()-Zeilen in dreambox_dvb_remove: {removed}")
PY

diff -u "$BACKUP_FILE" "$SRC_FILE" > "$PATCH_FILE" || true
echo "Patch geschrieben nach: $PATCH_FILE"
