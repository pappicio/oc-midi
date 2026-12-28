"""python3 test/test_folder.py <binary...>    midi.cfg moves to the folders of the API Server and the Mode Monitor"""
import os, re, subprocess, sys, tempfile, threading, urllib.parse
from http.server import BaseHTTPRequestHandler, HTTPServer
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__))); BIN = sys.argv[1:]; W = tempfile.mkdtemp(); C, S = W + "/c", W + "/s"; os.makedirs(C); os.makedirs(S)
def rd(d, f):
    try: return open(d + "/" + f).read()
    except FileNotFoundError: return None
def wr(d, f, t): os.makedirs(os.path.dirname(d + "/" + f), exist_ok=True); open(d + "/" + f, "w").write(t)
class M(BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def out(self, code, b=b"{}"): self.send_response(code); self.send_header("Content-Length", str(len(b))); self.end_headers(); self.wfile.write(b)
    def f(self): return urllib.parse.unquote(self.path[len("/server/files/config/"):])
    def do_GET(self):
        t = rd(S, self.f()) if self.path.startswith("/server/files/config/") else "{}"; self.out(404) if t is None else self.out(200, t.encode())
    def do_DELETE(self): 
        if rd(S, self.f()) is None: return self.out(404)
        os.unlink(S + "/" + self.f()); self.out(200)
    def do_POST(self):
        b = self.rfile.read(int(self.headers["Content-Length"])); v = {}
        for p in b.split(b"--" + self.headers["Content-Type"].split("boundary=")[1].encode())[1:-1]:
            h, t = p.split(b"\r\n\r\n", 1); v[re.search(rb'name="([^"]+)"', h)[1].decode()] = t[:-2].decode(); n = re.search(rb'filename="([^"]+)"', h); v["n"] = n[1].decode() if n else ""
        wr(S, os.path.join(v.get("path", ""), v["n"]), v["file"]); self.out(201)
srv = HTTPServer(("127.0.0.1", 0), M); threading.Thread(target=srv.serve_forever, daemon=True).start()
ENV = dict(os.environ, OC_MIDI_DATA=W + "/data", OC_MIDI_CONFIG=C, OC_MIDI_TEST_IP="10.0.0.9", OC_MIDI_SBC_PORT=str(srv.server_port), OC_MIDI_TUNNEL_MARK=W + "/no")
def run(*a): r = subprocess.run(BIN + ["--dir", R] + list(a), env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True); assert r.returncode == 0, r.stdout; return r.stdout
MINE = "[gcode_macro A]\ngcode: G28\n"; P = "[include plugins/*.cfg]\n[include my-printer.cfg]\n"
for d in (C, S): wr(d, "printer.cfg", P); wr(d, "my-printer.cfg", MINE)
run("--install"); run("--link", "127.0.0.1")
assert all(rd(d, "midi.cfg") and "[include midi.cfg]" in rd(d, "my-printer.cfg") for d in (C, S)); print("ok old API Server and Mode Monitor: as before")
body = lambda t: t.split("\n\n", 1)[1]; old = [body(rd(d, "midi.cfg")) for d in (C, S)]
wr(C, "api-server/api-server.cfg", "# x\n"); wr(S, "mode-monitor/mode-monitor.cfg", "# x\n"); run("--install"); run("--link", "127.0.0.1")
new = [body(rd(C, "api-server/oc-midi.cfg")), body(rd(S, "mode-monitor/oc-midi.cfg"))]
assert new == old and all(rd(d, "midi.cfg") is None and rd(d, "my-printer.cfg").strip() == MINE.strip() and rd(d, "printer.cfg") == P for d in (C, S)); print("ok moved on both, same macros, my-printer.cfg clean")
t = os.stat(C + "/api-server/oc-midi.cfg").st_mtime_ns, os.stat(S + "/mode-monitor/oc-midi.cfg").st_mtime_ns; run("--install"); run("--link", "127.0.0.1")
assert t == (os.stat(C + "/api-server/oc-midi.cfg").st_mtime_ns, os.stat(S + "/mode-monitor/oc-midi.cfg").st_mtime_ns); print("ok again: nothing written")
# the SSH way: the same on the SBC
cfg = run("--sbc-cfg", "10.0.0.9"); wr(S, "midi.cfg", "old"); wr(S, "my-printer.cfg", MINE + "\n[include midi.cfg]\n"); os.unlink(S + "/mode-monitor/oc-midi.cfg")
subprocess.run([sys.executable, "-c", "CFG = %r\n" % ("\n" + cfg) + open(R + "/sbc/install_sbc.py").read()], env=dict(os.environ, OC_CONFIG_DIR=S, OC_MOONRAKER_PORT="9"), stdout=subprocess.DEVNULL, check=True)
assert rd(S, "mode-monitor/oc-midi.cfg") == cfg and rd(S, "midi.cfg") is None and rd(S, "my-printer.cfg").strip() == MINE.strip(); print("ok over SSH")
run("--uninstall"); assert rd(C, "api-server/oc-midi.cfg") is None and rd(S, "mode-monitor/oc-midi.cfg") is None and rd(C, "api-server/api-server.cfg") and rd(S, "mode-monitor/mode-monitor.cfg"); print("ok uninstall\nALL OK")
