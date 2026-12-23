"""python3 test/run_tests.py KALICO_DIR <binary...>    (needs jinja2)
A fake Moonraker runs OpenCreator's real creator5_midi parser and real Jinja templates over midi.cfg."""
import configparser, importlib.util, json, os, re, shutil, struct, subprocess, sys, threading, time, urllib.error, urllib.parse, urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import jinja2
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__))); W = R + "/test/work"; C = W + "/config"; K = sys.argv[1]; BIN = sys.argv[2:]
shutil.rmtree(W, 1); os.makedirs(C)
sp = importlib.util.spec_from_file_location("m", K + "/klippy/extras/creator5_midi.py"); M = importlib.util.module_from_spec(sp); sp.loader.exec_module(M)
ENV = dict(os.environ, OC_MIDI_DATA=W + "/data", OC_MIDI_CONFIG=C, OC_MIDI_TUNNEL_MARK=W + "/tunneled.sh", OC_MOONRAKER_URL="http://127.0.0.1:17299", OC_MIDI_URL_FILE=W + "/url", OC_MIDI_PWM_DUMP=W + "/pwm.raw", OC_MIDI_PWM_WAIT="1", PATH=W + "/bin:" + os.environ["PATH"])
os.makedirs(W + "/bin"); open(W + "/bin/cmd_pwm", "w").write("#!/bin/sh\necho \"$@\" >> %s/cmd.log\n[ $1 != config ]\n" % W); os.chmod(W + "/bin/cmd_pwm", 0o755)
rd = lambda f: open(C + "/" + f).read()
def wr(f, s): open(C + "/" + f, "w").write(s)

def load(f="printer.cfg", out=None, order=None):          # as Klipper: includes in place, later options win
    top = out is None; out = {} if top else out; sec = None; opt = None
    for l in rd(f).split("\n"):
        if l.startswith("#*#"): break
        l = l.split("#")[0].rstrip(); m = re.match(r"\[(.+)\]$", l)
        if m:
            sec = m[1]; opt = None
            if sec.startswith("include "):
                assert os.path.exists(C + "/" + sec[8:]), "Include file does not exist: " + sec[8:]
                load(sec[8:], out); sec = None
            else: out.setdefault(sec, {})
        elif l[:1] in " \t" and opt and l.strip(): out[sec][opt] += "\n" + l
        elif l.strip(): opt, v = re.split(r"[:=]", l, maxsplit=1); opt = opt.strip(); out[sec][opt] = v.strip()
    return out
class Err(Exception): pass
class Printer:
    def __init__(s): s.state = "standby"; s.log = []; s.playing = None; s.start()
    def start(s):
        s.cfg = load(); s.vars = {n[12:].upper(): {k[9:]: eval(v) for k, v in o.items() if k.startswith("variable_")} for n, o in s.cfg.items() if n.startswith("gcode_macro ")}; s.timers = {}
        for n, o in s.cfg.items():
            if n.startswith("delayed_gcode "): s.timers[n[14:]] = 1
    def run(s, script):
        for l in script.split("\n"):
            l = l.strip()
            if not l: continue
            s.log.append(l); c = l.split()[0]; a = dict(re.findall(r'(\w+)=("[^"]*"|\S+)', l)); a = {k: v.strip('"') for k, v in a.items()}
            if c == "C5_MIDI":
                if s.playing: raise Err("Already playing %s; C5_MIDI_STOP first" % s.playing)
                if s.state in ("printing", "paused"): raise Err("Not while printing")
                p = s.cfg["creator5_midi"]["folder"] + "/" + a["FILE"]
                if not os.path.isfile(p): raise Err("No " + a["FILE"])
                assert .1 <= float(a["SPEED"]) <= 10 and 1 <= int(a["LEVEL"]) <= 100; ch = int(a["CHANNEL"])
                M.song_events(open(p, "rb").read(), ch - 1 if ch else None, float(a["SPEED"])); s.playing = a["FILE"]
            elif c == "C5_MIDI_STOP": s.playing = None
            elif c in ("C5_MIDI_LIST", "M400"): pass
            elif c == "UPDATE_DELAYED_GCODE": s.timers[a["ID"]] = 1
            elif c == "SET_GCODE_VARIABLE": s.vars[a["MACRO"]][a["VARIABLE"]] = eval(a["VALUE"])
            elif "gcode_macro " + c in s.cfg: s.run(s.render(s.cfg["gcode_macro " + c]["gcode"]))
            else: raise Err("Unknown command " + c)
    def render(s, t):
        class D(dict): __getattr__ = dict.__getitem__
        pr = D(print_stats=D(state=s.state), **{"gcode_macro " + k: D(v) for k, v in s.vars.items()})
        return jinja2.Environment("{%", "%}", "{", "}").from_string(t).render(printer=pr)
    def fire(s):
        for n in [n for n, on in s.timers.items() if on]:
            s.timers[n] = 0
            try: s.run(s.render(s.cfg["delayed_gcode " + n]["gcode"]))
            except Err as e: s.log.append("ERR " + str(e))
