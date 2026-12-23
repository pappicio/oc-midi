"""python3 test/test_install.py <binary>: install.sh on a terminal, with an ssh that runs the command in another home."""
import http.server, json, os, pty, re, select, shutil, subprocess, sys, threading, time
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__))); W = R + "/test/work2"; shutil.rmtree(W, 1)
P, C, H, D = W + "/plugin", W + "/config", W + "/sbc", W + "/data"; S = H + "/printer_data/config"
for x in (C, S, W + "/bin"): os.makedirs(x)
shutil.copytree(R, P, ignore=shutil.ignore_patterns("test", "work*")); shutil.copy(sys.argv[1], P + "/bin/oc-midi")
sh = open(P + "/install.sh").read(); a = '[ -d /usr/data/opencreator/klipper/config ]'; assert a in sh; open(P + "/install.sh", "w").write(sh.replace(a, "[ -d %s ]" % C))
SAVE = "\n#*# <--- SAVE_CONFIG --->\n#*# z = 1\n"
w = lambda p, t: open(p, "w").write(t); rd = lambda p: open(p).read()
w(C + "/printer.cfg", "[printer]\n" + SAVE); w(S + "/printer.cfg", "[include printer.base.cfg]\r\n[include my-printer.cfg]\r\n" + SAVE); w(S + "/my-printer.cfg", "[gcode_macro MIA]\ngcode:\n    G28"); os.chmod(S + "/my-printer.cfg", 0o640)
w(W + "/bin/ssh", '#!/bin/sh\necho "$@" > %s/ssh.log\nprintf "password: " > /dev/tty; read -r p < /dev/tty; [ "$p" = segreta ] || { echo "Permission denied"; exit 255; }\nfor c; do :; done\nHOME=%s exec sh -c "$c"\n' % (W, H)); os.chmod(W + "/bin/ssh", 0o755)
w(W + "/bin/ip", '#!/bin/sh\n[ "$2" = route ] && echo "$4 dev eth0 src 192.168.1.194 uid 0" || echo "2: eth0 inet 192.168.1.194/24 x"\n'); os.chmod(W + "/bin/ip", 0o755)
req = []
class M(http.server.BaseHTTPRequestHandler):
    def log_message(s, *a): pass
    def out(s, c, b): s.send_response(c); s.send_header("Content-Length", str(len(b))); s.end_headers(); s.wfile.write(b)
    def do_GET(s):
        f = s.path.split("/")[-1]
        if "query" in s.path: return s.out(200, json.dumps({"result": {"status": {"print_stats": {"state": "standby"}}}}).encode())
        s.out(200, open(S + "/" + f, "rb").read()) if os.path.exists(S + "/" + f) else s.out(404, b"{}")
    def do_POST(s): s.rfile.read(int(s.headers["Content-Length"])); req.append(s.path); s.out(200, b"{}")
srv = http.server.ThreadingHTTPServer(("127.0.0.1", 17297), M); threading.Thread(target=srv.serve_forever, daemon=True).start()
env = dict(os.environ, OC_MIDI_DATA=D, OC_MIDI_CONFIG=C, OC_MOONRAKER_PORT="17297", OC_MIDI_SBC_PORT="17297", OC_MIDI_TUNNEL_MARK="/none", OC_MIDI_TEST_IP="192.168.1.194", PATH=W + "/bin:" + os.environ["PATH"])
def run(script, answers):
    pid, fd = pty.fork()
    if not pid: os.chdir(P); os.execvpe("sh", ["sh", script], env)
    out = ""; answers = list(answers); asked = 0; end = time.time() + 40
    while time.time() < end:
        if select.select([fd], [], [], .3)[0]:
            try: b = os.read(fd, 4096)
            except OSError: break
            if not b: break
            out += b.decode()
        q = len(re.findall(r"(\]: |address: |password: )", out))
        if q > asked and answers: os.write(fd, (answers.pop(0) + "\n").encode()); asked += 1
    return os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]), out, answers
c, o, left = run("install.sh", ["n"]); assert c == 0 and "skipped" in o and os.path.exists(D + "/sbc.none") and not os.path.exists(D + "/sbc.txt"), o
c, o, left = run("update.sh", []); assert c == 0 and "Is there an SBC" not in o, o
c, o, left = run("install.sh", ["y", "", ]); assert c == 0 and "not found" in o and "IP address is needed" in o, o       # no name, no suggestion
c, o, left = run("install.sh", ["y", "127.0.0.1", "", "", "sbagliata"]); assert c == 0 and "Permission denied" in o and "not linked" in o and not os.path.exists(S + "/midi.cfg") and not os.path.exists(D + "/sbc.txt"), o
c, o, left = run("install.sh", ["s", "127.0.0.1", "2222", "opi", "segreta"]); assert c == 0 and not left and "[OK] SBC ready" in o and "SBC linked" in o, o
print(o[o.index("====="):].replace("\r", "")); assert rd(W + "/ssh.log").startswith("-p 2222 -l opi 127.0.0.1 ")
m = rd(S + "/midi.cfg"); assert "http://192.168.1.194:8795/api/stop" in m and m.startswith("# Written by") and m.endswith("\n") and "/api/restart" not in m and req == ["/printer/restart"], req      # only the restart: the daemon found nothing to change
assert rd(S + "/my-printer.cfg") == "[gcode_macro MIA]\ngcode:\n    G28\n\n[include midi.cfg]\n" and os.stat(S + "/my-printer.cfg").st_mode & 0o777 == 0o640 and rd(S + "/my-printer.cfg.bak-oc-midi").endswith("G28")
assert open(S + "/printer.cfg", newline="").read() == "[include printer.base.cfg]\r\n[include my-printer.cfg]\r\n" + SAVE and rd(C + "/my-printer.cfg").endswith("[include midi.cfg]\n")
c, o, left = run("update.sh", []); assert c == 0 and "Is there an SBC" not in o, o
c, o, left = run("install.sh", ["y", "", "", "", "segreta"]); assert c == 0 and "[127.0.0.1]" in o and "already up to date" in o and len(req) == 1, o
assert "segreta" not in "".join(rd(os.path.join(D, f)) for f in os.listdir(D))
r = subprocess.run(["setsid", "sh", P + "/install.sh"], env=env, capture_output=True, text=True, stdin=subprocess.DEVNULL); assert r.returncode == 0 and "No terminal" in r.stdout, r.stdout + r.stderr
print("INSTALL TESTS PASSED")
