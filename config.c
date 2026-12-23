/* Nema Panel - configuration (~/.config/nema/panel.conf) and state */
#include "nema.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

const char *config_file(void)
{
    static char path[460];
    if (!path[0]) snprintf(path, sizeof path, "%s/panel.conf", config_dir());
    return path;
}

static const char *state_file(void)
{
    static char path[460];
    if (!path[0]) snprintf(path, sizeof path, "%s/panel.state", config_dir());
    return path;
}

void config_defaults(Config *c)
{
    memset(c, 0, sizeof *c);
    c->position = 1;
    c->height = 40;
    c->opacity = 1.0;
    c->scale = 0;
    str_copy(c->theme, sizeof c->theme, "nema");
    str_copy(c->start_cmd, sizeof c->start_cmd, "nema-start");
    str_copy(c->start_label, sizeof c->start_label, "Nema");
    str_copy(c->session_cmd, sizeof c->session_cmd, "nema-session -y logout");
    c->confirm_power = true;
    c->lock_on_suspend = true;
    c->power_button = true;
    str_copy(c->kbd_options, sizeof c->kbd_options, "grp:alt_shift_toggle");
    str_copy(c->kbd_shortcut, sizeof c->kbd_shortcut, "super+space");
    c->all_workspaces = false;
    c->max_button_width = 200;
    str_copy(c->clock_format, sizeof c->clock_format, "%H:%M");
    str_copy(c->date_format, sizeof c->date_format, "%d/%m/%Y");
    c->week_start = 6;
    c->shortcuts = true;
    c->volume_step = 5;
    c->toast_ms = 5000;
    c->enable_notifications = true;
    c->enable_sni = true;
    c->enable_xembed = true;
}

static bool parse_bool(const char *v, bool *out)
{
    if (!strcasecmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "yes") || !strcasecmp(v, "on")) { *out = true; return true; }
    if (!strcasecmp(v, "0") || !strcasecmp(v, "false") || !strcasecmp(v, "no") || !strcasecmp(v, "off")) { *out = false; return true; }
    return false;
}

static bool parse_int(const char *v, int lo, int hi, int *out)
{
    char *end;
    errno = 0;
    long x = strtol(v, &end, 10);
    if (errno || end == v || *end) return false;
    if (x < lo || x > hi) return false;
    *out = (int)x;
    return true;
}

static bool parse_double(const char *v, double lo, double hi, double *out)
{
    char *end;
    errno = 0;
    double x = strtod(v, &end);
    if (errno || end == v || *end) return false;
    if (x < lo || x > hi) return false;
    *out = x;
    return true;
}

static bool parse_color(const char *v, uint32_t *out)
{
    if (*v == '#') v++;
    if (strlen(v) != 6) return false;
    for (int i = 0; i < 6; i++) if (!isxdigit((unsigned char)v[i])) return false;
    *out = (uint32_t)strtoul(v, NULL, 16);
    return true;
}

static void parse_pin(Config *c, char *val, int *warn)
{
    if (c->npinned >= MAX_PINNED) { (*warn)++; return; }
    char *f[4] = { "", "", "", "" };
    int n = 0;
    char *p = val;
    while (n < 4) {
        f[n++] = p;
        char *bar = strchr(p, '|');
        if (!bar) break;
        *bar = 0;
        p = bar + 1;
    }
    for (int i = 0; i < n; i++) str_trim(f[i]);
    if (!f[0][0] || (n < 2) || !f[1][0]) { (*warn)++; LOGW("config: bad pin line (need: Name | exec | icon | WMClass)"); return; }
    Pinned *pi = &c->pinned[c->npinned++];
    str_copy(pi->name, sizeof pi->name, f[0]);
    str_copy(pi->exec, sizeof pi->exec, f[1]);
    str_copy(pi->icon, sizeof pi->icon, n > 2 ? f[2] : "");
    str_copy(pi->wmclass, sizeof pi->wmclass, n > 3 ? f[3] : "");
}

