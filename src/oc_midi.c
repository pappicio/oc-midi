/*
 * oc-midi: MIDI files on the Creator 5's buzzer, from a web page (oc-plugin startup item).
 *
 * SoC mode: the sound comes from OpenCreator's own [creator5_midi] module (C5_MIDI). This plugin manages its
 * files and writes config/api-server/oc-midi.cfg, with a macro for every song that has one and the songs that start by
 * themselves (print finished, cancelled, error, Klipper started).
 *
 * Tunneled mode: Klipper runs on the SBC, far from the buzzer. The songs stay here and this daemon plays them,
 * with the mixer of OpenCreator's c5_buzzer.c; the SBC gets a
 * config/mode-monitor/oc-midi.cfg whose macros ask this daemon to play.
 *
 *   oc-midi [--port N] [--dir PLUGIN_DIR]     the daemon
 *   oc-midi --dir PLUGIN_DIR --install        writes the Klipper config, and takes away the midi.cfg of 1.3.0 and before
 *   oc-midi --resolve NAME.local              prints its address (mDNS)
 *   oc-midi --sbc-cfg IP                      prints the Klipper config of the SBC; IP is the printer's
 *   oc-midi --link IP                         keeps the macros of the SBC at IP up to date from now on
 *   oc-midi --uninstall                       takes the Klipper config away
 *
 * This file may be distributed under the terms of the GNU GPLv3 license.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "screen.h"
#include "oc_peer.h"

#define VERSION     "1.4.0"
#define DATA_DIR    "/usr/data/opencreator/oc-midi-data"
#define CONFIG_DIR  "/usr/data/opencreator/klipper/config"
#define TUNNEL_MARK "/usr/data/opencreator/tunneled/tunneled.sh"
#define URL_FILE    "/usr/data/opencreator/plugins/.moonraker-url"   /* oc-plugin: the SBC's Moonraker */
#define SOC_MOON    "http://127.0.0.1:7125"
#define MAX_HEADER  8192
#define MAX_BODY    (1024 * 1024)
#define MAX_MIDI    (1024 * 1024)
#define MAX_CFG     (1024 * 1024)
#define MAX_REPLY   (2 * 1024 * 1024)
#define MAX_FILES   300

static char g_dir[512] = ".", g_data[512], g_cfg[512], g_midi[540], g_apikey[128];
static int g_port = 8795, g_srv = -1;
static volatile sig_atomic_t g_stop;
static pid_t g_sync;               /* writes to the SBC */
static double g_sync_at;           /* when to start it; 0 = nothing to do */
static pid_t g_child;              /* the player, in tunneled mode */
static char g_playing[100], g_playerr[200], g_local_ip[64];

/* ---- helpers --------------------------------------------------------------- */

static void logmsg(const char *fmt, ...)
{
    char ts[32];
    time_t now = time(NULL);
    va_list ap;
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", localtime(&now));
    printf("%s ", ts);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

static double mono(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

typedef struct { char *s; size_t n, cap; } buf_t;

static void b_add(buf_t *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 512;
        char *p;
        while (cap < b->n + n + 1)
            cap *= 2;
        p = realloc(b->s, cap);
        if (!p)
            abort();
        b->s = p;
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}
static void b_str(buf_t *b, const char *s) { b_add(b, s, strlen(s)); }
__attribute__((format(printf, 2, 3)))
static void b_fmt(buf_t *b, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n > 0)
        b_add(b, tmp, (size_t)n < sizeof tmp ? (size_t)n : sizeof tmp - 1);
}
static void b_json(buf_t *b, const char *s)
{
    b_add(b, "\"", 1);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            char e[2] = { '\\', (char)c };
            b_add(b, e, 2);
        } else if (c == '\n')
            b_add(b, "\\n", 2);
        else if (c < 32)
            b_fmt(b, "\\u%04x", c);
        else
            b_add(b, s, 1);
    }
    b_add(b, "\"", 1);
}
static void b_free(buf_t *b) { free(b->s); memset(b, 0, sizeof *b); }

static char *read_file(const char *path, size_t max, size_t *len)
{
    struct stat st;
    char *d = NULL;
    size_t n = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return NULL;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && (size_t)st.st_size <= max && (d = malloc((size_t)st.st_size + 1))) {
        while (n < (size_t)st.st_size) {
            ssize_t r = read(fd, d + n, (size_t)st.st_size - n);
            if (r <= 0)
                break;
            n += (size_t)r;
        }
        d[n] = 0;
        if (len)
            *len = n;
    }
    close(fd);
    return d;
}

