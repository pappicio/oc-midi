#!/usr/bin/env python3
"""Builds the included MIDI files (midi/*.mid) from traditional and public-domain tunes.
Channel 1 melody, 2 second voice, 3 bass, 4 chords, 10 drums."""
import os, re, struct
Q = 480
N = dict(c=0, d=2, e=4, f=5, g=7, a=9, b=11)
CH = {"": (0, 4, 7), "m": (0, 3, 7), "7": (0, 4, 10)}

def notes(s, d, o):
    out, t = [], 0
    for x in s.split(","):
        m = re.match(r"(\d*)([a-gp])(#?)(\.?)(\d?)(\.?)$", x.strip()); assert m, x
        n = int(4 * Q / int(m[1] or d) * (1.5 if m[4] or m[6] else 1))
        if m[2] != "p": out.append((t, n, 12 * (int(m[5] or o) + 1) + N[m[2]] + bool(m[3])))
        t += n
    return out, t

def chords(s):
    """"C4 G2 Am2" -> (start, length, root, pitch classes); lengths in quarters"""
    out, t = [], 0
    for x in s.split():
        m = re.match(r"([A-G]#?)(m|7)?:([\d.]+)$", x); assert m, x
        n = int(float(m[3]) * Q); r = (N[m[1][0].lower()] + ("#" in m[1])) % 12
        out.append((t, n, r, [(r + i) % 12 for i in CH[m[2] or ""]])); t += n
    return out, t

def near(pc, low): return low + (pc - low) % 12

