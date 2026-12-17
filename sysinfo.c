/* Nema Panel - battery, network (sysfs/procfs) and volume (async helper) */
#include "nema.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static bool read_small(const char *path, char *buf, size_t n)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    size_t r = fread(buf, 1, n - 1, f);
    fclose(f);
    buf[r] = 0;
    str_trim(buf);
    return true;
}

void sys_battery(BatteryInfo *b)
{
    memset(b, 0, sizeof *b);
    DIR *d = opendir("/sys/class/power_supply");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[400], v[64];
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/type", e->d_name);
        if (!read_small(p, v, sizeof v) || strcasecmp(v, "Battery")) continue;
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/scope", e->d_name);
        if (read_small(p, v, sizeof v) && !strcasecmp(v, "Device")) continue;   /* peripherals */
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/capacity", e->d_name);
        if (!read_small(p, v, sizeof v)) continue;
        int pct = atoi(v);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        b->present = true;
        b->pct = pct;
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/status", e->d_name);
        b->charging = read_small(p, v, sizeof v) && !strcasecmp(v, "Charging");
        break;
    }
    closedir(d);
}

static bool iface_ignored(const char *n)
{
    return !strcmp(n, "lo") || !strncmp(n, "docker", 6) || !strncmp(n, "veth", 4) ||
           !strncmp(n, "br-", 3) || !strncmp(n, "virbr", 5) || !strncmp(n, "vmnet", 5);
}

static int wifi_quality(const char *iface)
{
    FILE *f = fopen("/proc/net/wireless", "r");
    if (!f) return 50;
    char line[256];
    int q = 50;
    size_t il = strlen(iface);
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ') p++;
        if (!strncmp(p, iface, il) && p[il] == ':') {
            double link = 0;
            if (sscanf(p + il + 1, " %*x %lf", &link) == 1) {
                q = (int)(link * 100.0 / 70.0);
                if (q > 100) q = 100;
                if (q < 0) q = 0;
            }
            break;
        }
    }
    fclose(f);
    return q;
}

void sys_net(NetInfo *n)
{
    memset(n, 0, sizeof *n);
    DIR *d = opendir("/sys/class/net");
    if (!d) return;
    struct dirent *e;
    NetType best = NET_NONE;
    int sig = 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || iface_ignored(e->d_name)) continue;
        char p[400], v[32];
        snprintf(p, sizeof p, "/sys/class/net/%s/operstate", e->d_name);
        if (!read_small(p, v, sizeof v)) continue;
        bool up = !strcmp(v, "up");
        if (!up && !strcmp(v, "unknown")) {
            snprintf(p, sizeof p, "/sys/class/net/%s/carrier", e->d_name);
            up = read_small(p, v, sizeof v) && v[0] == '1';
        }
        if (!up) continue;
        snprintf(p, sizeof p, "/sys/class/net/%s/wireless", e->d_name);
        bool wifi = access(p, F_OK) == 0;
        if (wifi) {
            if (best == NET_NONE) { best = NET_WIFI; sig = wifi_quality(e->d_name); }
        } else {
            best = NET_ETH;
        }
    }
    closedir(d);
    n->type = best;
    n->signal = sig;
}

/* ------------------------------------------------------------ volume */

typedef enum { VB_UNKNOWN, VB_NONE, VB_WPCTL, VB_PACTL, VB_AMIXER } VolBackend;
static VolBackend vb = VB_UNKNOWN;
static VolInfo    vinfo;
static void     (*vol_changed)(void);
static int        refresh_tid;
static bool       refreshing;

static void detect_backend(void)
{
    if (vb != VB_UNKNOWN) return;
    if (cmd_exists("wpctl")) vb = VB_WPCTL;
    else if (cmd_exists("pactl")) vb = VB_PACTL;
    else if (cmd_exists("amixer")) vb = VB_AMIXER;
    else vb = VB_NONE;
    LOGI("volume backend: %s", vb == VB_WPCTL ? "wpctl" : vb == VB_PACTL ? "pactl" : vb == VB_AMIXER ? "amixer" : "none");
}

void vol_init(void (*changed)(void))
{
    vol_changed = changed;
    detect_backend();
}

const VolInfo *vol_get(void) { return &vinfo; }

static void notify_changed(void) { if (vol_changed) vol_changed(); }