static int write_file(const char *path, const char *d, size_t n)
{
    char tmp[700];
    int fd, ok;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return -1;
    ok = write(fd, d, n) == (ssize_t)n;
    ok &= fsync(fd) == 0;
    ok &= close(fd) == 0;
    if (!ok || rename(tmp, path)) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* ---- JSON lookup (members of an object, in place) ------------------------------ */

static const char *j_ws(const char *p) { while (*p && isspace((unsigned char)*p)) p++; return p; }
static const char *j_strend(const char *p)      /* p at the opening quote; returns past the closing one */
{
    for (p++; *p && *p != '"'; p++)
        if (*p == '\\' && p[1])
            p++;
    return *p ? p + 1 : p;
}
static const char *j_skip(const char *p)
{
    int depth = 0;
    p = j_ws(p);
    do {
        if (*p == '"') {
            p = j_strend(p);
            if (!depth)
                return p;
            continue;
        }
        if (*p == '{' || *p == '[')
            depth++;
        else if (*p == '}' || *p == ']') {
            if (!depth)
                return p;
            if (!--depth)
                return p + 1;
        } else if (*p == ',' && !depth)
            return p;
        if (*p)
            p++;
    } while (*p);
    return p;
}
static const char *j_get(const char *obj, const char *key)
{
    size_t k = strlen(key);
    const char *p;
    if (!obj)
        return NULL;
    p = j_ws(obj);
    if (*p != '{')
        return NULL;
    p = j_ws(p + 1);
    while (*p == '"') {
        const char *e = j_strend(p);
        int hit = (size_t)(e - p) == k + 2 && !memcmp(p + 1, key, k);
        p = j_ws(e);
        if (*p != ':')
            return NULL;
        p = j_ws(p + 1);
        if (hit)
            return p;
        p = j_ws(j_skip(p));
        if (*p != ',')
            return NULL;
        p = j_ws(p + 1);
    }
    return NULL;
}
static double j_num(const char *v, double def)
{
    char *e;
    double d;
    if (!v)
        return def;
    if (*v == '"')
        v++;
    d = strtod(v, &e);
    return e == v || !isfinite(d) ? def : d;
}
static void j_str(const char *v, char *out, size_t sz)
{
    size_t n = 0;
    if (v && *v == '"')
        for (v++; *v && *v != '"' && n + 1 < sz; v++) {
            if (*v == '\\' && v[1]) {
                v++;
                out[n++] = *v == 'n' ? ' ' : *v;
            } else
                out[n++] = *v;
        }
    out[n] = 0;
}
static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ---- MIDI check (same limits as creator5_midi.py) ------------------------------------ */

static uint32_t be(const uint8_t *p, int n) { uint32_t v = 0; while (n--) v = v << 8 | *p++; return v; }
static int varlen(const uint8_t *d, size_t end, size_t *p, uint32_t *v)
{
    int i;
    for (*v = 0, i = 0; i < 4 && *p < end; i++) {
        uint8_t b = d[(*p)++];
        *v = *v << 7 | (b & 0x7f);
        if (!(b & 0x80))
            return 0;
    }
    return -1;
}
enum { EV_NOTE_OFF, EV_NOTE_ON, EV_VOLUME, EV_ALL_OFF, EV_TEMPO };
typedef struct { uint32_t at, order; uint8_t kind, channel, note; uint32_t value; } ev_t;    /* at: ticks, then ms */

/* Same tick: tempo and volume first, then note-offs, then note-ons */
static int cmp_ev(const void *a, const void *b)
{
    static const uint8_t RANK[] = { 1, 2, 0, 1, 0 };
    const ev_t *x = a, *y = b;
    if (x->at != y->at)
        return x->at < y->at ? -1 : 1;
    if (RANK[x->kind] != RANK[y->kind])
        return RANK[x->kind] - RANK[y->kind];
    return x->order < y->order ? -1 : x->order > y->order;
}

/* Reads a file: number of notes (or -1 with a message), length in ms and, if out isn't NULL, the events in ms
 * without the leading silence (channel 0: all) */
static int midi_read(const uint8_t *d, size_t n, double speed, int only, ev_t **out, int *count, double *ms, char *err,
                     size_t esz)
{
    ev_t *t = NULL, *w;
    size_t p, end;
    int notes = 0, nt = 0, cap = 0, tracks, div, i, k;
    uint32_t v, last = 0;
    double now = 0, first = -1, us = 500000;

    if (n < 14 || memcmp(d, "MThd", 4)) {
        snprintf(err, esz, "not a MIDI file");
        return -1;
    }
    tracks = (int)be(d + 10, 2);
    div = (int)be(d + 12, 2);
    if (be(d + 8, 2) > 1 || div & 0x8000 || !div) {
        snprintf(err, esz, be(d + 8, 2) > 1 ? "MIDI format 2 not supported" : "SMPTE time not supported");
        return -1;
    }
    if (be(d + 4, 4) > n - 8)
        goto bad;
    for (p = 8 + be(d + 4, 4); tracks > 0; tracks--, p = end) {
        uint32_t tick = 0;
        int status = 0;
        if (p + 8 > n || memcmp(d + p, "MTrk", 4) || be(d + p + 4, 4) > n - p - 8)
            goto bad;
        end = p + 8 + be(d + p + 4, 4);
        p += 8;
        while (p < end) {
            ev_t e = { 0 };
            int use = 0;
            if (varlen(d, end, &p, &v) || p >= end)
                goto bad;
            tick += v;
            if (d[p] == 0xff) {
                int kind;
                if (p + 2 > end)
                    goto bad;
                kind = d[p + 1];
                p += 2;
                if (varlen(d, end, &p, &v) || v > end - p)
                    goto bad;
                if (kind == 0x51 && v == 3) {
                    e.kind = EV_TEMPO;
                    e.value = be(d + p, 3);
                    use = 1;
                }
                p += v;
                if (kind == 0x2f)
                    break;
            } else if (d[p] == 0xf0 || d[p] == 0xf7) {
                p++;
                if (varlen(d, end, &p, &v) || v > end - p)
                    goto bad;
                p += v;
            } else {
                if (d[p] & 0x80)
                    status = d[p++];
                else if (!status)
                    goto bad;
                k = status & 0xf0;
                if (k == 0xc0 || k == 0xd0) {
                    p++;
                    continue;
                }
                if (p + 2 > end)
                    goto bad;
                e.channel = status & 0x0f;
                e.note = d[p] & 0x7f;
                e.value = d[p + 1] & 0x7f;
                p += 2;
                use = !only || e.channel == only - 1;
                if (k == 0x90 && e.value)
                    e.kind = EV_NOTE_ON;
                else if (k == 0x80 || k == 0x90)
                    e.kind = EV_NOTE_OFF;
                else if (k == 0xb0 && e.note == 7)
                    e.kind = EV_VOLUME;
                else if (k == 0xb0 && (e.note == 120 || e.note == 123))
                    e.kind = EV_ALL_OFF;
                else
                    use = 0;
            }
            if (!use)
                continue;
            if (nt == cap) {
                cap = cap ? cap * 2 : 256;
                if (!(w = realloc(t, (size_t)cap * sizeof *t)))
                    abort();
                t = w;
            }
            e.at = tick;
            e.order = (uint32_t)nt;
            t[nt++] = e;
        }
    }
    if (nt)
        qsort(t, (size_t)nt, sizeof *t, cmp_ev);
    for (i = k = 0; i < nt; i++) {
        now += (double)(t[i].at - last) * us / div / 1e3 / speed;
        last = t[i].at;
        if (t[i].kind == EV_TEMPO) {
            us = t[i].value;
            continue;
        }
        if (t[i].kind == EV_NOTE_ON) {
            notes++;
            if (first < 0)
                first = now;
        }
        t[k] = t[i];
        /* before the first note: marked, moved to 0 below */
        t[k++].at = first < 0 ? 0 : (uint32_t)(now - first);
    }
    if (!notes) {
        snprintf(err, esz, "no notes in this file");
        free(t);
        return -1;
    }
    *ms = now - first;
    if (out) {
        *out = t;
        *count = k;
    } else
        free(t);
    return notes;
bad:
    snprintf(err, esz, "damaged MIDI file");
    free(t);
    return -1;
}
static int midi_info(const uint8_t *d, size_t n, double *ms, char *err, size_t esz)
{
    return midi_read(d, n, 1, 0, NULL, NULL, ms, err, esz);
}

/* ---- buzzer player (tunneled mode), in its own process ---------------------------------------
 * The mixer and its timing are those of klippy/chelper/c5_buzzer.c of OpenCreator's Kalico (GPLv3). */

#define SAMPLE_RATE 16000
#define SAMPLES_PER_MS (SAMPLE_RATE / 1000)
#define PWM_CHANNEL "pc12"
#define PWM_PERIOD 1000             /* counts: a 64 kHz carrier */
#define PWM_MARGIN 20
#define DUTY_STEP 4
#define PWM_REQUEST 0x8001500B      /* /dev/jz_pwm */
#define PWM_SET_WC 0xC004502D
#define PWM_RETRIES 20
#define SPIN_S 20e-6
#define RESYNC_S 0.005
#define RT_PRIORITY 20
#define AUDIO_CPU 1
#define VOICES 24
#define DRUMS 4
#define DRUM_CHANNEL 9
#define GAIN 0.6f
#define HELD_FLOOR 0.35f
#define HELD_FADE 0.0015f

static struct { uint32_t phase, step; float amp, env; uint8_t channel, note, on; } voices[VOICES];
static struct { float env, fade, amp, value; int hold, count; } drums[DRUMS];
static float ch_volume[16];
static uint32_t noise = 0xace1;
static int pwm_fd = -1, pwm_index, next_drum;
static FILE *pwm_dump;              /* tests: the duty values go to a file, at full speed */

static void run_event(const ev_t *e, int transpose)
{
    int i, v = -1;
    switch (e->kind) {
    case EV_NOTE_ON:
        if (e->channel == DRUM_CHANNEL) {
            int k = e->note == 35 || e->note == 36, sn = e->note == 38 || e->note == 40;
            i = next_drum;
            next_drum = (next_drum + 1) % DRUMS;
            drums[i].env = 1.f;
            drums[i].count = 0;
            drums[i].hold = k ? 8 : 1;
            drums[i].fade = k ? 0.992f : sn ? 0.996f : 0.985f;
            drums[i].amp = (float)e->value / 127.f * (k ? 1.2f : sn ? 1.f : 0.5f);
            break;
        }
        for (i = 0; i < VOICES && v < 0; i++)
            if (!voices[i].on)
                v = i;
        if (v < 0)
            for (v = 0, i = 1; i < VOICES; i++)
                if (voices[i].env < voices[v].env)
                    v = i;
        voices[v].step = (uint32_t)(int64_t)fmin(440. * pow(2, (e->note + transpose - 69) / 12.) * 4294967296. / SAMPLE_RATE,
                                                 2147483647.);
        voices[v].amp = (float)e->value / 127.f;
        voices[v].env = 1.f;
        voices[v].channel = e->channel;
        voices[v].note = e->note;
        voices[v].on = 1;
        break;
    case EV_NOTE_OFF:
        for (i = 0; i < VOICES; i++)
            if (voices[i].on && voices[i].channel == e->channel && voices[i].note == e->note) {
                voices[i].on = 0;
                break;
            }
        break;
    case EV_VOLUME:
        ch_volume[e->channel] = (float)e->value / 127.f;
        break;
    case EV_ALL_OFF:
        for (i = 0; i < VOICES; i++)
            if (voices[i].channel == e->channel)
                voices[i].on = 0;
        break;
    }
}
static void mix_block(float *out, float gain)
{
    int i, s;
    memset(out, 0, SAMPLES_PER_MS * sizeof *out);
    for (i = 0; i < VOICES; i++) {
        float level;
        if (!voices[i].on)
            continue;
        level = voices[i].amp * voices[i].env * ch_volume[voices[i].channel];
        for (s = 0; s < SAMPLES_PER_MS; s++) {
            voices[i].phase += voices[i].step;
            out[s] += voices[i].phase & 0x80000000u ? level : -level;
        }
        if (voices[i].env > HELD_FLOOR)
            voices[i].env -= voices[i].env * HELD_FADE;
    }
    for (i = 0; i < DRUMS; i++) {
        if (drums[i].env < 0.01f)
            continue;
        for (s = 0; s < SAMPLES_PER_MS; s++) {
            if (drums[i].count-- <= 0) {
                drums[i].count = drums[i].hold - 1;
                noise = noise * 1664525u + 1013904223u;
                drums[i].value = noise & 0x80000000u ? 1.f : -1.f;
            }
            out[s] += drums[i].value * drums[i].amp * drums[i].env * ch_volume[DRUM_CHANNEL];
            drums[i].env *= drums[i].fade;
        }
    }
    for (s = 0; s < SAMPLES_PER_MS; s++)
        out[s] = fmaxf(-1.f, fminf(1.f, out[s] * gain));
}
static int write_wc(int high, int low)
{
    uint32_t arg[2] = { (uint32_t)pwm_index, (uint32_t)high << 16 | (uint32_t)low };
    int i;
    for (i = 0; i < PWM_RETRIES; i++)
        if (ioctl(pwm_fd, PWM_SET_WC, arg) == 0)
            return 1;
    return 0;
}
static void sleep_until(double when)
{
    double wait = when - mono();
    if (wait > 0) {
        struct timespec ts = { (time_t)wait, (long)(fmod(wait, 1) * 1e9) };
        nanosleep(&ts, NULL);
    }
}
static void sound(const ev_t *ev, int count, uint32_t length, int transpose, int level)
{
    const double step = 1.0 / SAMPLE_RATE;
    const int swing = PWM_PERIOD / 2 - PWM_MARGIN;
    struct sched_param rt = { .sched_priority = RT_PRIORITY };
    float mix[SAMPLES_PER_MS];
    double start;
    uint32_t t;
    int last = -1, next = 0, i, s;
    cpu_set_t cpus;
    for (i = 0; i < 16; i++)
        ch_volume[i] = 100 / 127.f;
    if (!pwm_dump) {
        CPU_ZERO(&cpus);
        CPU_SET(AUDIO_CPU, &cpus);
        sched_setaffinity(0, sizeof cpus, &cpus);
        sched_setscheduler(0, SCHED_FIFO, &rt);
    }
    start = mono();
    for (t = 0; t < length && !g_stop; t++) {
        if (!pwm_dump)
            sleep_until(start - step);
        while (next < count && ev[next].at <= t)
            run_event(&ev[next++], transpose);
        mix_block(mix, GAIN * (float)level / 100.f);
        for (s = 0; s < SAMPLES_PER_MS; s++) {
            int high = (PWM_PERIOD / 2 + (int)(mix[s] * swing)) & ~(DUTY_STEP - 1);
            if (pwm_dump) {
                fwrite(&(int16_t){ (int16_t)high }, 2, 1, pwm_dump);
                continue;
            }
            if (high == last)
                continue;
            sleep_until(start + s * step - SPIN_S);
            while (mono() < start + s * step)
                ;
            if (write_wc(high, PWM_PERIOD - high))
                last = high;
        }
        start += SAMPLES_PER_MS * step;
        if (mono() - start > RESYNC_S)
            start = mono();
    }
    if (pwm_dump) {
        fclose(pwm_dump);
        while (!g_stop && getenv("OC_MIDI_PWM_WAIT"))
            usleep(20000);
    } else
        write_wc(1, 0);
}

/* One cmd_pwm command (the vendor's PWM tool). Killed after 3 s. 0 = done. */
static int cmd_pwm(const char *a, const char *b, const char *c, const char *d, const char *e, const char *f)
{
    pid_t pid = fork();
    int st, i;
    if (pid < 0)
        return -1;
    if (!pid) {
        int nul = open("/dev/null", O_RDWR);
        dup2(nul, 0);
        dup2(nul, 1);
        dup2(nul, 2);
        signal(SIGTERM, SIG_DFL);
        execlp("cmd_pwm", "cmd_pwm", a, b, c, d, e, f, (char *)NULL);
        _exit(127);
    }
    for (i = 0; i < 300; i++) {
        if (waitpid(pid, &st, WNOHANG) == pid)
            return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        usleep(10000);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &st, WNOHANG);
    return -1;
}

/* The channel is set up once: the kernel refuses it (harmlessly) when it is already working, and asking again
 * and again can hang the driver. */
static int buzzer_ready(char *err, size_t esz)
{
    static int done;
    int rc;
    if (done)
        return 0;
    rc = cmd_pwm("config", PWM_CHANNEL, "freq=50000000", "max_level=300", "active_level=1", "accuracy_priority=freq");
    if (rc == 127 || rc < 0) {
        snprintf(err, esz, rc == 127 ? "cmd_pwm not found on this printer" : "the buzzer driver does not answer");
        return -1;
    }
    cmd_pwm("set_level", PWM_CHANNEL, "100", NULL, NULL, NULL);
    cmd_pwm("set_prescale", PWM_CHANNEL, "6", NULL, NULL, NULL);
    done = 1;
    return 0;
}

static void reap(void)
{
    int st;
    if (g_child && waitpid(g_child, &st, WNOHANG) == g_child) {
        g_child = 0;
        g_playing[0] = 0;
        cmd_pwm("set_wc", PWM_CHANNEL, "1", "0", NULL, NULL);
        cmd_pwm("disable_channels", PWM_CHANNEL, NULL, NULL, NULL, NULL);
        if (!WIFEXITED(st) || WEXITSTATUS(st))
            snprintf(g_playerr, sizeof g_playerr, "can't open the PWM driver");
    }
}
static void player_stop(void)
{
    int i;
    if (!g_child)
        return;
    kill(g_child, SIGTERM);
    for (i = 0; i < 100 && g_child; i++) {
        usleep(10000);
        reap();
    }
    if (g_child) {
        kill(g_child, SIGKILL);
        usleep(50000);
        reap();
    }
}

/* ---- songs and macros ------------------------------------------------------------------ */

static const char *EVENTS[] = { "none", "complete", "cancelled", "error", "start", NULL };
typedef struct {
    char file[96], macro[48];           /* macro empty: none */
    double speed;
    int level, transpose, channel, event;
} song_t;
typedef struct { song_t v[MAX_FILES]; int n; } songs_t;

static int ends_ci(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a > b && !strcasecmp(s + a - b, suf);
}
/* Names that are safe inside FILE="..." and in a macro template */
static int valid_file(const char *f)
{
    const char *p;
    if (!isalnum((unsigned char)*f) || strlen(f) > 90 || !(ends_ci(f, ".mid") || ends_ci(f, ".midi")))
        return 0;
    for (p = f; *p; p++)
        if (!isalnum((unsigned char)*p) && !strchr("._-", *p))
            return 0;
    return 1;
}
static void safe_name(const char *in, char *out, size_t sz)     /* without extension */
{
    size_t n = 0, len = strlen(in);
    if (ends_ci(in, ".mid")) len -= 4;
    else if (ends_ci(in, ".midi")) len -= 5;
    if (sz > 80)
        sz = 80;
    for (; len-- && n + 1 < sz; in++) {
        if (isalnum((unsigned char)*in))
            out[n++] = (char)tolower((unsigned char)*in);
        else if (n && out[n - 1] != '_')
            out[n++] = '_';
    }
    while (n && out[n - 1] == '_')
        n--;
    out[n] = 0;
    if (!n)
        snprintf(out, sz, "song");
}
/* Klipper: capitals and _, digits only at the end */
static int valid_macro(const char *m)
{
    const char *p = m;
    if (strlen(m) < 3 || strlen(m) > 40 || *m == '_')
        return 0;
    while (isupper((unsigned char)*p) || *p == '_')
        p++;
    if (p - m < 2)
        return 0;
    while (isdigit((unsigned char)*p))
        p++;
    return !*p;
}

static void defaults(song_t *s, const char *file)
{
    memset(s, 0, sizeof *s);
    snprintf(s->file, sizeof s->file, "%s", file);
    s->speed = 1;
    s->level = 80;
    s->transpose = 12;
}
static void fix_song(song_t *s)
{
    s->speed = clampd(s->speed, 0.1, 10);
    s->level = (int)clampd(s->level, 1, 100);
    s->transpose = (int)clampd(s->transpose, -48, 48);
    s->channel = (int)clampd(s->channel, 0, 16);
    if (s->event < 0 || s->event > 4)
        s->event = 0;
}
static int cmp_song(const void *a, const void *b) { return strcmp(((const song_t *)a)->file, ((const song_t *)b)->file); }

/* The files in the midi folder with their saved settings (songs.conf: file|macro|speed|level|transpose|channel|event) */
static songs_t *load_songs(void)
{
    songs_t *l = calloc(1, sizeof *l);
    char path[600], *d, *line, *save = NULL;
    struct dirent *e;
    DIR *dp;
    int i;
    if (!l)
        abort();
    if ((dp = opendir(g_midi))) {
        while ((e = readdir(dp)) && l->n < MAX_FILES)
            if (valid_file(e->d_name))
                defaults(&l->v[l->n++], e->d_name);
        closedir(dp);
    }
    qsort(l->v, (size_t)l->n, sizeof l->v[0], cmp_song);
    snprintf(path, sizeof path, "%s/songs.conf", g_data);
    if ((d = read_file(path, 256 * 1024, NULL))) {
        for (line = strtok_r(d, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            char *f[7];
            for (i = 0; i < 7 && line; i++)
                f[i] = strsep(&line, "|");
            if (i < 7)
                continue;
            for (i = 0; i < l->n; i++)
                if (!strcmp(l->v[i].file, f[0])) {
                    song_t *s = &l->v[i];
                    snprintf(s->macro, sizeof s->macro, "%s", valid_macro(f[1]) ? f[1] : "");
                    s->speed = j_num(f[2], 1);
                    s->level = atoi(f[3]);
                    s->transpose = atoi(f[4]);
                    s->channel = atoi(f[5]);
                    s->event = atoi(f[6]);
                    fix_song(s);
                }
        }
        free(d);
    }
    return l;
}
static int save_songs(const songs_t *l)
{
    char path[600];
    buf_t b = { 0 };
    int i, rc;
    b_str(&b, "");
    for (i = 0; i < l->n; i++) {
        const song_t *s = &l->v[i];
        b_fmt(&b, "%s|%s|%g|%d|%d|%d|%d\n", s->file, s->macro, s->speed, s->level, s->transpose, s->channel, s->event);
    }
    snprintf(path, sizeof path, "%s/songs.conf", g_data);
    rc = write_file(path, b.s, b.n);
    b_free(&b);
    return rc;
}

/* remote: the SBC's version, which asks http://remote to play */
static void c5_midi(buf_t *b, const song_t *s, const char *remote)
{
    if (remote) {
        b_fmt(b, "RUN_SHELL_COMMAND CMD=oc_midi PARAMS=\"http://%s/api/play?file=%s\"", remote, s->file);
        return;
    }
    b_fmt(b, "C5_MIDI FILE=\"%s\" SPEED=%g LEVEL=%d TRANSPOSE=%d CHANNEL=%d", s->file, s->speed, s->level, s->transpose,
          s->channel);
}

/* midi.cfg from the songs. rev: a number that changes with the content, to see if Klipper has loaded it. */
static void build_cfg(const songs_t *l, buf_t *b, unsigned *rev, const char *remote)
{
    buf_t c = { 0 };
    int i, k, watch = 0;
    unsigned h = 5381;
    size_t n;
    if (remote)
        b_fmt(&c, "# The songs are on the printer, and the printer plays them.\n[gcode_shell_command oc_midi]\n"
              "command: curl -s -S -m 8 -X POST -H X-OC-Midi:1 -d x\ntimeout: 10\nverbose: False\n\n"
              "[gcode_macro MIDI_STOP]\ndescription: MIDI: stop\ngcode:\n"
              "    RUN_SHELL_COMMAND CMD=oc_midi PARAMS=\"http://%s/api/stop\"\n", remote);
    else
        b_fmt(&c, "[creator5_midi]\nlevel: 80\nfolder: %s\n\n[gcode_macro MIDI_STOP]\ndescription: MIDI: stop\ngcode:\n"
              "    C5_MIDI_STOP\n", g_midi);
    for (i = 0; i < l->n; i++)
        if (l->v[i].macro[0]) {
            b_fmt(&c, "\n[gcode_macro %s]\ndescription: MIDI: %s\ngcode:\n    ", l->v[i].macro, l->v[i].file);
            c5_midi(&c, &l->v[i], remote);
            b_str(&c, "\n");
        }
    for (i = 0; i < l->n; i++)
        if (l->v[i].event == 4) {
            b_str(&c, "\n# Klipper started\n[delayed_gcode _OC_MIDI_START]\ninitial_duration: 8\ngcode:\n    ");
            c5_midi(&c, &l->v[i], remote);
            b_str(&c, "\n");
            break;
        }
    for (k = 1; k <= 3; k++)
        for (i = 0; i < l->n; i++)
            watch |= l->v[i].event == k;
    if (watch) {
        b_str(&c, "\n# Songs that start when a print ends. The timer is set again before playing: a missing file\n"
                  "# must not stop it.\n[delayed_gcode _OC_MIDI_WATCH]\ninitial_duration: 5\ngcode:\n"
                  "    {% set now = printer.print_stats.state %}\n"
                  "    {% set last = printer['gcode_macro _OC_MIDI'].last %}\n"
                  "    UPDATE_DELAYED_GCODE ID=_OC_MIDI_WATCH DURATION=3\n"
                  "    {% if now != last %}\n"
                  "        SET_GCODE_VARIABLE MACRO=_OC_MIDI VARIABLE=last VALUE=\"'{now}'\"\n");
        for (k = 1; k <= 3; k++)
            for (i = 0; i < l->n; i++)
                if (l->v[i].event == k) {
                    b_fmt(&c, "        {%% if now == '%s' and last in ['printing', 'paused'] %%}\n            ", EVENTS[k]);
                    c5_midi(&c, &l->v[i], remote);
                    b_str(&c, "\n        {% endif %}\n");
                    break;
                }
        b_str(&c, "    {% endif %}\n");
    }
    for (n = 0; n < c.n; n++)
        h = h * 33 + (unsigned char)c.s[n];
    h %= 1000000000;
    b_str(b, "# Written by the oc-midi plugin: change it from its page, edits here are replaced.\n"
             "# Loaded by the API Server (printer) or the Mode Monitor (SBC); removed when the plugin is uninstalled.\n\n");
    b_fmt(b, "[gcode_macro _OC_MIDI]\nvariable_rev: %u\nvariable_last: ''\ngcode:\n    M400\n\n", h);
    b_add(b, c.s, c.n);
    b_free(&c);
    *rev = h;
}
/* ---- install / uninstall ----------------------------------------------------------------- */

/* Is this line [include name]? */
static int is_include(const char *l, const char *name)
{
    size_t n = strlen(name);
    while (*l == ' ' || *l == '\t')
        l++;
    if (*l++ != '[')
        return 0;
    while (*l == ' ')
        l++;
    if (strncmp(l, "include", 7) || (l[7] != ' ' && l[7] != '\t'))
        return 0;
    for (l += 7; *l == ' ' || *l == '\t'; l++)
        ;
    if (!strncmp(l, "./", 2))
        l += 2;
    if (strncmp(l, name, n))
        return 0;
    for (l += n; *l == ' '; l++)
        ;
    return *l == ']';
}
static int has_include(const char *txt, const char *name)
{
    const char *l = txt;
    while (l && *l) {
        if (is_include(l, name))
            return 1;
        l = strchr(l, '\n');
        if (l)
            l++;
    }
    return 0;
}
static int backup_write(const char *path, const char *old, const char *d, size_t n)
{
    char bak[640];
    struct stat st;
    int rc;
    snprintf(bak, sizeof bak, "%s.bak-oc-midi", path);
    if (old && write_file(bak, old, strlen(old)))
        return -1;
    rc = stat(path, &st);
    if (write_file(path, d, n))
        return -1;
    if (!rc) {
        if (chmod(path, st.st_mode & 07777) || chown(path, st.st_uid, st.st_gid))
            logmsg("WARNING: owner of %s not kept", path);
    }
    return 0;
}
/* d with [include name] added at the end, but before the SAVE_CONFIG block, which must stay last.
 * d NULL: a new file that starts with head. */
static void with_include(const char *d, const char *name, const char *head, buf_t *b)
{
    const char *at;
    size_t pos = 0;
    if (d) {
        at = !strncmp(d, "#*#", 3) ? d : strstr(d, "\n#*#");
        pos = at ? (size_t)(at - d) + (at != d) : strlen(d);
        b_add(b, d, pos);
        while (b->n && isspace((unsigned char)b->s[b->n - 1]))
            b->n--;
        if (b->n)
            b_str(b, "\n\n");
    } else
        b_str(b, head);
    b_fmt(b, "[include %s]\n", name);
    if (d && d[pos]) {
        b_str(b, "\n");
        b_str(b, d + pos);
    }
}
static void without_include(const char *d, const char *name, buf_t *b)
{
    const char *l, *e;
    b_str(b, "");
    for (l = d; *l; l = e) {
        e = strchr(l, '\n');
        e = e ? e + 1 : l + strlen(l);
        if (!is_include(l, name))
            b_add(b, l, (size_t)(e - l));
    }
}
#define MY_HEAD "# Your own Klipper settings: OpenCreator updates don't touch this file.\n\n"

static int add_include(const char *file, const char *name, const char *head)
{
    char path[600], *d;
    buf_t b = { 0 };
    int rc;
    snprintf(path, sizeof path, "%s/%s", g_cfg, file);
    d = read_file(path, MAX_CFG, NULL);
    if (!d && access(path, F_OK) == 0) {
        logmsg("ERROR: cannot read %s", path);
        return -1;
    }
    if (d && has_include(d, name)) {
        logmsg("%s: [include %s] already there", file, name);
        free(d);
        return 0;
    }
    with_include(d, name, head, &b);
    rc = backup_write(path, d, b.s, b.n);
    logmsg(rc ? "ERROR: cannot write %s (%s)" : "%s: added [include %s]", file, rc ? strerror(errno) : name);
    free(d);
    b_free(&b);
    return rc;
}
static int del_include(const char *file, const char *name)
{
    char path[600], *d;
    buf_t b = { 0 };
    int rc = 0;
    snprintf(path, sizeof path, "%s/%s", g_cfg, file);
    if (!(d = read_file(path, MAX_CFG, NULL)))
        return access(path, F_OK) == 0 ? -1 : 0;
    if (has_include(d, name)) {
        without_include(d, name, &b);
        rc = backup_write(path, d, b.s, b.n);
        logmsg(rc ? "ERROR: cannot write %s (%s)" : "%s: removed [include %s]", file, rc ? strerror(errno) : name);
        b_free(&b);
    }
    free(d);
    return rc;
}

/* Where our Klipper config goes. The API Server (printer) and the Mode Monitor (SBC) load a folder of Klipper's config, with a
 * file by their own name in it as a sign; ours goes there, away as soon as they are. With an old version of them: midi.cfg,
 * included from my-printer.cfg, as before. */
#define OLD_CFG "midi.cfg"
#define SOC_SIGN "api-server/api-server.cfg"
#define SOC_CFG "api-server/oc-midi.cfg"
#define SBC_SIGN "mode-monitor/mode-monitor.cfg"
#define SBC_CFG "mode-monitor/oc-midi.cfg"

static int in_cfg(const char *file)
{
    char path[600];
    snprintf(path, sizeof path, "%s/%s", g_cfg, file);
    return access(path, F_OK) == 0;
}
static const char *own_cfg(void) { return in_cfg(SOC_SIGN) ? SOC_CFG : OLD_CFG; }

static int remove_old(void)
{
    char path[600];
    if (!in_cfg(OLD_CFG))
        return 0;
    if (del_include("my-printer.cfg", OLD_CFG) || del_include("printer.cfg", OLD_CFG)) {
        logmsg("ERROR: include not removed, midi.cfg kept");
        return -1;
    }
    snprintf(path, sizeof path, "%s/" OLD_CFG, g_cfg);
    if (!unlink(path))
        logmsg("midi.cfg removed");
    return 0;
}

/* First the new file, then the old one away: Klipper refuses an include without its file */
static int write_cfg(const songs_t *l)
{
    const char *name = own_cfg();
    char path[600], *old;
    buf_t b = { 0 };
    unsigned rev;
    int rc = 0;
    build_cfg(l, &b, &rev, NULL);
    snprintf(path, sizeof path, "%s/%s", g_cfg, name);
    old = read_file(path, MAX_CFG, NULL);
    if (!old || strcmp(old, b.s)) {
        rc = write_file(path, b.s, b.n);
        if (!rc && !old)
            logmsg("%s: written", name);
    }
    free(old);
    b_free(&b);
    if (!rc && strcmp(name, OLD_CFG))
        rc = remove_old();
    return rc;
}

/* The included songs of 1.0.0: too many voices for a buzzer. Replaced where nobody changed them. */
static const uint32_t OLD_SONGS[] = {
    0x524a3db6, 0xd3f02ab2, 0xd8f7e2c1, 0x92b8f42b, 0xa8a759d1, 0xfb9d1256,
    0x1cf4893e, 0x638eb9fc, 0xaeba6223, 0x8494ee5c, 0x792fca98, 0x66be5a5e
};
static int is_old_song(const char *path)
{
    size_t n, i;
    uint32_t h = 5381;
    char *d = read_file(path, MAX_MIDI, &n);
    if (!d)
        return 0;
    for (i = 0; i < n; i++)
        h = h * 33 + (uint8_t)d[i];
    free(d);
    for (i = 0; i < sizeof OLD_SONGS / sizeof *OLD_SONGS; i++)
        if (OLD_SONGS[i] == h)
            return 1;
    return 0;
}

/* Copies the included songs to the midi folder, each one only once: deleted ones don't come back */
static void seed(void)
{
    char dir[600], list[600], line[120];
    struct dirent *e;
    buf_t b = { 0 };
    size_t was;
    char *done;
    DIR *dp;
    snprintf(list, sizeof list, "%s/included.txt", g_data);
    b_str(&b, "\n");
    if ((done = read_file(list, 65536, NULL)))
        b_str(&b, done);
    free(done);
    was = b.n;
    snprintf(dir, sizeof dir, "%s/midi", g_dir);
    if ((dp = opendir(dir))) {
        while ((e = readdir(dp))) {
            char from[900], to[900], *d;
            size_t len;
            if (!valid_file(e->d_name))
                continue;
            snprintf(line, sizeof line, "\n%s\n", e->d_name);
            snprintf(from, sizeof from, "%s/%s", dir, e->d_name);
            snprintf(to, sizeof to, "%s/%s", g_midi, e->d_name);
            if (strstr(b.s, line) && !is_old_song(to))
                continue;
            if (access(to, F_OK) || is_old_song(to)) {
                d = read_file(from, MAX_MIDI, &len);
                if (!d || write_file(to, d, len)) {
                    logmsg("WARNING: cannot copy %s", to);
                    free(d);
                    continue;
                }
                free(d);
            }
            if (!strstr(b.s, line))
                b_str(&b, line + 1);
        }
        closedir(dp);
    }
    if (b.n != was)
        write_file(list, b.s + 1, b.n - 1);
    b_free(&b);
}

static int do_install(void)
{
    songs_t *l;
    char path[600];
    int rc;
    snprintf(path, sizeof path, "%s/printer.cfg", g_cfg);
    if (access(path, R_OK)) {
        logmsg("ERROR: %s not found", path);
        return 1;
    }
    seed();
    l = load_songs();
    rc = write_cfg(l);      /* first the file, then its include: Klipper refuses an include without a file */
    free(l);
    if (rc) {
        logmsg("ERROR: cannot write %s", own_cfg());
        return 1;
    }
    if (!strcmp(own_cfg(), SOC_CFG))
        return 0;
    if (add_include("my-printer.cfg", "midi.cfg", MY_HEAD) ||
        add_include("printer.cfg", "my-printer.cfg", ""))
        return 1;
    return 0;
}
static int do_uninstall(void)
{
    char path[600];
    snprintf(path, sizeof path, "%s/" SOC_CFG, g_cfg);
    if (!unlink(path))
        logmsg(SOC_CFG " removed");
    return remove_old() ? 1 : 0;
}

/* ---- Moonraker ---------------------------------------------------------------------------- */

static int is_tunneled(void)
{
    const char *m = getenv("OC_MIDI_TUNNEL_MARK");
    return access(m ? m : TUNNEL_MARK, X_OK) == 0;
}
/* tunneled: the SBC's Moonraker, as oc-plugin found it; "" if unknown */
static char g_url[128];     /* uninstall: the SBC where the macros are */
static const char *moon_url_in(char *url, size_t sz)
{
    const char *env = getenv("OC_MOONRAKER_URL"), *f = getenv("OC_MIDI_URL_FILE");
    char *d;
    if (g_url[0])
        return g_url;
    if (!is_tunneled())
        return env && strstr(env, "127.0.0.1") ? env : SOC_MOON;
    if ((d = read_file(f ? f : URL_FILE, 1024, NULL))) {
        snprintf(url, sz, "%.*s", (int)strcspn(d, "\r\n"), d);
        free(d);
        if (url[0])
            return url;
    }
    return env && *env && !strstr(env, "//127.0.0.1") ? env : "";
}
static const char *moon_url(void)
{
    static char url[128];
    return moon_url_in(url, sizeof url);
}
/* For screen.c: called from its threads too, so nothing shared here */
int midi_moonraker(char *out, size_t sz)
{
    char url[128];
    snprintf(out, sz, "%s", moon_url_in(url, sizeof url));
    return *out ? 0 : -1;
}
static const char *g_ctype = "application/json", *g_get = "GET";    /* for the next request */

/* Returns the HTTP status, or 0 with a message in err. body is allocated (may be NULL). */
static int moon(const char *path, const char *json, int timeout_s, char **body, char *err, size_t esz)
{
    char host[64];
    const char *u = moon_url(), *h;
    struct sockaddr_in a;
    struct timeval tv = { 5, 0 };
    buf_t rq = { 0 }, rs = { 0 };
    int fd, port = 7125, code = 0;
    size_t hl, need = 0, hdr = 0;
    double end = mono() + timeout_s;
    char tmp[4096];

    if (body)
        *body = NULL;
    if (!*u) {
        snprintf(err, esz, "SBC address unknown: run oc-plugin moonraker --find");
        return 0;
    }
    h = strstr(u, "://");
    h = h ? h + 3 : u;
    hl = strcspn(h, ":/");
    snprintf(host, sizeof host, "%.*s", (int)(hl < sizeof host ? hl : sizeof host - 1), h);
    if (h[hl] == ':')
        port = atoi(h + hl + 1);
    if (!strcmp(host, "localhost"))
        strcpy(host, "127.0.0.1");
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &a.sin_addr) != 1) {
        snprintf(err, esz, "Moonraker address must be an IP: %s", host);
        return 0;
    }
    fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        snprintf(err, esz, "socket: %s", strerror(errno));
        return 0;
    }
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);    /* also limits connect() */
    if (connect(fd, (struct sockaddr *)&a, sizeof a)) {
        snprintf(err, esz, "Moonraker not reachable at %s:%d", host, port);
        close(fd);
        return 0;
    }
    {   /* our address as the SBC sees it, for its macros */
        struct sockaddr_in me;
        socklen_t l = sizeof me;
        if (!getsockname(fd, (struct sockaddr *)&me, &l))
            inet_ntop(AF_INET, &me.sin_addr, g_local_ip, sizeof g_local_ip);
    }
    b_fmt(&rq, "%s %s HTTP/1.1\r\nHost: %s:%d\r\nConnection: close\r\n", json ? "POST" : g_get, path, host, port);
    if (g_apikey[0])
        b_fmt(&rq, "X-Api-Key: %s\r\n", g_apikey);
    if (json)
        b_fmt(&rq, "Content-Type: %s\r\nContent-Length: %zu\r\n", g_ctype, strlen(json));
    b_str(&rq, "\r\n");
    if (json)
        b_str(&rq, json);
    for (hl = 0; hl < rq.n;) {
        ssize_t w = send(fd, rq.s + hl, rq.n - hl, MSG_NOSIGNAL);
        if (w <= 0)
            break;
        hl += (size_t)w;
    }
    b_free(&rq);
    while (rs.n < MAX_REPLY) {
        struct pollfd pf = { fd, POLLIN, 0 };
        double left = end - mono();
        ssize_t r;
        int pr;
        if (left <= 0)
            break;
        pr = poll(&pf, 1, left > 1 ? 1000 : (int)(left * 1000) + 1);
        if (pr <= 0)
            continue;
        r = recv(fd, tmp, sizeof tmp, 0);
        if (r <= 0)
            break;
        b_add(&rs, tmp, (size_t)r);
        if (!hdr) {
            char *e = strstr(rs.s, "\r\n\r\n"), *c;
            if (e) {
                hdr = (size_t)(e - rs.s) + 4;
                c = strcasestr(rs.s, "\r\ncontent-length:");
                if (c && c < e)
                    need = hdr + strtoul(c + 17, NULL, 10);
            }
        }
        if (need && rs.n >= need)
            break;
    }
    close(fd);
    if (hdr)
        sscanf(rs.s, "HTTP/%*s %d", &code);
    if (!code)
        snprintf(err, esz, "no answer from Moonraker in %d s", timeout_s);
    else if (code != 200) {
        char m[160];
        j_str(j_get(j_get(rs.s + hdr, "error"), "message"), m, sizeof m);
        snprintf(err, esz, "%s (HTTP %d)", m[0] ? m : "Moonraker error", code);
    } else if (body) {
        memmove(rs.s, rs.s + hdr, rs.n - hdr + 1);
        *body = rs.s;
        return code;
    }
    b_free(&rs);
    return code;
}

