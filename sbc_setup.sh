#!/bin/sh
# SBC (tunneled mode), called by install.sh and update.sh: asks for it, does there over SSH what install.sh did here,
# and links it, so that later changes are written there too. Nothing here can make the installation fail.
#   sbc_setup.sh PLUGIN_DIR [--update]    --update: no questions if an SBC is linked, or was refused before
DIR="$1"; BIN="$DIR/bin/oc-midi"; DATA="${OC_MIDI_DATA:-/usr/data/opencreator/oc-midi-data}"
NAME="opencreatorsbc.local"; PORT="${OC_MIDI_PORT:-8795}"
[ "${2:-}" = --update ] && { [ -s "$DATA/sbc.txt" ] || [ -e "$DATA/sbc.none" ]; } && exit 0
if ! ( : < /dev/tty ) 2>/dev/null; then
    echo "No terminal: SBC skipped. In tunneled mode, use the button on the plugin's page."
    exit 0
fi
# oc-plugin shows the output only at the end: questions go straight to the terminal
say() { printf '%s\n' "$*" > /dev/tty; }
ask() { printf '%s' "$1" > /dev/tty; ANSWER=""; read -r ANSWER < /dev/tty || ANSWER=""; [ -n "$ANSWER" ] || ANSWER="${2:-}"; }
later() { say "$1"; say "Later: oc-plugin update oc-midi, or the button on the plugin's page in tunneled mode."; echo "SBC: not linked."; exit 0; }

known() { sed -n "s/^$1=//p" "${OC_PEER_OUT:-/nonexistent}" 2>/dev/null || true; }    # answers given to oc-peer.sh
[ "$(known KLIPPER)" != no ] || { echo "No Klipper on the SBC: there is nothing to set there."; exit 0; }
say ""
say "===== SBC (tunneled mode) ====="
case "$(known PEER)" in
    no) ANSWER=n ;;
    yes) ANSWER=y ;;
    *) ask "Is there an SBC (Orange Pi, Raspberry, Radxa...) connected for tunneled mode? [Y/n]: " y ;;
esac
case "$ANSWER" in
    y|Y|yes|YES|Yes|s|S|si|SI|Si) ;;
    *) : > "$DATA/sbc.none"; say "SBC skipped."; echo "SBC: none."; exit 0 ;;
esac
rm -f "$DATA/sbc.none"
HOST="$(known HOST)"
if [ -z "$HOST" ]; then
say "Looking for $NAME..."
IP="$("$BIN" --resolve "$NAME" 2>/dev/null)"
[ -n "$IP" ] || IP="$(sed -n 's#^http://\([0-9.]*\).*#\1#p' "$DATA/sbc.txt" 2>/dev/null | head -n 1)"
if [ -n "$IP" ]; then ask "SBC IP address [$IP]: " "$IP"
else say "$NAME not found."; ask "SBC IP address: " ""; fi
HOST="$ANSWER"
fi
echo "$HOST" | grep -Eq '^[0-9]{1,3}(\.[0-9]{1,3}){3}$' || later "ERROR: an IP address is needed."
SSHP="$(known PORT)"; [ -n "$SSHP" ] || { ask "SSH port [22]: " 22; SSHP="$ANSWER"; }
case "$SSHP" in ''|*[!0-9]*) later "ERROR: SSH port not valid." ;; esac
USR="$(known USER)"; [ -n "$USR" ] || { ask "SSH user [pi]: " pi; USR="$ANSWER"; }
case "$USR" in ''|-*|*[!A-Za-z0-9._-]*) later "ERROR: SSH user not valid." ;; esac
command -v ssh >/dev/null 2>&1 || later "ERROR: ssh client missing."
ME="$(ip -4 route get "$HOST" 2>/dev/null | sed -n 's/.* src \([0-9.]*\).*/\1/p' | head -n 1)"
[ -n "$ME" ] || later "ERROR: no network route to $HOST."

say "Connecting to $USR@$HOST:$SSHP. The password goes to ssh only and is not stored."
if { echo 'CFG = r"""'; "$BIN" --port "$PORT" --sbc-cfg "$ME"; echo '"""'; cat "$DIR/sbc/install_sbc.py"; } |
   ssh -p "$SSHP" -l "$USR" "$HOST" "python3 -" > /dev/tty 2>&1; then
    MSG="$("$BIN" --port "$PORT" --link "$HOST")"
    say "$MSG"
    say "[OK] SBC ready."
    echo "SBC $HOST: macros installed, every change on the page is written there too."
else
    later "ERROR: the SBC part failed (SSH or the message above)."
fi
exit 0