static void parse_volume(const char *out)
{
    VolInfo n = vinfo;
    n.valid = false;
    if (vb == VB_WPCTL) {
        const char *p = strstr(out, "Volume:");
        if (p) {
            double v = atof(p + 7);
            n.pct = (int)(v * 100.0 + 0.5);
            n.muted = strstr(out, "[MUTED]") != NULL;
            n.valid = true;
        }
    } else if (vb == VB_PACTL) {
        const char *p = strchr(out, '%');
        if (p) {
            const char *q = p;
            while (q > out && q[-1] >= '0' && q[-1] <= '9') q--;
            n.pct = atoi(q);
            n.valid = true;
            n.muted = vinfo.muted;
        }
    } else if (vb == VB_AMIXER) {
        const char *p = strchr(out, '[');
        if (p && strchr(p, '%')) {
            n.pct = atoi(p + 1);
            n.muted = strstr(out, "[off]") != NULL;
            n.valid = true;
        }
    }
    if (n.valid) {
        if (n.pct < 0) n.pct = 0;
        if (n.pct > 150) n.pct = 150;
    }
    if (n.valid != vinfo.valid || n.pct != vinfo.pct || n.muted != vinfo.muted) {
        vinfo = n;
        notify_changed();
    }
}

static void pactl_mute_done(const char *out, void *ud)
{
    (void)ud;
    bool m = strstr(out, "yes") != NULL;
    if (m != vinfo.muted) { vinfo.muted = m; notify_changed(); }
}

static void volume_done(const char *out, void *ud)
{
    (void)ud;
    refreshing = false;
    parse_volume(out);
    if (vb == VB_PACTL && vinfo.valid) {
        char *a[] = { "pactl", "get-sink-mute", "@DEFAULT_SINK@", NULL };
        run_async(a, pactl_mute_done, NULL);
    }
}

void vol_refresh(void)
{
    detect_backend();
    if (vb == VB_NONE || refreshing) return;
    refreshing = true;
    bool ok = false;
    if (vb == VB_WPCTL) { char *a[] = { "wpctl", "get-volume", "@DEFAULT_AUDIO_SINK@", NULL }; ok = run_async(a, volume_done, NULL); }
    else if (vb == VB_PACTL) { char *a[] = { "pactl", "get-sink-volume", "@DEFAULT_SINK@", NULL }; ok = run_async(a, volume_done, NULL); }
    else if (vb == VB_AMIXER) { char *a[] = { "amixer", "sget", "Master", NULL }; ok = run_async(a, volume_done, NULL); }
    if (!ok) refreshing = false;
}

static void delayed_refresh(void *ud) { (void)ud; refresh_tid = 0; vol_refresh(); }

static void schedule_refresh(void)
{
    if (refresh_tid) timer_cancel(refresh_tid);
    refresh_tid = timer_add(200, delayed_refresh, NULL);
}

void vol_set(int pct)
{
    detect_backend();
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    char v[16];
    snprintf(v, sizeof v, "%d%%", pct);
    bool ok = false;
    if (vb == VB_WPCTL) { char *a[] = { "wpctl", "set-volume", "-l", "1.0", "@DEFAULT_AUDIO_SINK@", v, NULL }; ok = run_async(a, NULL, NULL); }
    else if (vb == VB_PACTL) { char *a[] = { "pactl", "set-sink-volume", "@DEFAULT_SINK@", v, NULL }; ok = run_async(a, NULL, NULL); }
    else if (vb == VB_AMIXER) { char *a[] = { "amixer", "-q", "sset", "Master", v, NULL }; ok = run_async(a, NULL, NULL); }
    if (ok) {
        vinfo.pct = pct;
        vinfo.valid = true;
        notify_changed();
        schedule_refresh();
    }
}

void vol_adjust(int delta)
{
    int cur = vinfo.valid ? vinfo.pct : 0;
    vol_set(cur + delta);
}