static int gcode(const char *script, int timeout_s, char *err, size_t esz)
{
    buf_t b = { 0 };
    int code;
    b_str(&b, "{\"script\":");
    b_json(&b, script);
    b_str(&b, "}");
    code = moon("/printer/gcode/script", b.s, timeout_s, NULL, err, esz);
    b_free(&b);
    return code == 200;
}

/* ---- HTTP server ---------------------------------------------------------------------- */

typedef struct { char method[8], path[128], query[1024], *body; size_t len; int own; } req_t;

static void send_all(int fd, const char *d, size_t n)
{
    while (n) {
        ssize_t w = send(fd, d, n, MSG_NOSIGNAL);
        if (w <= 0)
            return;
        d += w;
        n -= (size_t)w;
    }
}
static void respond(int fd, int code, const char *type, const char *extra, const char *d, size_t n)
{
    char h[512];
    int k = snprintf(h, sizeof h, "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n%s"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n", code, code == 200 ? "OK" : "Error",
                     type, n, extra);
    send_all(fd, h, (size_t)k);
    send_all(fd, d, n);
}
static void respond_buf(int fd, buf_t *b)
{
    respond(fd, 200, "application/json", "", b->s, b->n);
    b_free(b);
}
static void respond_err(int fd, int code, const char *msg)
{
    buf_t b = { 0 };
    b_str(&b, "{\"ok\":false,\"error\":");
    b_json(&b, msg);
    b_str(&b, "}");
    respond(fd, code, "application/json", "", b.s, b.n);
    b_free(&b);
}
static void respond_ok(int fd) { respond(fd, 200, "application/json", "", "{\"ok\":true}", 11); }