int config_load(Config *c)
{
    config_defaults(c);
    size_t len;
    char *txt = file_read_all(config_file(), &len);
    if (!txt) return -1;
    int warn = 0, lineno = 0;
    char *save = NULL;
    for (char *line = strtok_r(txt, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        lineno++;
        str_trim(line);
        if (!*line || *line == '#' || *line == ';' || *line == '[') continue;
        char *eq = strchr(line, '=');
        if (!eq) { LOGW("config line %d: missing '='", lineno); warn++; continue; }
        *eq = 0;
        char *key = line, *val = eq + 1;
        str_trim(key);
        str_trim(val);
        size_t vl = strlen(val);
        if (vl >= 2 && ((val[0] == '"' && val[vl - 1] == '"') || (val[0] == '\'' && val[vl - 1] == '\''))) {
            val[vl - 1] = 0;
            val++;
        }
        for (char *k = key; *k; k++) *k = (char)tolower((unsigned char)*k);

        bool ok = true;
        if (!strcmp(key, "position")) {
            if (!strcasecmp(val, "top")) c->position = 0;
            else if (!strcasecmp(val, "bottom")) c->position = 1;
            else ok = false;
        } else if (!strcmp(key, "height")) ok = parse_int(val, 24, 120, &c->height);
        else if (!strcmp(key, "autohide")) ok = parse_bool(val, &c->autohide);
        else if (!strcmp(key, "group_windows")) ok = parse_bool(val, &c->group_windows);
        else if (!strcmp(key, "direction")) {
            if (!strcasecmp(val, "auto")) c->direction = 0;
            else if (!strcasecmp(val, "ltr")) c->direction = 1;
            else if (!strcasecmp(val, "rtl")) c->direction = 2;
            else ok = false;
        }
        else if (!strcmp(key, "opacity")) ok = parse_double(val, 0.2, 1.0, &c->opacity);
        else if (!strcmp(key, "scale")) ok = parse_double(val, 0.0, 4.0, &c->scale);
        else if (!strcmp(key, "theme")) str_copy(c->theme, sizeof c->theme, val);
        else if (!strcmp(key, "bg_color")) { ok = parse_color(val, &c->bg); c->has_bg = ok; }
        else if (!strcmp(key, "fg_color")) { ok = parse_color(val, &c->fg); c->has_fg = ok; }
        else if (!strcmp(key, "accent_color")) { ok = parse_color(val, &c->accent); c->has_accent = ok; }
        else if (!strcmp(key, "start_command")) str_copy(c->start_cmd, sizeof c->start_cmd, val);
        else if (!strcmp(key, "start_label")) str_copy(c->start_label, sizeof c->start_label, val);
        else if (!strcmp(key, "session_command")) str_copy(c->session_cmd, sizeof c->session_cmd, val);
        else if (!strcmp(key, "lock_command")) str_copy(c->lock_cmd, sizeof c->lock_cmd, val);
        else if (!strcmp(key, "suspend_command")) str_copy(c->suspend_cmd, sizeof c->suspend_cmd, val);
        else if (!strcmp(key, "logout_command")) str_copy(c->logout_cmd, sizeof c->logout_cmd, val);
        else if (!strcmp(key, "restart_command")) str_copy(c->restart_cmd, sizeof c->restart_cmd, val);
        else if (!strcmp(key, "shutdown_command")) str_copy(c->shutdown_cmd, sizeof c->shutdown_cmd, val);
        else if (!strcmp(key, "confirm_power")) ok = parse_bool(val, &c->confirm_power);
        else if (!strcmp(key, "lock_on_suspend")) ok = parse_bool(val, &c->lock_on_suspend);
        else if (!strcmp(key, "power_button")) ok = parse_bool(val, &c->power_button);
        else if (!strcmp(key, "kbd_layouts")) str_copy(c->kbd_layouts, sizeof c->kbd_layouts, val);
        else if (!strcmp(key, "kbd_options")) str_copy(c->kbd_options, sizeof c->kbd_options, val);
        else if (!strcmp(key, "kbd_shortcut")) str_copy(c->kbd_shortcut, sizeof c->kbd_shortcut, val);
        else if (!strcmp(key, "kbd_switch")) str_copy(c->kbd_switch, sizeof c->kbd_switch, val);
        else if (!strcmp(key, "kbd_caps")) str_copy(c->kbd_caps, sizeof c->kbd_caps, val);
        else if (!strcmp(key, "kbd_repeat_delay")) ok = parse_int(val, 0, 2000, &c->kbd_repeat_delay);
        else if (!strcmp(key, "kbd_repeat_rate")) ok = parse_int(val, 0, 100, &c->kbd_repeat_rate);
        else if (!strcmp(key, "all_workspaces")) ok = parse_bool(val, &c->all_workspaces);
        else if (!strcmp(key, "max_button_width")) ok = parse_int(val, 60, 600, &c->max_button_width);
        else if (!strcmp(key, "clock_format")) str_copy(c->clock_format, sizeof c->clock_format, val);
        else if (!strcmp(key, "date_format")) str_copy(c->date_format, sizeof c->date_format, val);
        else if (!strcmp(key, "week_start")) ok = parse_int(val, 0, 6, &c->week_start);
        else if (!strcmp(key, "shortcuts")) ok = parse_bool(val, &c->shortcuts);
        else if (!strcmp(key, "tray_hide")) str_copy(c->tray_hide, sizeof c->tray_hide, val);
        else if (!strcmp(key, "volume_step")) ok = parse_int(val, 1, 25, &c->volume_step);
        else if (!strcmp(key, "toast_timeout_ms")) ok = parse_int(val, 1000, 60000, &c->toast_ms);
        else if (!strcmp(key, "notifications")) ok = parse_bool(val, &c->enable_notifications);
        else if (!strcmp(key, "sni")) ok = parse_bool(val, &c->enable_sni);
        else if (!strcmp(key, "xembed")) ok = parse_bool(val, &c->enable_xembed);
        else if (!strcmp(key, "pin")) parse_pin(c, val, &warn);
        else { LOGW("config line %d: unknown key '%s'", lineno, key); warn++; continue; }

        if (!ok) { LOGW("config line %d: invalid value for '%s'", lineno, key); warn++; }
    }
    free(txt);
    return warn;
}

/* Remove every "key = ..." line and append the given values. Everything else
 * (comments, other keys) is preserved. The file is replaced atomically. */
bool config_update(const char *key, const char *const *vals, int n)
{
    mkdir_p(config_dir(), 0755);
    size_t len = 0;
    char *old = file_read_all(config_file(), &len);
    size_t cap = len + 1024;
    for (int i = 0; i < n; i++) cap += strlen(key) + strlen(vals[i]) + 8;
    char *out = malloc(cap);
    if (!out) { free(old); return false; }
    size_t o = 0;
    out[0] = 0;

    if (old) {
        char *p = old;
        while (*p) {
            char *nl = strchr(p, '\n');
            size_t ll = nl ? (size_t)(nl - p) : strlen(p);
            char tmp[1024];
            size_t cp = ll < sizeof tmp - 1 ? ll : sizeof tmp - 1;
            memcpy(tmp, p, cp);
            tmp[cp] = 0;
            char *eq = strchr(tmp, '=');
            bool drop = false;
            if (eq && tmp[0] != '#') {
                *eq = 0;
                str_trim(tmp);
                for (char *k = tmp; *k; k++) *k = (char)tolower((unsigned char)*k);
                drop = !strcmp(tmp, key);
            }
            if (!drop) {
                memcpy(out + o, p, ll);
                o += ll;
                out[o++] = '\n';
            }
            if (!nl) break;
            p = nl + 1;
        }
    } else {
        o += (size_t)snprintf(out + o, cap - o, "# Nema Panel configuration\n");
    }
    for (int i = 0; i < n; i++)
        o += (size_t)snprintf(out + o, cap - o, "%s = %s\n", key, vals[i]);
    out[o] = 0;
    bool ok = file_write_atomic(config_file(), out, o);
    free(out);
    free(old);
    return ok;
}

bool state_load(State *s)
{
    memset(s, 0, sizeof *s);
    char *txt = file_read_all(state_file(), NULL);
    if (!txt) return false;
    char *save = NULL;
    for (char *line = strtok_r(txt, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        str_trim(line);
        str_trim(eq + 1);
        bool b;
        if (!strcmp(line, "dnd") && parse_bool(eq + 1, &b)) s->dnd = b;
        else if (!strcmp(line, "tray_expanded") && parse_bool(eq + 1, &b)) s->tray_expanded = b;
    }
    free(txt);
    return true;
}

bool state_save(const State *s)
{
    char buf[128];
    int n = snprintf(buf, sizeof buf, "dnd = %d\ntray_expanded = %d\n", s->dnd, s->tray_expanded);
    mkdir_p(config_dir(), 0755);
    return file_write_atomic(state_file(), buf, (size_t)n);
}
