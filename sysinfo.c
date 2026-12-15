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