static int hexval(int c)
{
    return isdigit(c) ? c - '0' : isxdigit(c) ? tolower(c) - 'a' + 10 : -1;
}
static int param(const char *q, const char *key, char *out, size_t sz)
{
    size_t k = strlen(key), n = 0;
    out[0] = 0;
    while (q && *q) {
        if (!strncmp(q, key, k) && q[k] == '=') {
            for (q += k + 1; *q && *q != '&' && n + 1 < sz; q++) {
                int c = (unsigned char)*q;
                if (c == '+')
                    c = ' ';
                else if (c == '%' && hexval((unsigned char)q[1]) >= 0 && hexval((unsigned char)q[2]) >= 0) {
                    c = hexval((unsigned char)q[1]) * 16 + hexval((unsigned char)q[2]);
                    q += 2;
                }
                if (c >= 32)
                    out[n++] = (char)c;
            }
            out[n] = 0;
            return 1;
        }
        q = strchr(q, '&');
        if (q)
            q++;
    }
    return 0;
}

static int read_request(int fd, req_t *r)
{
    char *h = malloc(MAX_HEADER + 1), *e = NULL, *q, *c;
    size_t n = 0, have, want = 0;
    double end = mono() + 15;
    int rc = -1;
    memset(r, 0, sizeof *r);
    if (!h)
        return -1;
    while (n < MAX_HEADER && mono() < end) {
        ssize_t k = recv(fd, h + n, MAX_HEADER - n, 0);
        if (k <= 0)
            goto out;
        n += (size_t)k;
        h[n] = 0;
        if ((e = strstr(h, "\r\n\r\n")))
            break;
    }
    if (!e)
        goto out;
    e += 4;
    have = n - (size_t)(e - h);
    if ((c = strcasestr(h, "\r\ncontent-length:")) && c < e)
        want = strtoul(c + 17, NULL, 10);
    /* only this page sends X-OC-Midi: other web sites can't start the motors from a browser */
    c = strcasestr(h, "\r\nx-oc-midi:");
    r->own = c && c < e;
    if (want > MAX_BODY) {
        rc = -2;
        goto out;
    }
    if (!(r->body = malloc(want + 1)))
        goto out;
    if (have > want)
        have = want;
    memcpy(r->body, e, have);
    while (have < want && mono() < end) {
        ssize_t k = recv(fd, r->body + have, want - have, 0);
        if (k <= 0)
            goto out;
        have += (size_t)k;
    }
    if (have < want)
        goto out;
    r->body[want] = 0;
    r->len = want;
    {
        char url[1200];
        if (sscanf(h, "%7s %1199s", r->method, url) != 2)
            goto out;
        if ((q = strchr(url, '?'))) {
            *q++ = 0;
            snprintf(r->query, sizeof r->query, "%s", q);
        }
        snprintf(r->path, sizeof r->path, "%s", url);
    }
    rc = 0;
out:
    free(h);
    if (rc) {
        free(r->body);
        r->body = NULL;
    }
    return rc;
}

