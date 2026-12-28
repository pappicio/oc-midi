/* The daemon does one thing at a time in one thread: what the touchscreen asks goes through its own web address, like a browser.
 * Here only the choice and the names of the songs are read directly. */
#define _GNU_SOURCE
#include "screen.h"
#include "happypage.h"
#include "util.h"

#include <ctype.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int port, started;
static char data_dir[512], version_of[16];

/* The threads made meanwhile leave the signals to the daemon's own thread */
static void quiet(int on, sigset_t *old)
{
    sigset_t s;
    if (!on) { pthread_sigmask(SIG_SETMASK, old, NULL); return; }
    sigemptyset(&s);
    sigaddset(&s, SIGTERM);
    sigaddset(&s, SIGINT);
    pthread_sigmask(SIG_BLOCK, &s, old);
}

/* jingle_bells.mid -> Jingle bells */
static void nice_name(const char *file, char *out, size_t sz)
{
    const char *dot = strrchr(file, '.');
    size_t n = dot ? (size_t)(dot - file) : strlen(file), k;
    if (n >= sz) n = sz - 1;
    for (k = 0; k < n; k++) out[k] = file[k] == '_' || file[k] == '-' ? ' ' : file[k];
    out[n] = '\0';
    out[0] = (char)toupper((unsigned char)out[0]);
}

/* ------------------------------------------------------------ what is on the page */

static Json *parts(void)
{
    Json *a = jarr();
    char *all = midi_files(), *f, *save = NULL, name[110];
    jpush(a, hp_part("stop", "button", "Stop", "danger", NULL));
    for (f = strtok_r(all, "\n", &save); f; f = strtok_r(NULL, "\n", &save)) {
        nice_name(f, name, sizeof(name));
        jpush(a, hp_part(f, "button", name, NULL, NULL));
    }
    free(all);
    return a;
}

/* Asks the daemon. Its answer, or NULL and why. */
static Json *ask(const char *method, const char *path, char *err, size_t esz)
{
    char url[300];
    HttpResp r;
    Json *j = NULL;
    snprintf(url, sizeof(url), "http://127.0.0.1:%d%s", port, path);
    snprintf(err, esz, "OC MIDI is busy");
    if (http_request(method, url, "X-OC-Midi: 1\r\n", "", 0, 45, 64 * 1024, &r) == 0) {
        j = json_parse(r.body, r.len, NULL, 0);
        if (r.status != 200) {
            snprintf(err, esz, "%s", jstr_or(j, "error", "OC MIDI refused"));
            json_free(j);
            j = NULL;
        }
        http_resp_free(&r);
    }
    return j;
}

/* What plays now, asked once for each question of the page; only the thread of the agent gets here */
static const Json *state(void)
{
    static Json *last;
    static double at = -9;
    struct timespec t;
    double now;
    char err[200];
    clock_gettime(CLOCK_MONOTONIC, &t);
    now = (double)t.tv_sec + (double)t.tv_nsec / 1e9;
    if (now - at > 0.5) {
        json_free(last);
        last = ask("GET", "/api/state", err, sizeof(err));
        clock_gettime(CLOCK_MONOTONIC, &t);
        at = (double)t.tv_sec + (double)t.tv_nsec / 1e9;
    }
    return last;
}

static Json *values(void) { return jobj(); }

static Json *hidden(void)
{
    Json *a = jarr();
    const Json *s = state();
    if (!s || !jstr_or(s, "playing", "")[0]) jpush(a, jstr("stop"));
    return a;
}

static void line(char *t, size_t sz, const char **colour)
{
    const Json *s = state();
    const char *playing = jstr_or(s, "playing", ""), *print = jstr_or(s, "print", ""), *wrong = jstr_or(s, "error", "");
    char name[110];
    *colour = "warning";
    if (!s) snprintf(t, sz, "OC MIDI is not answering");
    else if (playing[0]) {
        nice_name(playing, name, sizeof(name));
        snprintf(t, sz, "Playing: %s", name);
        *colour = "success";
    } else if (wrong[0]) { snprintf(t, sz, "%s", wrong); *colour = "danger"; }
    else if (!strcmp(print, "printing") || !strcmp(print, "paused")) snprintf(t, sz, "No music during a print");
    else { snprintf(t, sz, "Tap a song"); *colour = "dim"; }
}

static void work(const char *what, char *t, size_t sz, const char **colour)
{
    char path[200], err[200];
    Json *j;
    if (!strcmp(what, "stop")) snprintf(path, sizeof(path), "/api/stop");
    else snprintf(path, sizeof(path), "/api/play?file=%s", what);      /* letters, digits, . _ and - only */
    j = ask("POST", path, err, sizeof(err));
    if (!j) { snprintf(t, sz, "%s", err); *colour = "danger"; }
    json_free(j);
}

static int tap(const char *id, int on, char *err, size_t esz)
{
    (void)on;
    (void)err;
    (void)esz;
    hp_later(!strcmp(id, "stop") ? "Stopping..." : "Starting...", work, id, 256 * 1024);
    return 0;
}

/* ------------------------------------------------------------ for the daemon */

static char *text_of(Json *j)
{
    size_t n;
    char *t = json_dump(j, -1, 0, &n);
    json_free(j);
    return t;
}

char *screen_get(void)
{
    sigset_t old;
    Json *j;
    quiet(1, &old);
    j = hp_shown();
    quiet(0, &old);
    return text_of(j);
}

char *screen_post(const char *body, size_t n, int *status)
{
    char err[200] = "bad json";
    sigset_t old;
    Json *data = json_parse(body, n, NULL, 0), *r;
    quiet(1, &old);
    r = data && data->t == J_OBJ ? hp_set(data, err, sizeof(err)) : NULL;
    quiet(0, &old);
    json_free(data);
    if (!r) {
        *status = 400;
        r = jobj();
        jset(r, "error", jstr(err));
    }
    return text_of(r);
}

void screen_edited(void) { if (started) hs_edited(); }

void screen_renamed(const char *from, const char *to)
{
    Json *items;
    size_t k;
    int had = 0;
    if (!started) return;
    items = hs_items();
    for (k = 0; k < items->len; k++)
        if (!strcmp(items->items[k]->s, from)) {
            json_free(items->items[k]);
            items->items[k] = jstr(to);
            had = 1;
        }
    if (had) {
        char err[200];
        sigset_t old;
        Json *data = jobj();
        jset(data, "items", items);
        quiet(1, &old);
        json_free(hs_set(data, err, sizeof(err)));
        quiet(0, &old);
        json_free(data);
    } else json_free(items);
}

static void say(const char *text) { printf("%s\n", text); fflush(stdout); }

void screen_start(int p, const char *data, const char *version)
{
    static const HpConf page = {parts, NULL, values, hidden, line, tap};
    static HsConf hs;
    const char *root = getenv("OC_DIR");        /* tests */
    sigset_t old;
    port = p;
    snprintf(data_dir, sizeof(data_dir), "%s", data);
    snprintf(version_of, sizeof(version_of), "%s", version);
    hs.page = "oc-midi";
    hs.key = "oc-midi-screen";
    hs.agent = "oc_midi";
    hs.version = version_of;
    hs.data = data_dir;
    hs.root = root && *root ? root : "/usr/data/opencreator";
    hs.moonraker = midi_moonraker;
    hs.log = say;
    quiet(1, &old);
    hp_start(&hs, &page);
    quiet(0, &old);
    started = 1;
}