class H(BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def out(self, o, c=200):
        b = json.dumps(o).encode(); self.send_response(c); self.send_header("Content-Length", str(len(b))); self.end_headers(); self.wfile.write(b)
    def do_GET(self):
        if self.path == "/printer/gcode/help": return self.out({"result": {"PLAY_MIDI": "x", "G28": "y"}})
        if self.path == "/printer/objects/list": return self.out({"result": {"objects": ["toolhead"] + list(P.cfg)}})
        v = P.vars.get("_OC_MIDI")
        st = {"print_stats": {"state": P.state}, "creator5_midi": {"playing": P.playing}}
        if v: st["gcode_macro _OC_MIDI"] = {"rev": v["rev"]}
        self.out({"result": {"status": st}})
    def do_POST(self):
        b = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if self.path == "/printer/restart": P.start(); return self.out({"result": "ok"})
        try: P.run(b["script"]); self.out({"result": "ok"})
        except Err as e: self.out({"error": {"code": 400, "message": str(e)}}, 400)

STOCK = "[creator5_midi]\nlevel: 100\n\n[gcode_macro PLAY_MIDI]\ngcode:\n    C5_MIDI_LIST\n\n[gcode_macro END_PRINT]\ngcode:\n    C5_MIDI_LIST\n"
SAVE = "#*# <---------------------- SAVE_CONFIG ---------------------->\n#*# DO NOT EDIT\n#*#\n#*# [probe]\n#*# z_offset = 1\n"
inst = lambda *a: subprocess.run(BIN + ["--dir", R] + list(a), env=ENV, capture_output=True, text=True)
# 1. nothing there: my-printer.cfg is created and included before SAVE_CONFIG
wr("printer.misc.cfg", STOCK); wr("printer.cfg", "[include printer.misc.cfg]\n\n" + SAVE); os.chmod(C + "/printer.cfg", 0o600)
r = inst("--install"); assert r.returncode == 0, r.stdout
assert rd("printer.cfg") == "[include printer.misc.cfg]\n\n[include my-printer.cfg]\n\n" + SAVE and rd("printer.cfg.bak-oc-midi").endswith(SAVE) and os.stat(C + "/printer.cfg").st_mode & 0o777 == 0o600
assert rd("my-printer.cfg").endswith("\n[include midi.cfg]\n"); a = rd("printer.cfg"), rd("my-printer.cfg"), rd("midi.cfg")
assert inst("--install").returncode == 0 and a == (rd("printer.cfg"), rd("my-printer.cfg"), rd("midi.cfg"))         # again: no change
c = load(); assert c["creator5_midi"] == {"level": "80", "folder": C + "/midi"}, c["creator5_midi"]
assert inst("--uninstall").returncode == 0 and not os.path.exists(C + "/midi.cfg") and "midi.cfg" not in rd("my-printer.cfg") and load()["creator5_midi"] == {"level": "100"} and len(os.listdir(C + "/midi")) == 12
# 2. the user already has my-printer.cfg, without a final newline, included in its own way
wr("printer.cfg", "[include printer.misc.cfg]\n[include ./my-printer.cfg]  # mine\n[printer]\nkinematics: corexy\n"); wr("my-printer.cfg", "[gcode_macro MINE]\ngcode:\n    G28\n#[include midi.cfg]"); p0 = rd("printer.cfg")
assert inst("--install").returncode == 0 and rd("printer.cfg") == p0 and rd("my-printer.cfg") == "[gcode_macro MINE]\ngcode:\n    G28\n#[include midi.cfg]\n\n[include midi.cfg]\n"
print("ok install/uninstall")
P = Printer(); srv = ThreadingHTTPServer(("127.0.0.1", 17299), H); threading.Thread(target=srv.serve_forever, daemon=True).start()
d = subprocess.Popen(BIN + ["--dir", R, "--port", "18795"], env=ENV); time.sleep(1.2)
def A(p, body=None, h=True):
    q = urllib.request.Request("http://127.0.0.1:18795/" + p, body if body is None or isinstance(body, bytes) else body.encode(), {"X-OC-Midi": "1"} if h else {})
    try: r = urllib.request.urlopen(q, timeout=20)
    except urllib.error.HTTPError as e: return e.code, json.loads(e.read())
    t = r.read(); return r.status, json.loads(t) if "json" in r.headers["Content-Type"] else t
try:
    s = A("api/songs")[1]; assert len(s["songs"]) == 12 and not s["badnames"]
    for x in s["songs"]:
        ev, ms = M.song_events(open(C + "/midi/" + x["file"], "rb").read()); assert not x["error"] and x["notes"] == sum(e[1] == 1 for e in ev) and abs(x["sec"] * 1000 - ms) < 60, (x, ms)
    st = A("api/state")[1]; assert st["module"] and st["loaded"] and not st["playing"] and not st["error"], st
    assert A("api/play?file=jingle_bells.mid", "")[0] == 200 and P.playing == "jingle_bells.mid" and P.log[-1] == 'C5_MIDI FILE="jingle_bells.mid" SPEED=1 LEVEL=80 TRANSPOSE=12 CHANNEL=0'
    assert A("api/play?file=avvio.mid", "")[0] == 200 and P.playing == "avvio.mid" and A("api/state")[1]["playing"] == "avvio.mid"
    assert A("api/stop", "")[0] == 200 and P.playing is None; print("ok play/stop")
    # macros
    S = lambda f, **k: A("api/song?file=" + f, urllib.parse.urlencode(k))
    assert S("jingle_bells.mid", macro="midi_jingle", speed="1.25", level=80, transpose=0, channel=1, event="complete")[0] == 200
    for bad, code in (("END_PRINT", 409), ("MIDI_STOP", 409), ("PLAY_MIDI", 409), ("G28", 400), ("G2A", 400), ("A B", 400), ("_X", 400), ("AB\n[x]", 400), ("MI2DI", 400)): assert S("avvio.mid", macro=bad)[0] == code, bad
    assert S("avvio.mid", macro="MIDI_JINGLE")[0] == 409 and S("avvio.mid", macro="MIDI_AVVIO2", event="start")[0] == 200 and S("errore.mid", event="error")[0] == 200 and S("stampa_annullata.mid", event="cancelled")[0] == 200
    assert S("stampa_finita.mid", event="complete")[0] == 200 and [x["event"] for x in A("api/songs")[1]["songs"] if x["file"] == "jingle_bells.mid"] == ["none"]
    assert not A("api/state")[1]["loaded"] and A("api/restart", "")[0] == 200 and A("api/state")[1]["loaded"]
    P.run("MIDI_JINGLE"); assert P.log[-1] == 'C5_MIDI FILE="jingle_bells.mid" SPEED=1.25 LEVEL=80 TRANSPOSE=0 CHANNEL=1' and P.playing; P.playing = None; print("ok macros")
    # events
    P.fire(); assert P.playing == "avvio.mid", P.log[-5:]; P.playing = None
    for state, want in (("printing", None), ("complete", "stampa_finita.mid"), ("complete", None), ("standby", None), ("printing", None), ("paused", None), ("cancelled", "stampa_annullata.mid"), ("printing", None), ("error", "errore.mid"), ("standby", None), ("cancelled", None)):
        P.state = state; P.fire(); assert P.playing == want, (state, want, P.playing, P.log[-4:]); P.playing = None
    P.state = "printing"; P.fire(); os.rename(C + "/midi/stampa_finita.mid", C + "/x"); P.state = "complete"; P.fire(); assert P.log[-1].startswith("ERR No"); assert P.timers["_OC_MIDI_WATCH"]; os.rename(C + "/x", C + "/midi/stampa_finita.mid"); print("ok events")
    P.state = "printing"; assert A("api/play?file=avvio.mid", "")[0] == 502 and A("api/restart", "")[0] == 409; P.state = "standby"
    # files
    raw = open(C + "/midi/jingle_bells.mid", "rb").read(); assert A("api/export?file=jingle_bells.mid")[1] == raw
    c, r = A("api/import?name=" + urllib.parse.quote('Però "Che" bello; {x}.MIDI'), raw); assert c == 200 and re.fullmatch(r"[a-z0-9_]+\.mid", r["file"]), r; f = r["file"]
    assert A("api/import?name=jingle_bells.mid", raw)[1]["file"] == "jingle_bells_2.mid"
    for bad in (b"", b"RIFF", raw[:200], raw[:12] + b"\xe7\x28" + raw[14:], raw[:8] + b"\x00\x02" + raw[10:], b"MThd" + struct.pack(">IHHH", 6, 1, 9, 480), b"MThd\xff\xff\xff\xff" + raw[8:]): assert A("api/import?name=a.mid", bad)[0] == 400
    import random; random.seed(1)
    for i in range(300):
        b = bytearray(raw); [b.__setitem__(random.randrange(14, len(b)), random.randrange(256)) for _ in range(6)]; A("api/import?name=fuzz.mid", bytes(b[:random.randrange(20, len(b))]))
        if i % 20 == 0: [os.remove(C + "/midi/" + x) for x in os.listdir(C + "/midi") if x.startswith("fuzz")]
    [os.remove(C + "/midi/" + x) for x in os.listdir(C + "/midi") if x.startswith("fuzz")]
    S("jingle_bells.mid", macro="MIDI_JINGLE"); assert A("api/rename?file=jingle_bells.mid&to=Mia%20Canzone", "")[0] == 200 and '[gcode_macro MIDI_JINGLE]\ndescription: MIDI: mia_canzone.mid' in rd("midi.cfg")
    shutil.copy(C + "/midi/avvio.mid", C + "/midi/a b'c.mid"); assert A("api/songs")[1]["badnames"] == ["a b'c.mid"] and A("api/rename?file=" + urllib.parse.quote("a b'c.mid"), "")[0] == 200 and os.path.exists(C + "/midi/a_b_c.mid")
    for bad in ("../printer.cfg", "../midi.cfg", "x/../../printer.cfg", "none.mid"): assert A("api/delete?file=" + urllib.parse.quote(bad, safe=""), "")[0] == 404 and A("api/file?file=" + urllib.parse.quote(bad, safe=""))[0] == 404 and A("api/rename?to=q&file=" + urllib.parse.quote(bad, safe=""), "")[0] in (400, 404)
    assert A("api/delete?file=mia_canzone.mid", "")[0] == 200 and "MIDI_JINGLE" not in rd("midi.cfg") and A("api/play?file=avvio.mid", "", False)[0] == 403; load(); print("ok files")
    # tunneled: the daemon plays, the SBC gets the macros
    SB = {"printer.cfg": "[include printer.misc.cfg]\n[include my-printer.cfg]\n\n" + SAVE, "my-printer.cfg": "[gcode_macro SBC]\ngcode:\n    G28"}; Q = dict(state="standby", rev=None, restarts=0, log=[])
    class S2(H):
        def do_GET(self):
            if self.path.startswith("/server/files/config/"):
                f = SB.get(self.path[21:]); b = (f or "{}").encode(); self.send_response(200 if f is not None else 404); self.send_header("Content-Length", str(len(b))); self.end_headers(); return self.wfile.write(b)
            if self.path == "/printer/gcode/help": return self.out({"result": {"SBCMD": "x"}})
            if self.path == "/printer/objects/list": return self.out({"result": {"objects": []}})
            self.out({"result": {"status": dict({"print_stats": {"state": Q["state"]}}, **({"gcode_macro _OC_MIDI": {"rev": Q["rev"]}} if Q["rev"] else {}))}})
        def do_DELETE(self): del SB[self.path[21:]]; self.out({})
        def do_POST(self):
            b = self.rfile.read(int(self.headers["Content-Length"])).decode()
            if self.path == "/printer/restart": Q["restarts"] += 1; m = re.search(r"variable_rev: (\d+)", SB.get("midi.cfg", "")); Q["rev"] = m and int(m[1]); return self.out({})
            bd = re.search("boundary=(.+)", self.headers["Content-Type"])[1]; parts = b.split("--" + bd); assert parts[-1] == "--\r\n" and parts[1].endswith("\r\n\r\nconfig\r\n")
            hd, tx = parts[2].split("\r\n\r\n", 1); n = re.search('filename="(.+?)"', hd)[1]; SB[n] = tx[:-2]; Q["log"].append(n); self.out({}, 201)
    s2 = ThreadingHTTPServer(("127.0.0.1", 17298), S2); threading.Thread(target=s2.serve_forever, daemon=True).start()
    open(W + "/tunneled.sh", "w").close(); os.chmod(W + "/tunneled.sh", 0o755); assert "SBC address unknown" in A("api/state")[1]["error"] and A("api/play?file=avvio.mid", "")[0] == 502
    open(W + "/url", "w").write("http://127.0.0.1:17298\n"); t = A("api/state")[1]; assert t["mode"] == "tunneled" and not t["installed"] and not t["error"], t
    def wave(f, **k):
        S(f, **k); a = A("api/play?file=" + f, ""); assert a[0] == 200, a; time.sleep(1.2); assert A("api/state")[1]["playing"] == f; w = open(W + "/pwm.raw", "rb").read(); assert A("api/stop", "")[0] == 200 and A("api/state")[1]["playing"] == ""; return [x[0] - 500 for x in struct.iter_unpack("<h", w)]
    n0 = len(P.log); w = wave("errore.mid", level=100, speed=1, transpose=12); assert len(P.log) == n0
    ev, ms = M.song_events(open(C + "/midi/errore.mid", "rb").read()); assert abs(len(w) - ms * 16) <= 32, (len(w), ms * 16)
    for a in [e for e in ev if e[1] == 1]:                                     # each note has its pitch
        x = w[a[0] * 16 + 320:a[0] * 16 + 320 + 2400]; z = [i for i in range(1, len(x)) if x[i - 1] < 0 <= x[i]]; f = (len(z) - 1) * 16000 / (z[-1] - z[0]); want = 440 * 2 ** ((a[3] + 12 - 69) / 12); assert abs(f - want) < want * .004, (f, want)
    assert 250 < max(w) <= 480 and max(wave("errore.mid", level=50)) < max(w) * .55
    cl = open(W + "/cmd.log").read().split("\n"); assert cl[:5] == ["config pc12 freq=50000000 max_level=300 active_level=1 accuracy_priority=freq", "set_level pc12 100", "set_prescale pc12 6", "set_wc pc12 1 0", "enable_channels pc12"] and sum("config" in x for x in cl) == 1 and cl[-3:] == ["set_wc pc12 1 0", "disable_channels pc12", ""], cl
    A("api/play?file=errore.mid", ""); A("api/play?file=avvio.mid", ""); assert A("api/state")[1]["playing"] == "avvio.mid"; Q["state"] = "printing"; time.sleep(3.2); assert A("api/state")[1]["playing"] == "" and "Not while" in A("api/play?file=avvio.mid", "")[1]["error"] and A("api/restart", "")[0] == 409; Q["state"] = "standby"; print("ok tunneled play")
    m0, p0 = SB["my-printer.cfg"], SB["printer.cfg"]; assert A("api/sbc", "")[0] == 200 and SB["my-printer.cfg"] == m0 + "\n\n[include midi.cfg]\n" and SB["my-printer.cfg.bak-oc-midi"] == m0 and SB["printer.cfg"] == p0 and Q["log"][0] == "midi.cfg"
    assert "creator5_midi" not in SB["midi.cfg"] and '[gcode_macro MIDI_AVVIO2]\ndescription: MIDI: avvio.mid\ngcode:\n    RUN_SHELL_COMMAND CMD=oc_midi PARAMS="http://127.0.0.1:18795/api/play?file=avvio.mid"' in SB["midi.cfg"] and "_OC_MIDI_WATCH" in SB["midi.cfg"]
    t = A("api/state")[1]; assert t["installed"] and not t["loaded"]; assert A("api/restart", "")[0] == 200 and A("api/state")[1]["loaded"]; n = len(Q["log"]); assert A("api/sbc", "")[0] == 200 and len(Q["log"]) == n
    def synced(t=8, want=True):
        e = time.time() + t
        while time.time() < e:
            x = A("api/state")[1]
            if x["synced"] == want and (want or x.get("sbcerr")): return x
            time.sleep(.2)
        raise SystemExit("sync: %s" % x)
    assert S("errore.mid", macro="SBCMD")[0] == 409 and S("errore.mid", macro="MIDI_ERR")[0] == 200 and synced()["sbc"] == "http://127.0.0.1:17298" and "MIDI_ERR" in SB["midi.cfg"] and "MIDI_ERR" in rd("midi.cfg") and "RUN_SHELL" not in rd("midi.cfg")
    if shutil.which("curl"):                                                  # the macro's own command
        c = re.search(r"command: (.+)", SB["midi.cfg"])[1].split() + ["http://127.0.0.1:18795/api/play?file=avvio.mid"]; assert '"ok":true' in subprocess.run(c, capture_output=True, text=True).stdout and A("api/state")[1]["playing"] == "avvio.mid"; assert '"ok":true' in subprocess.run(c[:-1] + ["http://127.0.0.1:18795/api/stop"], capture_output=True, text=True).stdout
    os.remove(W + "/tunneled.sh"); assert A("api/state")[1]["mode"] == "soc" and A("api/play?file=avvio.mid", "")[0] == 200 and P.playing == "avvio.mid"; P.playing = None; print("ok sbc macros")
    # a change in SoC mode goes to the SBC too, many changes only once; SBC off: tried again
    n = Q["log"].count("midi.cfg"); [S(f, level=v) for v in (30, 40, 50) for f in ("errore.mid", "avvio.mid")]; assert S("errore.mid", macro="MIDI_SOC")[0] == 200 and A("api/state")[1]["synced"] is False; synced(); assert "MIDI_SOC" in SB["midi.cfg"] and "MIDI_ERR" not in SB["midi.cfg"] and Q["log"].count("midi.cfg") == n + 1
    s2.shutdown(); s2.server_close(); t0 = time.time(); assert S("errore.mid", macro="MIDI_OFF")[0] == 200 and time.time() - t0 < .5; assert "not reachable" in synced(want=False)["sbcerr"]
    s2 = ThreadingHTTPServer(("127.0.0.1", 17298), S2); threading.Thread(target=s2.serve_forever, daemon=True).start(); d.terminate(); d.wait(5); d = subprocess.Popen(BIN + ["--dir", R, "--port", "18795"], env=ENV); time.sleep(1); synced(); assert "MIDI_OFF" in SB["midi.cfg"] and "sbcerr" not in A("api/state")[1]; print("ok sync both ways")
    d.terminate(); assert d.wait(5) == 0; d = subprocess.Popen(BIN + ["--dir", R, "--port", "18795"], env=ENV); time.sleep(1); n = [x["file"] for x in A("api/songs")[1]["songs"]]; assert "jingle_bells.mid" not in n and [x["macro"] for x in A("api/songs")[1]["songs"] if x["file"] == "avvio.mid"] == ["MIDI_AVVIO2"]
    assert inst("--uninstall").returncode == 0; load(); assert "midi.cfg" not in SB and SB["my-printer.cfg"] == m0 + "\n\n" and SB["printer.cfg"] == p0; assert rd("my-printer.cfg").startswith("[gcode_macro MINE]") and "\n[include midi.cfg]" not in rd("my-printer.cfg"); print("ok restart/uninstall\nALL TESTS PASSED")
finally: d.kill()