/* ---- mDNS: one query, answered straight to us (RFC 6762 6.7) --------------------------------- */

static size_t skip_name(const uint8_t *r, size_t o, size_t n)
{
    while (o < n) {
        if (!r[o])
            return o + 1;
        if ((r[o] & 0xc0) == 0xc0)
            return o + 2;
        o += (size_t)r[o] + 1;
    }
    return n;
}
static int mdns_resolve(const char *name, char *out, size_t sz, double timeout)
{
    if (oc_peer_known(name, out, sz) == 0)
        return 0;
    uint8_t q[300] = { 0 }, a[1500];
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(5353) };
    struct timeval tv = { 0, 200000 };
    double end = mono() + timeout;
    size_t n = 12, o;
    int s, i, k;
    q[5] = 1;
    while (*name) {
        size_t l = strcspn(name, ".");
        if (!l || l > 63 || n + l + 6 > sizeof q)
            return -1;
        q[n++] = (uint8_t)l;
        memcpy(q + n, name, l);
        n += l;
        name += l + (name[l] == '.');
    }
    n++;
    q[n + 1] = q[n + 3] = 1;        /* A, IN */
    n += 4;
    if ((s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0)) < 0)
        return -1;
    inet_pton(AF_INET, "224.0.0.251", &to.sin_addr);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    for (k = 0; mono() < end; k++) {
        ssize_t got;
        if (k % 5 == 0 && sendto(s, q, n, 0, (struct sockaddr *)&to, sizeof to) < 0)
            break;
        if ((got = recv(s, a, sizeof a, 0)) < 12)
            continue;
        o = 12;
        for (i = 0; i < (a[4] << 8 | a[5]); i++)
            o = skip_name(a, o, (size_t)got) + 4;
        for (i = 0; i < (a[6] << 8 | a[7]); i++) {
            size_t len;
            o = skip_name(a, o, (size_t)got);
            if (o + 10 > (size_t)got)
                break;
            len = (size_t)(a[o + 8] << 8 | a[o + 9]);
            if (o + 10 + len > (size_t)got)
                break;
            if (a[o] == 0 && a[o + 1] == 1 && len == 4) {
                inet_ntop(AF_INET, a + o + 10, out, (socklen_t)sz);
                close(s);
                return 0;
            }
            o += 10 + len;
        }
    }
    close(s);
    return -1;
}

/* ---- the SBC's config, through its Moonraker ------------------------------------------------ */

static void sbc_mark(char *out, size_t sz) { snprintf(out, sz, "%s/sbc.txt", g_data); }

