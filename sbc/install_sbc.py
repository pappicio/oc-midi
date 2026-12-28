# Runs on the SBC, sent over SSH by install.sh, after a line that sets CFG (the Klipper config).
# It goes to mode-monitor/oc-midi.cfg, in the folder that the Mode Monitor loads. With a Mode Monitor before 2.13.0:
# midi.cfg, included at the end of my-printer.cfg, included from printer.cfg.
import json, os, re, shutil, sys, urllib.request
CFG = CFG[1:]
D = os.environ.get("OC_CONFIG_DIR") or os.path.expanduser("~/printer_data/config")
API = "http://127.0.0.1:" + os.environ.get("OC_MOONRAKER_PORT", "7125")

def path(f): return os.path.realpath(os.path.join(D, f))
def read(f):
    try:
        with open(path(f), newline="") as h: return h.read()
    except FileNotFoundError: return None
def write(f, text):
    p = path(f); tmp = p + ".tmp-oc-midi"
    with open(tmp, "w", newline="") as h: h.write(text); h.flush(); os.fsync(h.fileno())
    if os.path.exists(p): shutil.copymode(p, tmp)
    os.replace(tmp, p)
def included(text, name):
    return re.search(r"(?m)^[ \t]*\[ *include[ \t]+(\./)?%s *\]" % re.escape(name), text) is not None
def include(f, name, head):
    old = read(f)
    if old is not None and included(old, name): print("%s: [include %s] already there" % (f, name)); return
    line = "[include %s]\n" % name
    if old is None: new = head + line
    else:
        m = re.search(r"(?m)^#\*#", old); pos = m.start() if m else len(old); top = old[:pos].rstrip()
        new = (top + "\n\n" if top else "") + line + ("\n" + old[pos:] if m else "")
        write(f + ".bak-oc-midi", old)
    write(f, new); print("%s: added [include %s]" % (f, name))

if read("printer.cfg") is None: sys.exit("ERROR: %s not found on the SBC" % path("printer.cfg"))
if not shutil.which("curl"): print("WARNING: curl is missing on the SBC, the macros need it: sudo apt install curl")
FOLDER = read("mode-monitor/mode-monitor.cfg") is not None
NAME = "mode-monitor/oc-midi.cfg" if FOLDER else "midi.cfg"
changed = read(NAME) != CFG
if changed: write(NAME, CFG)
print(NAME + ": " + ("written" if changed else "already up to date"))
if FOLDER:
    mine = read("my-printer.cfg")
    if mine is not None and included(mine, "midi.cfg"):
        write("my-printer.cfg.bak-oc-midi", mine)
        write("my-printer.cfg", re.sub(r"(?m)^[ \t]*\[ *include[ \t]+(\./)?midi\.cfg *\].*\n?", "", mine)); print("my-printer.cfg: [include midi.cfg] removed"); changed = True
    if read("midi.cfg") is not None: os.unlink(path("midi.cfg")); changed = True
else:
    include("my-printer.cfg", "midi.cfg", "# Your own Klipper settings: OpenCreator updates don't touch this file.\n\n")
    include("printer.cfg", "my-printer.cfg", "")
if changed:
    try:
        with urllib.request.urlopen(API + "/printer/objects/query?print_stats=state", timeout=5) as r:
            state = json.load(r)["result"]["status"].get("print_stats", {}).get("state")
    except Exception: state = None          # Klipper not connected to the printer (SoC mode): it reads the files at its next start
    if state in ("printing", "paused"): print("A print is running: restart Klipper on the SBC when it's done")
    else:
        try:
            urllib.request.urlopen(urllib.request.Request(API + "/printer/restart", b"{}", {"Content-Type": "application/json"}), timeout=20).read()
            print("Klipper restarted on the SBC")
        except Exception as e: print("Restart Klipper on the SBC to see the macros (%s)" % e)
