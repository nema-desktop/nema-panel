/* Nema Panel - audio devices and microphone (output volume lives in sysinfo.c)
 *
 * Device listing / switching uses pactl (works on PulseAudio and on PipeWire through
 * pipewire-pulse). The microphone level/mute also works with wpctl or amixer. */
#include "nema.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static AudioState st;
static void (*changed_cb)(void);
static bool have_pactl, have_wpctl, have_amixer, detected;
static bool mic_busy, dev_busy[2];
static int  refresh_tid;

static void detect(void)
{
    if (detected) return;
    detected = true;
    have_pactl = cmd_exists("pactl");
    have_wpctl = cmd_exists("wpctl");
    have_amixer = cmd_exists("amixer");
    st.can_switch = have_pactl;
    LOGI("audio devices: %s, microphone: %s", have_pactl ? "pactl" : "unavailable",
         have_wpctl ? "wpctl" : have_pactl ? "pactl" : have_amixer ? "amixer" : "none");
}

static void changed(void) { if (changed_cb) changed_cb(); }

void audio_init(void (*cb)(void))
{
    changed_cb = cb;
    detect();
}

const AudioState *audio_get(void) { return &st; }

/* ---------------------------------------------------------- devices */

static void parse_devices(const char *out, AudioDev *dev, int *n, bool is_source)
{
    AudioDev tmp[MAX_AUDIO_DEV];
    int cnt = 0;
    char defname[160] = "";
    char copy[8192];
    str_copy(copy, sizeof copy, out);
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (line[0] == 'D' && line[1] == ' ') str_copy(defname, sizeof defname, line + 2);
        else if (line[0] == 'N' && line[1] == ' ') {
            if (cnt >= MAX_AUDIO_DEV) continue;
            memset(&tmp[cnt], 0, sizeof tmp[cnt]);
            str_copy(tmp[cnt].name, sizeof tmp[cnt].name, line + 2);
            size_t l = strlen(tmp[cnt].name);
            /* "monitor of ..." pseudo sources are not microphones */
            if (is_source && l > 8 && !strcmp(tmp[cnt].name + l - 8, ".monitor")) continue;
            cnt++;
        } else if (line[0] == 'E' && line[1] == ' ' && cnt > 0) {
            if (!tmp[cnt - 1].desc[0]) str_copy(tmp[cnt - 1].desc, sizeof tmp[cnt - 1].desc, line + 2);
        }
    }
    for (int i = 0; i < cnt; i++) {
        if (!tmp[i].desc[0]) str_copy(tmp[i].desc, sizeof tmp[i].desc, tmp[i].name);
        tmp[i].is_default = defname[0] && !strcmp(tmp[i].name, defname);
    }
    if (cnt != *n || memcmp(tmp, dev, sizeof tmp[0] * (size_t)cnt)) {
        memcpy(dev, tmp, sizeof tmp[0] * (size_t)cnt);
        *n = cnt;
        changed();
    }
}

static void sinks_done(const char *out, void *ud) { (void)ud; dev_busy[0] = false; parse_devices(out, st.sink, &st.nsink, false); }
static void srcs_done(const char *out, void *ud)  { (void)ud; dev_busy[1] = false; parse_devices(out, st.src, &st.nsrc, true); }

/* ------------------------------------------------------- microphone */

static void mic_done(const char *out, void *ud)
{
    (void)ud;
    mic_busy = false;
    bool valid = false, muted = st.mic_muted;
    int pct = st.mic_pct;
    if (have_wpctl) {
        const char *p = strstr(out, "Volume:");
        if (p) { pct = (int)(atof(p + 7) * 100.0 + 0.5); muted = strstr(out, "[MUTED]") != NULL; valid = true; }
    } else if (have_pactl) {
        const char *p = strchr(out, '%');
        if (p) {
            const char *q = p;
            while (q > out && q[-1] >= '0' && q[-1] <= '9') q--;
            pct = atoi(q);
            muted = strstr(out, "Mute: yes") != NULL;
            valid = true;
        }
    } else if (have_amixer) {
        const char *p = strchr(out, '[');
        if (p && strchr(p, '%')) { pct = atoi(p + 1); muted = strstr(out, "[off]") != NULL; valid = true; }
    }
    if (valid) { if (pct < 0) pct = 0; if (pct > 100) pct = 100; }
    if (valid != st.mic_valid || pct != st.mic_pct || muted != st.mic_muted) {
        st.mic_valid = valid; st.mic_pct = pct; st.mic_muted = muted;
        changed();
    }
}