/* 1 = read (allocated), 0 = no such file, -1 = error */
static int sbc_get(const char *file, char **txt, char *err, size_t esz)
{
    char path[160];
    int code;
    snprintf(path, sizeof path, "/server/files/config/%s", file);
    code = moon(path, NULL, 15, txt, err, esz);
    return code == 200 && *txt ? 1 : code == 404 ? 0 : -1;
}
static int sbc_put(const char *file, const char *txt, char *err, size_t esz)
{
    static const char *B = "ocMidiBoundary7d1f3a";
    const char *base = strrchr(file, '/');
    char ct[80], path[160], *back = NULL;
    buf_t b = { 0 };
    int code, same;
    b_fmt(&b, "--%s\r\nContent-Disposition: form-data; name=\"root\"\r\n\r\nconfig\r\n", B);
    if (base)
        b_fmt(&b, "--%s\r\nContent-Disposition: form-data; name=\"path\"\r\n\r\n%.*s\r\n", B, (int)(base - file), file);
    b_fmt(&b, "--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"%s\"\r\n"
          "Content-Type: application/octet-stream\r\n\r\n", B, base ? base + 1 : file);
    b_str(&b, txt);
    b_fmt(&b, "\r\n--%s--\r\n", B);
    snprintf(ct, sizeof ct, "multipart/form-data; boundary=%s", B);
    g_ctype = ct;
    code = moon("/server/files/upload", b.s, 20, NULL, err, esz);
    g_ctype = "application/json";
    b_free(&b);
    if (code != 200 && code != 201)
        return -1;
    snprintf(path, sizeof path, "/server/files/config/%s", file);       /* read it back */
    same = moon(path, NULL, 15, &back, err, esz) == 200 && back && !strcmp(back, txt);
    free(back);
    if (!same)
        snprintf(err, esz, "%s not saved correctly on the SBC", file);
    return same ? 0 : -1;
}
static int sbc_include(const char *file, const char *name, const char *head, char *err, size_t esz)
{
    char bak[80], *d = NULL;
    buf_t b = { 0 };
    int rc = sbc_get(file, &d, err, esz);
    if (rc < 0)
        return -1;
    if (rc && has_include(d, name)) {
        free(d);
        return 0;
    }
    snprintf(bak, sizeof bak, "%s.bak-oc-midi", file);
    with_include(rc ? d : NULL, name, head, &b);
    rc = (rc && sbc_put(bak, d, err, esz)) || sbc_put(file, b.s, err, esz) ? -1 : 0;
    if (!rc)
        logmsg("SBC %s: added [include %s]", file, name);
    free(d);
    b_free(&b);
    return rc;
}
static void remote_addr(char *out, size_t sz)
{
    const char *t = getenv("OC_MIDI_TEST_IP");
    snprintf(out, sz, "%s:%d", t ? t : g_local_ip, g_port);
}

/* 1 = midi.cfg and its include are not on the SBC (any more), -1 = error */
static int sbc_remove_old(char *err, size_t esz)
{
    char *txt = NULL;
    buf_t b = { 0 };
    int rc = sbc_get("my-printer.cfg", &txt, err, esz), code;
    if (rc == 1 && has_include(txt, OLD_CFG)) {
        without_include(txt, OLD_CFG, &b);
        rc = sbc_put("my-printer.cfg.bak-oc-midi", txt, err, esz) || sbc_put("my-printer.cfg", b.s, err, esz) ? -1 : 1;
        b_free(&b);
    }
    free(txt);
    if (rc < 0)
        return -1;
    g_get = "DELETE";
    code = moon("/server/files/config/" OLD_CFG, NULL, 15, NULL, err, esz);
    g_get = "GET";
    err[0] = 0;
    if (code == 200)
        logmsg("SBC: midi.cfg removed");
    return 1;
}

/* Our config on the SBC. First the file: Klipper refuses an include without it. */
static int sbc_sync(const songs_t *l, char *err, size_t esz)
{
    char addr[80], mark[600], *old = NULL;
    const char *name;
    buf_t b = { 0 };
    unsigned rev;
    int rc = sbc_get(SBC_SIGN, &old, err, esz);      /* also finds our own address */
    if (rc < 0)
        return -1;
    free(old);
    old = NULL;
    name = rc ? SBC_CFG : OLD_CFG;
    if (sbc_get(name, &old, err, esz) < 0)
        return -1;
    remote_addr(addr, sizeof addr);
    build_cfg(l, &b, &rev, addr);
    rc = !old || strcmp(old, b.s) ? sbc_put(name, b.s, err, esz) : 0;
    free(old);
    old = NULL;
    b_free(&b);
    if (rc)
        return -1;
    if (!strcmp(name, SBC_CFG)) {
        if ((rc = sbc_get(OLD_CFG, &old, err, esz)) < 0)
            return -1;
        free(old);
        if (rc && sbc_remove_old(err, esz) < 0)
            return -1;
    } else {
        if (sbc_include("my-printer.cfg", OLD_CFG, MY_HEAD, err, esz))
            return -1;
        if ((rc = sbc_get("printer.cfg", &old, err, esz)) != 1) {
            if (!rc)
                snprintf(err, esz, "no printer.cfg on the SBC");
            return -1;
        }
        free(old);
        if (sbc_include("printer.cfg", "my-printer.cfg", "", err, esz))
            return -1;
    }
    err[0] = 0;
    sbc_mark(mark, sizeof mark);
    write_file(mark, moon_url(), strlen(moon_url()));
    return 0;
}

/* The SBC is linked once (install.sh, or the button on the page in tunneled mode); from then on every change is
 * written there too, in both modes, by a child process: an SBC that is off must not slow the page down. */
static int linked(char *url, size_t sz)
{
    char mark[600], *d;
    sbc_mark(mark, sizeof mark);
    if (!(d = read_file(mark, 200, NULL)))
        return 0;
    snprintf(url, sz, "%.*s", (int)strcspn(d, "\r\n"), d);
    free(d);
    return url[0] != 0;
}
static void sync_file(const char *name, char *out, size_t sz) { snprintf(out, sz, "%s/%s", g_data, name); }
static void sync_later(double s)
{
    char f[600], url[128];
    if (!linked(url, sizeof url))
        return;
    sync_file("sbc.pending", f, sizeof f);
    write_file(f, "1", 1);
    g_sync_at = mono() + s;
}
static void sync_run(void)
{
    char pend[600], ferr[600], err[200] = "";
    songs_t *l;
    int st;
    if (g_sync && waitpid(g_sync, &st, WNOHANG) == g_sync) {
        g_sync = 0;
        if ((!WIFEXITED(st) || WEXITSTATUS(st)) && !g_sync_at)
            g_sync_at = mono() + 60;
    }
    if (g_sync || !g_sync_at || mono() < g_sync_at)
        return;
    g_sync_at = 0;
    fflush(stdout);
    g_sync = fork();
    if (g_sync) {
        if (g_sync < 0)
            g_sync = 0;
        return;
    }
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    signal(SIGTERM, SIG_DFL);
    close(g_srv);
    sync_file("sbc.pending", pend, sizeof pend);
    sync_file("sbc.err", ferr, sizeof ferr);
    if (!linked(g_url, sizeof g_url))
        _exit(0);
    l = load_songs();
    st = sbc_sync(l, err, sizeof err);
    if (st)
        write_file(ferr, err, strlen(err));
    else {
        unlink(ferr);
        unlink(pend);
    }
    fflush(stdout);
    _exit(st ? 1 : 0);
}
static int do_link(const char *ip)
{
    char mark[600], err[200] = "";
    struct in_addr a;
    songs_t *l;
    int rc;
    if (inet_pton(AF_INET, ip, &a) != 1) {
        logmsg("ERROR: not an IP address: %s", ip);
        return 1;
    }
    snprintf(g_url, sizeof g_url, "http://%s:%s", ip, getenv("OC_MIDI_SBC_PORT") ? getenv("OC_MIDI_SBC_PORT") : "7125");
    sbc_mark(mark, sizeof mark);
    if (write_file(mark, g_url, strlen(g_url)))
        return 1;
    l = load_songs();
    rc = sbc_sync(l, err, sizeof err);
    free(l);
    if (rc)
        logmsg("WARNING: the SBC's Moonraker (%s): %s. The plugin keeps trying", g_url, err);
    else
        logmsg("SBC linked (%s): its macros follow every change", g_url);
    if (rc) {
        sync_file("sbc.pending", mark, sizeof mark);
        write_file(mark, "1", 1);
    }
    return 0;
}

static void sbc_remove(void)
{
    char mark[600], err[200] = "", *d;
    sbc_mark(mark, sizeof mark);
    if (!(d = read_file(mark, 200, NULL)))
        return;
    snprintf(g_url, sizeof g_url, "%s", d);
    free(d);
    if (sbc_remove_old(err, sizeof err) > 0) {
        g_get = "DELETE";
        moon("/server/files/config/" SBC_CFG, NULL, 15, NULL, err, sizeof err);
        g_get = "GET";
        unlink(mark);
        logmsg("SBC %s: the macros are removed; restart its Klipper", g_url);
    } else
        logmsg("WARNING: SBC %s: %s. Take [include midi.cfg] out of its my-printer.cfg by hand, and delete " SBC_CFG, g_url, err);
}

/* For screen.c: the names of the files, one per line */
char *midi_files(void)
{
    songs_t *l = load_songs();
    buf_t b = { 0 };
    int i;
    b_str(&b, "");
    for (i = 0; i < l->n; i++)
        b_fmt(&b, "%s\n", l->v[i].file);
    free(l);
    return b.s;
}

static song_t *find_song(songs_t *l, const char *file)
{
    int i;
    for (i = 0; i < l->n; i++)
        if (!strcmp(l->v[i].file, file))
            return &l->v[i];
    return NULL;
}

