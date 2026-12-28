#!/bin/sh
# Takes [include midi.cfg] out of my-printer.cfg and deletes midi.cfg, also on the SBC if it has them. Songs and settings stay.
SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
"$SCRIPT_DIR/bin/oc-midi" --uninstall || exit 1
SCREEN_CMD=/usr/data/opencreator/bridge/cmd/oc-happyscreen      # its page on the touchscreen
[ ! -x "$SCREEN_CMD" ] || "$SCREEN_CMD" --own remove oc-midi || true
echo "oc-midi removed. MIDI files stay in config/midi, settings in /usr/data/opencreator/oc-midi-data."