static void mic_refresh(void)
{
    if (mic_busy) return;
    bool ok = false;
    if (have_wpctl) { char *a[] = { "wpctl", "get-volume", "@DEFAULT_AUDIO_SOURCE@", NULL }; ok = run_async(a, mic_done, NULL); }
    else if (have_pactl) {
        char *a[] = { "sh", "-c", "pactl get-source-volume @DEFAULT_SOURCE@ && pactl get-source-mute @DEFAULT_SOURCE@", NULL };
        ok = run_async(a, mic_done, NULL);
    } else if (have_amixer) { char *a[] = { "amixer", "sget", "Capture", NULL }; ok = run_async(a, mic_done, NULL); }
    mic_busy = ok;
}

void audio_refresh(void)
{
    detect();
    mic_refresh();
    if (!have_pactl) return;
    if (!dev_busy[0]) {
        char *a[] = { "sh", "-c",
            "export LC_ALL=C; echo \"D $(pactl get-default-sink)\"; "
            "pactl list sinks | sed -n 's/^[[:space:]]*Name: /N /p;s/^[[:space:]]*Description: /E /p'", NULL };
        dev_busy[0] = run_async(a, sinks_done, NULL);
    }
    if (!dev_busy[1]) {
        char *a[] = { "sh", "-c",
            "export LC_ALL=C; echo \"D $(pactl get-default-source)\"; "
            "pactl list sources | sed -n 's/^[[:space:]]*Name: /N /p;s/^[[:space:]]*Description: /E /p'", NULL };
        dev_busy[1] = run_async(a, srcs_done, NULL);
    }
}

static void delayed_refresh(void *ud) { (void)ud; refresh_tid = 0; audio_refresh(); vol_refresh(); }

static void schedule_refresh(void)
{
    if (refresh_tid) timer_cancel(refresh_tid);
    refresh_tid = timer_add(250, delayed_refresh, NULL);
}

void mic_set(int pct)
{
    detect();
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    char v[16];
    snprintf(v, sizeof v, "%d%%", pct);
    bool ok = false;
    if (have_wpctl) { char *a[] = { "wpctl", "set-volume", "-l", "1.0", "@DEFAULT_AUDIO_SOURCE@", v, NULL }; ok = run_async(a, NULL, NULL); }
    else if (have_pactl) { char *a[] = { "pactl", "set-source-volume", "@DEFAULT_SOURCE@", v, NULL }; ok = run_async(a, NULL, NULL); }
    else if (have_amixer) { char *a[] = { "amixer", "-q", "sset", "Capture", v, NULL }; ok = run_async(a, NULL, NULL); }
    if (ok) { st.mic_pct = pct; st.mic_valid = true; changed(); schedule_refresh(); }
}

void mic_toggle_mute(void)
{
    detect();
    bool ok = false;
    if (have_wpctl) { char *a[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SOURCE@", "toggle", NULL }; ok = run_async(a, NULL, NULL); }
    else if (have_pactl) { char *a[] = { "pactl", "set-source-mute", "@DEFAULT_SOURCE@", "toggle", NULL }; ok = run_async(a, NULL, NULL); }
    else if (have_amixer) { char *a[] = { "amixer", "-q", "sset", "Capture", "toggle", NULL }; ok = run_async(a, NULL, NULL); }
    if (ok) { st.mic_muted = !st.mic_muted; changed(); schedule_refresh(); }
}

/* ------------------------------------------------- default devices */

static void switched(const char *out, void *ud) { (void)out; (void)ud; schedule_refresh(); }

/* Make `name` the default and move the streams that are playing/recording right now. */
static void set_default(const char *name, bool source)
{
    if (!have_pactl || !name[0]) return;
    char *sink[] = { "sh", "-c",
        "pactl set-default-sink \"$1\" && for i in $(pactl list short sink-inputs | cut -f1); do pactl move-sink-input \"$i\" \"$1\"; done",
        "sh", (char *)name, NULL };
    char *src[] = { "sh", "-c",
        "pactl set-default-source \"$1\" && for i in $(pactl list short source-outputs | cut -f1); do pactl move-source-output \"$i\" \"$1\"; done",
        "sh", (char *)name, NULL };
    run_async(source ? src : sink, switched, NULL);
}

void audio_set_default_sink(int i)
{
    if (i < 0 || i >= st.nsink) return;
    for (int k = 0; k < st.nsink; k++) st.sink[k].is_default = k == i;
    changed();
    set_default(st.sink[i].name, false);
}

void audio_set_default_source(int i)
{
    if (i < 0 || i >= st.nsrc) return;
    for (int k = 0; k < st.nsrc; k++) st.src[k].is_default = k == i;
    changed();
    set_default(st.src[i].name, true);
}
