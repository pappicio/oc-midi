"""The page of the touchscreen: ticked songs, play, stop, in both modes.   python3 test/test_happyscreen.py BINARY"""
import json, os, subprocess, sys, tempfile, threading, time, urllib.error, urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
bad, PAGE = [], "oc-midi"
printer = {"state": "standby", "playing": "", "gcode": []}
screen = {"agent": None, "ask": [], "answers": [], "links": 0}


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "   %s" % (detail,)))
    if not ok: bad.append(name)


def wait(test, seconds=9):
    end = time.time() + seconds
    while time.time() < end and not test(): time.sleep(0.05)
    return test()


class Moon(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def out(self, body, code=200):
        body = json.dumps(body).encode()
        self.send_response(code); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
    def frame(self):
        head = self.rfile.read(2); size = head[1] & 0x7F
        size = int.from_bytes(self.rfile.read(2), "big") if size == 126 else size
        mask = self.rfile.read(4); data = bytes(b ^ mask[k & 3] for k, b in enumerate(self.rfile.read(size)))
        return json.loads(data) if head[0] & 15 == 1 else self.frame()
    def tell(self, message):
        raw = json.dumps(message).encode()
        self.wfile.write(b"\x81" + (bytes([len(raw)]) if len(raw) < 126 else b"\x7e" + len(raw).to_bytes(2, "big")) + raw); self.wfile.flush()
    def do_GET(self):
        if self.path == "/websocket":
            self.send_response(101); self.end_headers(); self.close_connection = True
            screen["agent"] = self.frame()["params"]; screen["links"] += 1; me = screen["links"]
            self.tell({"jsonrpc": "2.0", "result": {"connection_id": 1}, "id": 1})
            while screen["links"] == me:
                if screen["ask"]:
                    self.tell(dict(screen["ask"].pop(0), jsonrpc="2.0", id=77)); screen["answers"].append(self.frame())
                time.sleep(0.02)
            return
        self.out({"result": {"objects": [], "status": {"print_stats": {"state": printer["state"]}, "creator5_midi": {"playing": printer["playing"]}}}})
    def do_POST(self):
        script = json.loads(self.rfile.read(int(self.headers["Content-Length"])))["script"]; printer["gcode"].append(script)
        if script == "C5_MIDI_STOP": printer["playing"] = ""
        elif printer["state"] == "printing": return self.out({"error": {"message": "Not while printing"}}, 400)
        elif script.startswith("C5_MIDI "): printer["playing"] = script.split('FILE="')[1].split('"')[0]
        self.out({"result": "ok"})


server = ThreadingHTTPServer(("127.0.0.1", 0), Moon); threading.Thread(target=server.serve_forever, daemon=True).start()
F, data = "http://127.0.0.1:%d" % server.server_port, tempfile.mkdtemp()
oc, mark = data + "/opencreator", data + "/tunneled.sh"
for d in ("/bridge/cmd",): os.makedirs(oc + d)
for d in ("config", "data", "bin"): os.makedirs(data + "/" + d)
def script(path, text):
    with open(path, "w") as f: f.write("#!/bin/sh\n" + text)
    os.chmod(path, 0o755)
script(oc + "/bridge/cmd/oc-happyscreen", 'echo "$*" >> %s/pages\necho page $2\n' % data)
script(data + "/bin/cmd_pwm", "[ $1 != config ]\n")
script(mark, ""); os.chmod(mark, 0o644)
with open(data + "/url", "w") as f: f.write(F + "\n")
service = subprocess.Popen([sys.argv[1], "--dir", ROOT, "--port", "18895"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=dict(
    os.environ, OC_DIR=oc, OC_MIDI_DATA=data + "/data", OC_MIDI_CONFIG=data + "/config", OC_MIDI_TUNNEL_MARK=mark, OC_MOONRAKER_URL=F,
    OC_MIDI_URL_FILE=data + "/url", OC_MIDI_PWM_DUMP=data + "/pwm", OC_MIDI_PWM_WAIT="1", PATH=data + "/bin:" + os.environ["PATH"]))


def pages():
    try:
        with open(data + "/pages") as f: return f.read().split("\n")[:-1]
    except OSError: return []


def call(path, body=None):
    r = urllib.request.Request("http://127.0.0.1:18895/api/" + path, None if body is None else body if isinstance(body, bytes) else json.dumps(body).encode(), {"X-OC-Midi": "1"})
    try:
        with urllib.request.urlopen(r, timeout=20) as x: return x.status, json.load(x)
    except urllib.error.HTTPError as e: return e.code, json.load(e)
    except OSError: return 0, {}


def touch(method, **params):
    count = len(screen["answers"]); screen["ask"].append({"method": method, "params": params})
    wait(lambda: len(screen["answers"]) > count); return screen["answers"][-1]


def state(): return touch("state")["result"]
def line(text, seconds=9): return wait(lambda: text in state()["line"]["text"], seconds)


try:
    check("starts", wait(lambda: call("screen")[0] == 200, 20))
    songs = [s["file"] for s in call("songs")[1]["songs"]]
    got = call("screen")[1]
    check("off until it is wanted", not got["on"] and got["items"] == [] and not pages() and screen["agent"] is None, got)
    check("what can be ticked", [p["id"] for p in got["parts"]] == ["stop"] + songs and "_" not in got["parts"][1]["text"], got)
    got = call("screen", {"on": True})[1]
    check("switched on: every song and the stop", got["items"] == (["stop"] + songs)[:40] and wait(lambda: pages() == ["--own install " + PAGE]), (got, pages()))
    check("signed up to Moonraker", wait(lambda: screen["agent"]) and screen["agent"]["client_name"] == "oc_midi")
    one, two = songs[0], songs[1]
    call("screen", {"items": ["stop", one, two]})
    b = touch("buttons")["result"]
    check("only the ticked ones", [i["id"] for i in b["items"]] == ["stop", one, two] and b["hidden"] == ["stop"] and b["line"]["text"] == "Tap a song", b)
    touch("tap", id=one)
    check("play", line("Playing: ") and printer["playing"] == one and wait(lambda: state()["hidden"] == []), (state(), printer))
    touch("tap", id="stop")
    check("stop", wait(lambda: printer["playing"] == "") and line("Tap a song") and state()["hidden"] == ["stop"], (state(), printer))
    check("not ticked, not played", "error" in touch("tap", id=songs[2]) and printer["playing"] == "")
    printer["state"] = "printing"
    touch("tap", id=one)
    check("never during a print, and it says why", line("Not while printing") and printer["playing"] == "", state())
    printer["state"] = "standby"
    rev = state()["rev"]
    check("a renamed song stays ticked", call("rename?file=%s&to=new_name" % one, b"")[0] == 200 and state()["rev"] != rev
          and [i["text"] for i in touch("buttons")["result"]["items"]].count("New name") == 1, touch("buttons"))
    call("delete?file=" + two, b"")
    check("a deleted one goes away", [i["id"] for i in touch("buttons")["result"]["items"]] == ["stop", "new_name.mid"], touch("buttons"))
    check("wrong choices", [call("screen", x)[0] for x in ({}, {"items": ["zz.mid"]}, {"items": ["stop", "stop"]}, {"on": 1})] == [400] * 4)
    os.chmod(mark, 0o755); printer["gcode"].clear()         # tunneled: the daemon plays by itself
    wait(lambda: "playing" in call("state")[1] and call("state")[1]["mode"] == "tunneled")
    touch("tap", id="new_name.mid")
    check("tunneled: the printer's board plays", line("Playing: New name") and not printer["gcode"] and wait(lambda: state()["hidden"] == []), state())
    touch("tap", id="stop")
    check("tunneled: stop", line("Tap a song") and call("state")[1]["playing"] == "", state())
    call("screen", {"on": False}); links = screen["links"]
    check("switched off: page away, choice kept", wait(lambda: pages()[-1] == "--own remove " + PAGE) and "new_name.mid" in call("screen")[1]["items"], pages())
    screen["links"] += 1; time.sleep(3)
    check("and no agent any more", screen["links"] == links + 1)
    service.terminate()
    check("ends at once when it is stopped", wait(lambda: service.poll() is not None, 3))
finally:
    service.kill(); log = service.communicate()[0]
check("no errors in the log", "Sanitizer" not in log and "runtime error" not in log and "ERROR" not in log, log[-1500:])
print("ALL OK" if not bad else "FAILED: " + ", ".join(bad)); sys.exit(bool(bad))
