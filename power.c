/* Nema Panel - session / power actions: lock, suspend, logout, restart, shutdown
 *
 * Every action resolves to a shell command: the one from panel.conf if given,
 * otherwise the first working choice from a fallback chain. Chains are joined with
 * "||" so that when the first tool fails (e.g. systemctl without systemd) the next
 * one is tried. */
#include "nema.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *names[PWR__COUNT] = { "lock", "suspend", "logout", "restart", "shutdown" };

const char *power_name(PowerAction a) { return a >= 0 && a < PWR__COUNT ? names[a] : "?"; }

bool power_parse(const char *s, PowerAction *out)
{
    for (int i = 0; i < PWR__COUNT; i++)
        if (!strcmp(s, names[i])) { *out = (PowerAction)i; return true; }
    if (!strcmp(s, "reboot")) { *out = PWR_RESTART; return true; }
    if (!strcmp(s, "poweroff")) { *out = PWR_SHUTDOWN; return true; }
    return false;
}

static void chain_add(char *out, size_t n, const char *cmd)
{
    if (!cmd_exists(cmd)) return;
    size_t l = strlen(out);
    snprintf(out + l, n - l, "%s%s", l ? " || " : "", cmd);
}

/* Screen lockers that really lock (they grab the keyboard/pointer until the password is typed). */
static bool find_locker(char *out, size_t n)
{
    static const char *const lockers[] = {
        "nema-lock", "xsecurelock", "i3lock -c 1b2430", "slock", "xscreensaver-command -lock",
        "light-locker-command -l", "xflock4", "dm-tool lock", "betterlockscreen -l",
    };
    for (size_t i = 0; i < sizeof lockers / sizeof *lockers; i++)
        if (cmd_exists(lockers[i])) { str_copy(out, n, lockers[i]); return true; }
    return false;
}

bool power_command(const Config *c, PowerAction a, char *out, size_t n)
{
    out[0] = 0;
    switch (a) {
    case PWR_LOCK:
        if (c->lock_cmd[0]) { str_copy(out, n, c->lock_cmd); return true; }
        return find_locker(out, n);
    case PWR_SUSPEND:
        if (c->suspend_cmd[0]) { str_copy(out, n, c->suspend_cmd); return true; }
        chain_add(out, n, "nema-power sleep");     /* the panel locks by its own setting */
        chain_add(out, n, "systemctl suspend");
        chain_add(out, n, "loginctl suspend");
        chain_add(out, n, "pm-suspend");
        break;
    case PWR_LOGOUT:
        if (c->logout_cmd[0]) { str_copy(out, n, c->logout_cmd); return true; }
        chain_add(out, n, c->session_cmd);
        /* generic: end this login session (systemd-logind / elogind) */
        if (cmd_exists("loginctl")) {
            size_t l = strlen(out);
            snprintf(out + l, n - l, "%sloginctl terminate-session \"${XDG_SESSION_ID:-self}\" || loginctl terminate-user \"$USER\"",
                     l ? " || " : "");
        }
        break;
    case PWR_RESTART:
        if (c->restart_cmd[0]) { str_copy(out, n, c->restart_cmd); return true; }
        /* The panel has already asked. No "||" after this: a refusal or failure must never
         * fall through to a command that does it anyway. */
        if (cmd_exists("nema-power")) { str_copy(out, n, "nema-power reboot --yes"); return true; }
        chain_add(out, n, "systemctl reboot");
        chain_add(out, n, "loginctl reboot");
        chain_add(out, n, "reboot");
        break;
    case PWR_SHUTDOWN:
        if (c->shutdown_cmd[0]) { str_copy(out, n, c->shutdown_cmd); return true; }
        /* The panel has already asked. No "||" after this: a refusal or failure must never
         * fall through to a command that does it anyway. */
        if (cmd_exists("nema-power")) { str_copy(out, n, "nema-power poweroff --yes"); return true; }
        chain_add(out, n, "systemctl poweroff");
        chain_add(out, n, "loginctl poweroff");
        chain_add(out, n, "poweroff");
        break;
    default: break;
    }
    return out[0] != 0;
}

typedef struct { PowerAction a; PowerDone done; } Pending;
static Pending pend[PWR__COUNT];

/* Output format of the wrapper: first line "rc=N", then whatever the command printed. */
static void power_finished(const char *out, void *ud)
{
    Pending *p = ud;
    PowerDone done = p->done;
    PowerAction a = p->a;
    p->done = NULL;
    /* empty output = the helper was still running when the 3 s limit hit (e.g. a long
     * "systemctl suspend"); the request has been delivered, so treat it as success */
    if (!out[0] || !strncmp(out, "rc=0", 4)) { LOGI("power: %s ok", power_name(a)); if (done) done(a, true, ""); return; }
    const char *msg = strchr(out, '\n');
    msg = msg ? msg + 1 : out;
    LOGW("power: %s failed: %s", power_name(a), out);
    if (done) done(a, false, msg);
}

bool power_do(const Config *c, PowerAction a, PowerDone done, char *err, size_t errn)
{
    char cmd[640];
    if (!power_command(c, a, cmd, sizeof cmd)) {
        if (a == PWR_LOCK) snprintf(err, errn, "no screen locker found (install i3lock, xsecurelock or slock, or set lock_command)");
        else snprintf(err, errn, "no command available for %s (set %s_command in panel.conf)", power_name(a), power_name(a));
        return false;
    }
    LOGI("power: %s -> %s", power_name(a), cmd);
    if (a == PWR_LOCK) {
        /* a locker keeps running until the user unlocks, so it must be detached */
        if (!spawn_shell(cmd)) { snprintf(err, errn, "could not start the screen locker"); return false; }
        if (done) done(a, true, "");
        return true;
    }
    char script[800];
    snprintf(script, sizeof script, "out=$({ %s; } 2>&1); rc=$?; echo \"rc=$rc\"; echo \"$out\"", cmd);
    Pending *p = &pend[a];
    p->a = a;
    p->done = done;
    char *argv[] = { "sh", "-c", script, NULL };
    if (!run_async(argv, power_finished, p)) { snprintf(err, errn, "could not start %s", power_name(a)); return false; }
    return true;
}