void vol_toggle_mute(void)
{
    detect_backend();
    bool ok = false;
    if (vb == VB_WPCTL) { char *a[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle", NULL }; ok = run_async(a, NULL, NULL); }
    else if (vb == VB_PACTL) { char *a[] = { "pactl", "set-sink-mute", "@DEFAULT_SINK@", "toggle", NULL }; ok = run_async(a, NULL, NULL); }
    else if (vb == VB_AMIXER) { char *a[] = { "amixer", "-q", "sset", "Master", "toggle", NULL }; ok = run_async(a, NULL, NULL); }
    if (ok) {
        vinfo.muted = !vinfo.muted;
        notify_changed();
        schedule_refresh();
    }
}

/* ------------------------------------------------- audio devices and mic */

static AudioList g_sinks, g_sources;
static VolInfo   minfo;
static void    (*audio_changed)(void);
static bool      busy_sinks, busy_sources, busy_mic;

bool audio_devices_supported(void) { detect_backend(); return cmd_exists("pactl") || cmd_exists("wpctl"); }
const AudioList *audio_sinks(void)   { return &g_sinks; }
const AudioList *audio_sources(void) { return &g_sources; }
const VolInfo   *mic_get(void)       { return &minfo; }

/* One line per device: "<*|-> TAB id TAB description" */
static void parse_devices(const char *out, AudioList *dst)
{
    AudioList n;
    memset(&n, 0, sizeof n);
    const char *p = out;
    while (*p && n.n < MAX_AUDIO_DEV) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char line[256];
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len);
        line[len] = 0;
        p = eol ? eol + 1 : p + len;
        char *t1 = strchr(line, '\t');
        if (!t1 || (line[0] != '*' && line[0] != '-')) continue;
        char *t2 = strchr(t1 + 1, '\t');
        if (!t2) continue;
        *t1 = 0; *t2 = 0;
        AudioDev *d = &n.dev[n.n++];
        d->is_default = line[0] == '*';
        str_copy(d->id, sizeof d->id, t1 + 1);
        str_copy(d->name, sizeof d->name, t2 + 1);
        str_trim(d->name);
    }
    if (n.n != dst->n || memcmp(&n, dst, sizeof n) != 0) {
        *dst = n;
        if (audio_changed) audio_changed();
    }
}

static void sinks_done(const char *out, void *ud)   { (void)ud; busy_sinks = false; parse_devices(out, &g_sinks); }
static void sources_done(const char *out, void *ud) { (void)ud; busy_sources = false; parse_devices(out, &g_sources); }

static void mic_done(const char *out, void *ud)
{
    (void)ud;
    busy_mic = false;
    VolInfo n = minfo;
    n.valid = false;
    /* "<pct> <muted yes|no>" is produced by the script below */
    int pct;
    char m[8] = "";
    if (sscanf(out, "%d %7s", &pct, m) >= 1 && pct >= 0) {
        n.pct = pct > 150 ? 150 : pct;
        n.muted = !strcmp(m, "yes");
        n.valid = true;
    }
    if (n.valid != minfo.valid || n.pct != minfo.pct || n.muted != minfo.muted) {
        minfo = n;
        if (audio_changed) audio_changed();
    }
}

void audio_refresh(void (*changed)(void))
{
    detect_backend();
    if (changed) audio_changed = changed;
    if (cmd_exists("pactl")) {
        if (!busy_sinks) {
            char *a[] = { "sh", "-c",
                "d=$(pactl get-default-sink 2>/dev/null); pactl list sinks 2>/dev/null | "
                "awk -v d=\"$d\" '$1==\"Name:\"{n=$2} $1==\"Description:\"{sub(/^[ \\t]*Description:[ \\t]*/,\"\"); "
                "printf \"%s\\t%s\\t%s\\n\", (n==d?\"*\":\"-\"), n, substr($0,1,60)}'", NULL };
            busy_sinks = run_async(a, sinks_done, NULL);
        }
        if (!busy_sources) {
            char *a[] = { "sh", "-c",
                "d=$(pactl get-default-source 2>/dev/null); pactl list sources 2>/dev/null | "
                "awk -v d=\"$d\" '$1==\"Name:\"{n=$2} $1==\"Description:\" && n !~ /\\.monitor$/{sub(/^[ \\t]*Description:[ \\t]*/,\"\"); "
                "printf \"%s\\t%s\\t%s\\n\", (n==d?\"*\":\"-\"), n, substr($0,1,60)}'", NULL };
            busy_sources = run_async(a, sources_done, NULL);
        }
        if (!busy_mic) {
            char *a[] = { "sh", "-c",
                "v=$(pactl get-source-volume @DEFAULT_SOURCE@ 2>/dev/null | grep -o '[0-9]*%' | head -n 1 | tr -d %); "
                "m=$(pactl get-source-mute @DEFAULT_SOURCE@ 2>/dev/null | awk '{print $2}'); "
                "[ -n \"$v\" ] && echo \"$v $m\"", NULL };
            busy_mic = run_async(a, mic_done, NULL);
        }
    } else if (cmd_exists("wpctl")) {
        /* wpctl status: "  *   51. Name   [vol: 0.40]" inside the "Sinks:" / "Sources:" blocks */
        const char *tpl =
            "wpctl status 2>/dev/null | awk -v want=%s '"
            "/Sinks:/ {s=\"sink\"; next} /Sources:/ {s=\"source\"; next} /Sink endpoints:|Source endpoints:|Streams:|Filters:|Devices:/ {s=\"\"} "
            "s==want && /[0-9]+\\./ {l=$0; d=(l ~ /\\*/)?\"*\":\"-\"; sub(/^[^0-9]*/,\"\",l); id=l; sub(/\\..*/,\"\",id); "
            "sub(/^[0-9]+\\.[ ]*/,\"\",l); sub(/[ ]*\\[vol:.*$/,\"\",l); printf \"%%s\\t%%s\\t%%s\\n\", d, id, substr(l,1,60)}'";
        char script[1024];
        if (!busy_sinks) {
            snprintf(script, sizeof script, tpl, "sink");
            char *a[] = { "sh", "-c", script, NULL };
            busy_sinks = run_async(a, sinks_done, NULL);
        }
        if (!busy_sources) {
            snprintf(script, sizeof script, tpl, "source");
            char *a[] = { "sh", "-c", script, NULL };
            busy_sources = run_async(a, sources_done, NULL);
        }
        if (!busy_mic) {
            char *a[] = { "sh", "-c",
                "o=$(wpctl get-volume @DEFAULT_AUDIO_SOURCE@ 2>/dev/null); [ -n \"$o\" ] && "
                "echo \"$o\" | awk '{printf \"%d %s\\n\", $2*100+0.5, ($3==\"[MUTED]\")?\"yes\":\"no\"}'", NULL };
            busy_mic = run_async(a, mic_done, NULL);
        }
    }
}