def song(name, bpm, melody, chord, meter, d=4, o=5, pickup=0., drums=True, harmony=True):
    mel, end = notes(melody, d, o); ev = []
    def add(ch, t, n, p, v): ev.append((t, 1, 0x90 | ch, p, v)); ev.append((t + max(n, 30), 0, 0x80 | ch, p, 0))
    for t, n, p in mel: add(0, t, int(n * .92), p, 100)
    if chord:
        cs, cend = chords(chord); p0 = int(pickup * Q); assert cend + p0 == end, (name, (cend + p0) / Q, end / Q)
        at = lambda t: next((c for c in cs if c[0] + p0 <= t < c[0] + p0 + c[1]), None)
        if harmony:
            for t, n, p in mel:
                c = at(t)
                if c and n >= Q // 2: add(1, t, int(n * .9), max(q for q in range(p - 12, p - 2) if q % 12 in c[3]), 62)
        bar = int(meter[0] * Q); step = int(meter[1] * Q); t = p0; last = None
        while t < end:
            k = (t - p0) % bar // step; c = at(t); beats = bar // step
            if k == 0 or c is not last or (beats == 4 and k == 2):
                pc = c[2] if not (beats == 4 and k == 2 and c is last) else c[3][2]
                add(2, t, int(step * .85), near(pc, 41), 88)
            if k or beats == 1 or meter[1] == 1.5:
                for q in c[3]: add(3, t + (step // 3 * 2 if meter[1] == 1.5 else 0), int(step * (.3 if meter[1] == 1.5 else .45)), near(q, 55), 40)
            if drums:
                add(9, t, 60, 36 if k % 2 == 0 and (beats != 3 or k == 0) else 38, 60 if k % 2 == 0 else 38)
                for h in range(2): add(9, t + h * step // 2, 40, 42, 26)
            last = c; t += step
    ev.sort(key=lambda e: (e[0], e[1]))
    def var(v):
        b = [v & 127]; v >>= 7
        while v: b.insert(0, v & 127 | 128); v >>= 7
        return bytes(b)
    trk = b"\x00\xff\x51\x03" + int(6e7 / bpm).to_bytes(3, "big"); now = 0
    for t, _, *b in ev: trk += var(t - now) + bytes(b); now = t
    trk += b"\x00\xff\x2f\x00"
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "midi", name + ".mid")
    open(path, "wb").write(b"MThd" + struct.pack(">IHHH", 6, 0, 1, Q) + b"MTrk" + struct.pack(">I", len(trk)) + trk)
    print("%-26s %5.1f s %5d bytes" % (name, end / Q * 60 / bpm, os.path.getsize(path)))

src = {}
for f, s in (l.split("|", 1) for l in """\
jingle_bells|e,e,2e,e,e,2e,e,g,c.,8d,1e,f,f,f.,8f,f,e,e,8e,8e,e,d,d,e,2d,2g,e,e,2e,e,e,2e,e,g,c.,8d,1e,f,f,f.,8f,f,e,e,8e,8e,g,g,f,d,1c
tu_scendi|8c6,c6,8d6,c6,8a#,8a#,2a,8g,8a,8a#,8c6,8c6,8a#,8a,2g,8p,8a,g,8a,a#,8a,g.,d6.,8c6,8d6,8c6,8a#,8a,8g,2a,8p,8a,g,8a,a#,8a,g.,d6.,8c6,8d6,8c6,8a#,8a,8g,f.,8a,8a#,8c6,a#,8a#,8g,8a,8a#,a,8a,8a,8a#,8c6,a#,8a#,8g,8a,8a#,2a,8p,8g,8a,8a#,8c6,8c6,8a#,8a,2g,8p,8a,g,8a,a#,8a,g.,d6.,8c6,8d6,8c6,8a#,8a,8g,2a,8p,8a,g,8a,a#,8a,g.,d6.,8c6,8d6,8c6,8a#,8a,8g,2f.
astro|g.,8a,g,2e.,g.,8a,g,2e.,2d6,d6,2b.,2c6,c6,2g.,2a,a,c6.,8b,a,g.,8a,g,2e.,2a,a,c6.,8b,a,g.,8a,g,2e.,2d6,d6,f6.,8d6,b,2c6.,2e6.,c6,g,e,g.,8f,d,2c.
wish|d,g,8g,8a,8g,8f#,e,e,e,a,8a,8b,8a,8g,f#,d,d,b,8b,8c6,8b,8a,g,e,8d,8d,e,a,f#,2g,d,g,g,g,2f#,f#,g,f#,e,2d,a,b,a,g,d6,d,8d,8d,e,a,f#,2g
deck|c6.,8a#,a,g,f,g,a,f,8g,8a,8a#,8g,a.,8g,f,e,2f,c6.,8a#,a,g,f,g,a,f,8g,8a,8a#,8g,a.,8g,f,e,2f,g.,8a,a#,g,a.,8a#,c6,g,8a,8b,c6,8d6,8e6,f6,e6,d6,2c6,c6.,8a#,a,g,f,g,a,f,8d6,8d6,8d6,8d6,c6.,8a#,a,g,2f
joy|4d6,c#6.,16b,4a.,g,4f#,4e,4d.,a,4b.,b,4c#6.,c#6,4d6.,d6,d6,c#6,b,a,a.,16g,f#,d6,d6,c#6,b,a,a.,16g,f#,f#,f#,f#,f#,16f#,16g,4a.,16g,16f#,e,e,e,16e,16f#,4g.,16f#,16e,d,4d6,b,a.,16g,f#,g,4f#,4e,2d""".split("\n")): src[f] = s
bars = lambda s, n: " ".join(x + ":%g" % n for x in s.split())
song("jingle_bells", 200, src["jingle_bells"], bars("C C C C F C D7 G C C C C F C G7 C", 4), (4, 1))
r = "C:3 C:1.5 A#:1.5 F:1.5 C:1.5 "
song("tu_scendi_dalle_stelle", 84, src["tu_scendi"], bars("F F F C", 3) + " " + r + "F:3 " + r + "F:3 C:3 F:3 C:3 F:3 F:3 C:3 " + r + "F:3 " + r + "F:3", (3, 1.5), pickup=.5, drums=False)
song("astro_del_ciel", 108, src["astro"], bars("C C C C G G C C F F C C F F C C G G C C C G C", 3), (3, 1), drums=False)
song("we_wish_you", 170, src["wish"], bars("G C A7 D B7 Em", 3) + " C:1 D:2 G:3 G:3 D:3 A7:3 D:3 G:3 G:3 C:1 D7:2 G:2", (3, 1), pickup=1)
v = "F:4 F:4 C:2 F:2 A#:1 C:1 F:2 "
song("deck_the_halls", 170, src["deck"], v + v + "C:4 F:4 F:2 G7:2 C:1 G:1 C:2 F:4 F:4 A#:2 F:2 F:1 C:1 F:2", (4, 1))
song("joy_to_the_world", 100, src["joy"], "D:1 A:1 D:2 D:1 A:1 D:2 G:2 A:2 D:2 D:1 G:1 D:2 D:1 G:1 D:2 D:2 D:2 A:2 A7:2 D:1 G:1 D:2 A7:2 D:2", (2, 1), d=8)
a = "8f.,16f,f.,8g,8a.,16a,a.,8a,8g,8a,a#,e,g,f"
song("o_tannenbaum", 100, "c," + a + ",8p,8c6,8c6,8a,d6.,8c6,8c6,8a#,a#.,8a#,8a#,8g,c6.,8a#,8a#,8a,a,c," + a, "F:3 F:3 C7:3 C:1 F:2 F:1 A#:2 Gm:3 C7:3 F:3 F:3 F:3 C7:3 C:1 F:1", (3, 1), pickup=1, drums=False)
b = "e,e,f,g,g,f,e,d,c,c,d,e,"
song("inno_alla_gioia", 140, b + "e.,8d,2d," + b + "d.,8c,2c,d,d,e,c,d,8e,8f,e,c,d,8e,8f,e,d,c,d,2g4," + b + "d.,8c,2c", "C:4 G:4 C:4 C:2 G:2 C:4 G:4 C:4 G:2 C:2 G:3 C:1 G:3 C:1 G:4 Am:1 D:1 G:2 C:4 G:4 C:4 G:2 C:2", (4, 1))
song("stampa_finita", 160, "8g,8c6,8e6,g6,8e6,2g.6", "C:6", (4, .5), drums=False)
song("stampa_annullata", 140, "8g,8e,2c", "C:3", (3, 1), drums=False)
song("errore", 130, "8e,8d#,8d,2c#", None, None)
song("avvio", 160, "8c,8e,8g,2c6", "C:3.5", (4, .5), drums=False)