/* Klipper's side: what plays now, and whether it has loaded the present midi.cfg */
static void h_state(int fd)
{
    char err[200] = "", playing[100] = "", print[24] = "", addr[80], mark[600], *js = NULL;
    int loaded = 0, module = 0, tun = is_tunneled(), installed = 1;
    unsigned rev;
    buf_t b = { 0 }, c = { 0 };
    songs_t *l;
    reap();
    if (moon("/printer/objects/query?print_stats=state&creator5_midi=playing&gcode_macro%20_OC_MIDI=rev", NULL, 5, &js, err,
             sizeof err) == 200) {
        const char *st = j_get(j_get(js, "result"), "status"), *m = j_get(st, "creator5_midi");
        j_str(j_get(j_get(st, "print_stats"), "state"), print, sizeof print);
        module = tun || (m && j_get(m, "playing"));
        if (!tun)
            j_str(j_get(m, "playing"), playing, sizeof playing);
        l = load_songs();
        remote_addr(addr, sizeof addr);
        build_cfg(l, &c, &rev, tun ? addr : NULL);
        free(l);
        b_free(&c);
        loaded = j_num(j_get(j_get(st, "gcode_macro _OC_MIDI"), "rev"), -1) == rev;
    }
    free(js);
    if (tun) {
        snprintf(playing, sizeof playing, "%s", g_playing);
        sbc_mark(mark, sizeof mark);
        installed = access(mark, F_OK) == 0;
    }
    if (!err[0] && g_playerr[0])
        snprintf(err, sizeof err, "%s", g_playerr);
    b_fmt(&b, "{\"ok\":true,\"version\":\"" VERSION "\",\"mode\":\"%s\",\"installed\":%s,\"module\":%s,\"loaded\":%s,\"playing\":",
          tun ? "tunneled" : "soc", installed ? "true" : "false", module ? "true" : "false", loaded ? "true" : "false");
    b_json(&b, playing);
    b_str(&b, ",\"print\":");
    b_json(&b, print);
    b_str(&b, ",\"error\":");
    b_json(&b, err);
    if (linked(mark, sizeof mark)) {
        char f[600], *e;
        b_str(&b, ",\"sbc\":");
        b_json(&b, mark);
        sync_file("sbc.pending", f, sizeof f);
        b_fmt(&b, ",\"synced\":%s", access(f, F_OK) ? "true" : "false");
        sync_file("sbc.err", f, sizeof f);
        if ((e = read_file(f, 300, NULL))) {
            b_str(&b, ",\"sbcerr\":");
            b_json(&b, e);
            free(e);
        }
    }
    b_str(&b, "}");
    respond_buf(fd, &b);
}

static void h_songs(int fd)
{
    songs_t *l = load_songs();
    buf_t b = { 0 };
    struct dirent *e;
    DIR *dp;
    int i, n = 0;
    b_str(&b, "{\"ok\":true,\"folder\":");
    b_json(&b, g_midi);
    b_str(&b, ",\"songs\":[");
    for (i = 0; i < l->n; i++) {
        const song_t *s = &l->v[i];
        char path[700], err[80] = "", *d;
        double ms = 0;
        size_t len = 0;
        int notes = -1;
        snprintf(path, sizeof path, "%s/%s", g_midi, s->file);
        if ((d = read_file(path, MAX_MIDI, &len)))
            notes = midi_info((uint8_t *)d, len, &ms, err, sizeof err);
        else
            snprintf(err, sizeof err, "cannot read");
        free(d);
        b_fmt(&b, "%s{\"file\":\"%s\",\"macro\":\"%s\",\"speed\":%g,\"level\":%d,\"transpose\":%d,\"channel\":%d,", n++ ? "," : "",
              s->file, s->macro, s->speed, s->level, s->transpose, s->channel);
        b_fmt(&b, "\"event\":\"%s\",\"notes\":%d,\"sec\":%.1f,\"error\":\"%s\"}", EVENTS[s->event], notes, ms / 1000, err);
    }
    b_str(&b, "],\"badnames\":[");
    n = 0;
    if ((dp = opendir(g_midi))) {       /* put there by hand, with characters that a macro can't use */
        while ((e = readdir(dp)))
            if ((ends_ci(e->d_name, ".mid") || ends_ci(e->d_name, ".midi")) && !valid_file(e->d_name)) {
                b_str(&b, n++ ? "," : "");
                b_json(&b, e->d_name);
            }
        closedir(dp);
    }
    b_str(&b, "]}");
    free(l);
    respond_buf(fd, &b);
}

static void h_file(int fd, req_t *r, int attach)
{
    char f[100], path[700], extra[200] = "", *d;
    size_t n;
    param(r->query, "file", f, sizeof f);
    snprintf(path, sizeof path, "%s/%s", g_midi, f);
    if (!valid_file(f) || !(d = read_file(path, MAX_MIDI, &n))) {
        respond_err(fd, 404, "song not found");
        return;
    }
    if (attach)
        snprintf(extra, sizeof extra, "Content-Disposition: attachment; filename=\"%s\"\r\n", f);
    respond(fd, 200, "audio/midi", extra, d, n);
    free(d);
}

static int free_name(const char *base, char *file, size_t fsz, char *path, size_t psz)
{
    int i;
    for (i = 1; i < 1000; i++) {
        if (i == 1)
            snprintf(file, fsz, "%s.mid", base);
        else
            snprintf(file, fsz, "%s_%d.mid", base, i);
        snprintf(path, psz, "%s/%s", g_midi, file);
        if (access(path, F_OK))
            return 0;
    }
    return -1;
}

static void h_import(int fd, req_t *r)
{
    char name[256], base[80], file[96], path[700], err[80];
    double ms;
    songs_t *l = load_songs();
    int n = l->n;
    buf_t b = { 0 };
    free(l);
    param(r->query, "name", name, sizeof name);
    if (n >= MAX_FILES)
        respond_err(fd, 400, "too many files");
    else if (midi_info((uint8_t *)r->body, r->len, &ms, err, sizeof err) < 0)
        respond_err(fd, 400, err);
    else {
        safe_name(name, base, sizeof base);
        if (free_name(base, file, sizeof file, path, sizeof path) || write_file(path, r->body, r->len)) {
            respond_err(fd, 500, "cannot save the file");
            return;
        }
        logmsg("imported %s", file);
        b_fmt(&b, "{\"ok\":true,\"file\":\"%s\"}", file);
        respond_buf(fd, &b);
    }
}

/* Saves songs.conf and midi.cfg, soon also on the SBC if linked; l is freed */
static void commit(int fd, songs_t *l)
{
    int rc = save_songs(l) || write_cfg(l);
    free(l);
    if (rc)
        respond_err(fd, 500, "cannot save the settings");
    else {
        sync_later(1);      /* several changes in a row: written once */
        screen_edited();
        respond_ok(fd);
    }
}

static void h_rename(int fd, req_t *r)
{
    char from[256], to[256], base[80], file[96], a[900], c[700];
    songs_t *l;
    song_t *s;
    param(r->query, "file", from, sizeof from);
    param(r->query, "to", to, sizeof to);
    if (strchr(from, '/') || !(ends_ci(from, ".mid") || ends_ci(from, ".midi"))) {
        respond_err(fd, 400, "name not valid");
        return;
    }
    safe_name(*to ? to : from, base, sizeof base);
    snprintf(a, sizeof a, "%s/%s", g_midi, from);
    snprintf(file, sizeof file, "%s.mid", base);
    if (!strcmp(file, from)) {
        respond_ok(fd);
        return;
    }
    l = load_songs();
    if (free_name(base, file, sizeof file, c, sizeof c) || rename(a, c)) {
        free(l);
        respond_err(fd, 404, "cannot rename the file");
        return;
    }
    if ((s = find_song(l, from)))
        snprintf(s->file, sizeof s->file, "%s", file);
    commit(fd, l);
    screen_renamed(from, file);
}

static void h_delete(int fd, req_t *r)
{
    char f[100], path[700];
    songs_t *l = load_songs();
    song_t *s;
    param(r->query, "file", f, sizeof f);
    snprintf(path, sizeof path, "%s/%s", g_midi, f);
    if (!(s = find_song(l, f)) || unlink(path)) {
        free(l);
        respond_err(fd, 404, "song not found");
        return;
    }
    memmove(s, s + 1, (size_t)(&l->v[l->n] - (s + 1)) * sizeof *s);
    l->n--;
    logmsg("deleted %s", f);
    commit(fd, l);
}

/* 1 if Klipper already has a command or macro with this name that isn't in our midi.cfg */
static int name_taken(const char *macro)
{
    char err[160], key[80], path[600], *js = NULL, *cfg;
    int taken = 0;
    if (!strcmp(macro, "MIDI_STOP"))
        return 1;
    snprintf(key, sizeof key, "[gcode_macro %s]\n", macro);
    snprintf(path, sizeof path, "%s/%s", g_cfg, own_cfg());
    if ((cfg = read_file(path, MAX_CFG, NULL)) && strstr(cfg, key)) {
        free(cfg);
        return 0;
    }
    free(cfg);
    if (moon("/printer/gcode/help", NULL, 10, &js, err, sizeof err) == 200)
        taken = j_get(j_get(js, "result"), macro) != NULL;
    free(js);
    js = NULL;
    if (!taken && moon("/printer/objects/list", NULL, 10, &js, err, sizeof err) == 200) {
        snprintf(key, sizeof key, "\"gcode_macro %s\"", macro);
        taken = strcasestr(js, key) != NULL;
    }
    free(js);
    return taken;
}

static void h_song(int fd, req_t *r)
{
    char f[100], v[64], m[64];
    songs_t *l = load_songs();
    song_t *s, old;
    int i;
    param(r->query, "file", f, sizeof f);
    if (!(s = find_song(l, f))) {
        free(l);
        respond_err(fd, 404, "song not found");
        return;
    }
    old = *s;
    if (param(r->body, "macro", m, sizeof m)) {
        for (i = 0; m[i]; i++)
            m[i] = (char)toupper((unsigned char)m[i]);
        if (*m && !valid_macro(m)) {
            free(l);
            respond_err(fd, 400, "macro name: letters and _, digits only at the end");
            return;
        }
        for (i = 0; *m && i < l->n; i++)
            if (&l->v[i] != s && !strcmp(l->v[i].macro, m))
                break;
        if (*m && (i < l->n || (strcmp(m, old.macro) && name_taken(m)))) {
            free(l);
            respond_err(fd, 409, "this macro already exists: choose another name");
            return;
        }
        snprintf(s->macro, sizeof s->macro, "%.40s", m);
    }
    if (param(r->body, "speed", v, sizeof v)) s->speed = j_num(v, s->speed);
    if (param(r->body, "level", v, sizeof v)) s->level = atoi(v);
    if (param(r->body, "transpose", v, sizeof v)) s->transpose = atoi(v);
    if (param(r->body, "channel", v, sizeof v)) s->channel = atoi(v);
    if (param(r->body, "event", v, sizeof v))
        for (i = 0; EVENTS[i]; i++)
            if (!strcmp(v, EVENTS[i]))
                s->event = i;
    fix_song(s);
    for (i = 0; s->event && i < l->n; i++)      /* one song for each moment */
        if (&l->v[i] != s && l->v[i].event == s->event)
            l->v[i].event = 0;
    commit(fd, l);
}

static int printing(const char *js)
{
    char st[24];
    j_str(j_get(j_get(j_get(j_get(js, "result"), "status"), "print_stats"), "state"), st, sizeof st);
    return !strcmp(st, "printing") || !strcmp(st, "paused");
}