static void delayed_audio_refresh(void *ud) { (void)ud; audio_refresh(NULL); }

void audio_set_default(bool source, int idx)
{
    const AudioList *l = source ? &g_sources : &g_sinks;
    if (idx < 0 || idx >= l->n) return;
    const char *id = l->dev[idx].id;
    bool ok = false;
    if (cmd_exists("pactl")) {
        const char *sink_script =
            "pactl set-default-sink \"$1\" && for i in $(pactl list short sink-inputs | cut -f1); do pactl move-sink-input \"$i\" \"$1\"; done";
        const char *src_script =
            "pactl set-default-source \"$1\" && for i in $(pactl list short source-outputs | cut -f1); do pactl move-source-output \"$i\" \"$1\"; done";
        char *a[] = { "sh", "-c", (char *)(source ? src_script : sink_script), "sh", (char *)id, NULL };
        ok = run_async(a, NULL, NULL);
    } else if (cmd_exists("wpctl")) {
        char *a[] = { "wpctl", "set-default", (char *)id, NULL };
        ok = run_async(a, NULL, NULL);
    }
    if (ok) {
        for (int i = 0; i < ((AudioList *)l)->n; i++) ((AudioList *)l)->dev[i].is_default = i == idx;
        if (audio_changed) audio_changed();
        schedule_refresh();
        timer_add(400, delayed_audio_refresh, NULL);
    }
}

void mic_set(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    char v[16];
    snprintf(v, sizeof v, "%d%%", pct);
    bool ok = false;
    if (cmd_exists("pactl")) { char *a[] = { "pactl", "set-source-volume", "@DEFAULT_SOURCE@", v, NULL }; ok = run_async(a, NULL, NULL); }
    else if (cmd_exists("wpctl")) { char *a[] = { "wpctl", "set-volume", "-l", "1.0", "@DEFAULT_AUDIO_SOURCE@", v, NULL }; ok = run_async(a, NULL, NULL); }
    if (ok) { minfo.pct = pct; minfo.valid = true; if (audio_changed) audio_changed(); }
}

void mic_toggle_mute(void)
{
    bool ok = false;
    if (cmd_exists("pactl")) { char *a[] = { "pactl", "set-source-mute", "@DEFAULT_SOURCE@", "toggle", NULL }; ok = run_async(a, NULL, NULL); }
    else if (cmd_exists("wpctl")) { char *a[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SOURCE@", "toggle", NULL }; ok = run_async(a, NULL, NULL); }
    if (ok) { minfo.muted = !minfo.muted; if (audio_changed) audio_changed(); }
}
