#!/bin/sh
# Deletes the Klipper config of the plugin (api-server/oc-midi.cfg, or the midi.cfg of before), also on the SBC if it has it. Songs and settings stay.
SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
"$SCRIPT_DIR/bin/oc-midi" --uninstall || exit 1
SCREEN_CMD=/usr/data/opencreator/bridge/cmd/oc-happyscreen      # its page on the touchscreen
[ ! -x "$SCREEN_CMD" ] || "$SCREEN_CMD" --own remove oc-midi || true
echo "oc-midi removed. MIDI files stay in config/midi, settings in /usr/data/opencreator/oc-midi-data."
