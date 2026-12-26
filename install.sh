#!/bin/sh
# oc-midi: Creator 5, in SoC or tunneled mode. No extra packages needed. oc-plugin restarts Klipper at the end.
set -eu
SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
[ -d /usr/data/opencreator/klipper/config ] || { echo "ERROR: oc-midi runs on the Creator 5 with OpenCreator"; exit 1; }
BIN="$SCRIPT_DIR/bin/oc-midi"
[ -f "$BIN" ] || { echo "ERROR: compiled daemon not found: $BIN (build it with make, see README)"; exit 1; }
# already 755 in the repo; only for copies that lost it (scp, Windows)
for f in "$BIN" "$SCRIPT_DIR/bin/oc-midi-service.sh"; do [ -x "$f" ] || chmod 755 "$f"; done
"$BIN" --version >/dev/null || { echo "ERROR: $BIN does not run on this printer"; exit 1; }
OC_PEER_OUT="$(mktemp 2>/dev/null || echo "/tmp/oc-peer.$$")"; export OC_PEER_OUT    # its answers, for the SBC step below
# Other side (SoC / SBC), mDNS, API Server and Mode Monitor: asks, and installs only what is missing. Never fatal.
sh "$SCRIPT_DIR/scripts/oc-peer.sh" soc "${1:-}" || true
"$BIN" --dir "$SCRIPT_DIR" --install
sh "$SCRIPT_DIR/sbc_setup.sh" "$SCRIPT_DIR" ${1:-} || true
rm -f "$OC_PEER_OUT"
IP="$(ip -4 -o addr show scope global 2>/dev/null | awk 'NR==1{split($4,a,"/"); print a[1]}')"
echo "OpenCreator MIDI: http://${IP:-<printer>}:${OC_MIDI_PORT:-8795}/"