/* Tunneled: this daemon plays. Never during a print: this board then carries the printer's serial ports. */
static int play_here(int fd, const song_t *s, char *err, size_t esz)
{
    char path[700], *d, *js = NULL;
    const char *dump = getenv("OC_MIDI_PWM_DUMP");
    ev_t *ev = NULL;
    double ms = 0;
    size_t len;
    int n = 0, p;
    if (moon("/printer/objects/query?print_stats=state", NULL, 5, &js, err, esz) != 200)
        return -1;
    p = printing(js);
    free(js);
    if (p) {
        snprintf(err, esz, "Not while printing");
        return -1;
    }
    snprintf(path, sizeof path, "%s/%s", g_midi, s->file);
    if (!(d = read_file(path, MAX_MIDI, &len))) {
        snprintf(err, esz, "cannot read the file");
        return -1;
    }
    n = midi_read((uint8_t *)d, len, s->speed, s->channel, &ev, &p, &ms, err, esz);
    free(d);
    if (n < 0)
        return -1;
    player_stop();
    if (buzzer_ready(err, esz)) {
        free(ev);
        return -1;
    }
    cmd_pwm("set_wc", PWM_CHANNEL, "1", "0", NULL, NULL);
    cmd_pwm("enable_channels", PWM_CHANNEL, NULL, NULL, NULL, NULL);
    g_playerr[0] = 0;
    fflush(stdout);
    g_child = fork();
    if (!g_child) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        close(g_srv);
        close(fd);
        if (dump)
            pwm_dump = fopen(dump, "wb");
        else {
            pwm_fd = open("/dev/jz_pwm", O_RDWR);
            pwm_index = pwm_fd < 0 ? -1 : ioctl(pwm_fd, PWM_REQUEST, PWM_CHANNEL);
            if (pwm_index < 0)
                _exit(1);
        }
        sound(ev, p, (uint32_t)ms + 1, s->transpose, s->level);
        _exit(0);
    }
    free(ev);
    if (g_child < 0) {
        g_child = 0;
        snprintf(err, esz, "cannot start the player");
        return -1;
    }
    snprintf(g_playing, sizeof g_playing, "%s", s->file);
    logmsg("playing %s (%.0f s)", s->file, ms / 1000);
    return 0;
}

static void h_play(int fd, req_t *r)
{
    char f[100], err[256] = "";
    songs_t *l = load_songs();
    song_t *s;
    buf_t b = { 0 };
    int i, ok = 0;
    param(r->query, "file", f, sizeof f);
    if (!(s = find_song(l, f)))
        respond_err(fd, 404, "song not found");
    else {
        if (is_tunneled())
            ok = !play_here(fd, s, err, sizeof err);
        else {
            c5_midi(&b, s, NULL);
            for (i = 0; i < 4 && !ok; i++) {    /* another song may need a moment to stop */
                ok = gcode(b.s, 10, err, sizeof err);
                if (ok || !strstr(err, "Already playing"))
                    break;
                gcode("C5_MIDI_STOP", 10, err, sizeof err);
                usleep(250000);
            }
            b_free(&b);
        }
        if (ok)
            respond_ok(fd);
        else
            respond_err(fd, 502, err);
    }
    free(l);
}

static void h_gcode(int fd, const char *g)
{
    char err[256];
    if (gcode(g, 10, err, sizeof err))
        respond_ok(fd);
    else
        respond_err(fd, 502, err);
}

static void h_sbc(int fd)
{
    char err[200];
    songs_t *l = load_songs();
    if (!is_tunneled())
        respond_err(fd, 409, "only in tunneled mode");
    else if (sbc_sync(l, err, sizeof err))
        respond_err(fd, 502, err);
    else
        respond_ok(fd);
    free(l);
}

static void h_restart(int fd)
{
    char err[200], mark[600], *js = NULL;
    int busy = moon("/printer/objects/query?print_stats=state", NULL, 10, &js, err, sizeof err) == 200 && printing(js);
    free(js);
    sbc_mark(mark, sizeof mark);
    if (busy)
        respond_err(fd, 409, "the printer is printing: restart Klipper when it's done");
    else {
        if (is_tunneled() && !access(mark, F_OK)) {     /* songs changed in SoC mode aren't there yet */
            songs_t *l = load_songs();
            int rc = sbc_sync(l, err, sizeof err);
            free(l);
            if (rc) {
                respond_err(fd, 502, err);
                return;
            }
        }
        if (moon("/printer/restart", "{}", 20, NULL, err, sizeof err) == 200)
            respond_ok(fd);
        else
            respond_err(fd, 502, err);
    }
}

static void h_screen(int fd, req_t *r)      /* the page on the touchscreen: what is ticked */
{
    int code = 200;
    char *j = !strcmp(r->method, "POST") ? screen_post(r->body ? r->body : "", r->len, &code) : screen_get();
    respond(fd, code, "application/json", "", j, strlen(j));
    free(j);
}

static void handle(int fd)
{
    req_t r;
    const char *p;
    int post, rc = read_request(fd, &r);
    if (rc) {
        if (rc == -2)
            respond_err(fd, 413, "file too large");
        return;
    }
    p = r.path;
    post = !strcmp(r.method, "POST");
    if (post && !r.own)
        respond_err(fd, 403, "missing X-OC-Midi header");
    else if (!strcmp(p, "/") || !strcmp(p, "/index.html")) {
        char path[600], *d;
        size_t n;
        snprintf(path, sizeof path, "%s/web/index.html", g_dir);
        d = read_file(path, 1024 * 1024, &n);
        if (d)
            respond(fd, 200, "text/html; charset=utf-8", "", d, n);
        else
            respond_err(fd, 404, "web/index.html missing");
        free(d);
    } else if (!strcmp(p, "/api/state")) h_state(fd);
    else if (!strcmp(p, "/api/songs")) h_songs(fd);
    else if (!strcmp(p, "/api/screen")) h_screen(fd, &r);
    else if (!strcmp(p, "/api/file")) h_file(fd, &r, 0);
    else if (!strcmp(p, "/api/export")) h_file(fd, &r, 1);
    else if (post && !strcmp(p, "/api/import")) h_import(fd, &r);
    else if (post && !strcmp(p, "/api/rename")) h_rename(fd, &r);
    else if (post && !strcmp(p, "/api/delete")) h_delete(fd, &r);
    else if (post && !strcmp(p, "/api/song")) h_song(fd, &r);
    else if (post && !strcmp(p, "/api/play")) h_play(fd, &r);
    else if (post && !strcmp(p, "/api/stop") && is_tunneled()) { player_stop(); respond_ok(fd); }
    else if (post && !strcmp(p, "/api/stop")) h_gcode(fd, "C5_MIDI_STOP");
    else if (post && !strcmp(p, "/api/sbc")) h_sbc(fd);
    else if (post && !strcmp(p, "/api/restart")) h_restart(fd);
    else respond_err(fd, 404, "not found");
    free(r.body);
}

static void on_signal(int sig) { (void)sig; g_stop = 1; }

int main(int argc, char **argv)
{
    struct sockaddr_in a;
    struct sigaction sa;
    const char *env;
    double checked = 0;
    const char *arg = NULL;
    int one = 1, i, mode = 0;

    /* small heap: one arena, memory back to the system early */
    mallopt(M_ARENA_MAX, 1);
    mallopt(M_TRIM_THRESHOLD, 64 * 1024);
    mallopt(M_MMAP_THRESHOLD, 64 * 1024);

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--port") && i + 1 < argc)
            g_port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dir") && i + 1 < argc)
            snprintf(g_dir, sizeof g_dir, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--install"))
            mode = 1;
        else if (!strcmp(argv[i], "--uninstall"))
            mode = 2;
        else if (!strcmp(argv[i], "--sbc-cfg") && i + 1 < argc) {
            mode = 3;
            arg = argv[++i];
        } else if (!strcmp(argv[i], "--link") && i + 1 < argc) {
            mode = 4;
            arg = argv[++i];
        } else if (!strcmp(argv[i], "--resolve") && i + 1 < argc) {
            char ip[64];
            if (mdns_resolve(argv[++i], ip, sizeof ip, 4))
                return 1;
            puts(ip);
            return 0;
        } else if (!strcmp(argv[i], "--version")) {
            puts(VERSION);
            return 0;
        }
    }
    env = getenv("OC_MIDI_DATA");
    snprintf(g_data, sizeof g_data, "%s", env && *env ? env : DATA_DIR);
    env = getenv("OC_MIDI_CONFIG");
    snprintf(g_cfg, sizeof g_cfg, "%s", env && *env ? env : CONFIG_DIR);
    snprintf(g_midi, sizeof g_midi, "%s/midi", g_cfg);
    env = getenv("PATH");       /* cmd_pwm */
    {
        char path[1024];
        snprintf(path, sizeof path, "%s:/usr/bin:/usr/sbin:/bin:/sbin:/usr/local/bin:/usr/prog/bin", env ? env : "");
        setenv("PATH", path, 1);
    }
    if (mode == 2) {
        i = do_uninstall();
        sbc_remove();
        return i;
    }
    if ((mkdir(g_data, 0755) && errno != EEXIST) || (mkdir(g_midi, 0755) && errno != EEXIST))
        logmsg("WARNING: cannot create %s or %s", g_data, g_midi);
    if (mode == 1)
        return do_install();
    if (mode == 3) {
        songs_t *l = load_songs();
        buf_t b = { 0 };
        unsigned rev;
        char addr[80];
        snprintf(addr, sizeof addr, "%s:%d", arg, g_port);
        build_cfg(l, &b, &rev, addr);
        fwrite(b.s, 1, b.n, stdout);
        b_free(&b);
        free(l);
        return 0;
    }
    if (mode == 4)
        return do_link(arg);
    seed();

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    g_srv = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    setsockopt(g_srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)g_port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (g_srv < 0 || bind(g_srv, (struct sockaddr *)&a, sizeof a) || listen(g_srv, 8)) {
        logmsg("ERROR: cannot listen on port %d: %s", g_port, strerror(errno));
        return 1;
    }
    logmsg("oc-midi " VERSION " on port %d, songs in %s", g_port, g_midi);
    screen_start(g_port, g_data, VERSION);
    sync_later(3);      /* changes made while the SBC was off, or a new version of the plugin */
    while (!g_stop) {
        struct pollfd pf = { g_srv, POLLIN, 0 };
        struct timeval tv = { 10, 0 };
        int c;
        int n = poll(&pf, 1, g_child || g_sync ? 500 : g_sync_at ? 1000 : -1);
        reap();
        sync_run();
        if (g_child && mono() - checked > 2) {      /* a print started: the buzzer and this board are needed */
            char err[160], *js = NULL;
            checked = mono();
            if (moon("/printer/objects/query?print_stats=state", NULL, 3, &js, err, sizeof err) == 200 && printing(js)) {
                logmsg("a print started: music stopped");
                player_stop();
            }
            free(js);
        }
        if (n <= 0 || (c = accept4(g_srv, NULL, NULL, SOCK_CLOEXEC)) < 0)
            continue;
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        handle(c);
        close(c);
        malloc_trim(0);
    }
    close(g_srv);
    player_stop();
    logmsg("stopped");
    return 0;
}
