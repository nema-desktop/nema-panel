/* Nema Panel - shared declarations */
#ifndef NEMA_H
#define NEMA_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <time.h>
#include <poll.h>
#include <cairo/cairo.h>

#define NEMA_VERSION "1.0.0"

/* ------------------------------------------------------------ logging */
void log_init(bool verbose);
void nlog(int lvl, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#define LOGE(...) nlog(0, __VA_ARGS__)
#define LOGW(...) nlog(1, __VA_ARGS__)
#define LOGI(...) nlog(2, __VA_ARGS__)
#define LOGD(...) nlog(3, __VA_ARGS__)

/* ------------------------------------------------- strings and files */
void  str_copy(char *dst, size_t n, const char *src);   /* UTF-8 safe, always NUL-terminated */
void  str_trim(char *s);
bool  file_write_atomic(const char *path, const char *data, size_t len);
char *file_read_all(const char *path, size_t *len);      /* malloc'd, NUL-terminated, max 1 MiB */
bool  mkdir_p(const char *path, int mode);
const char *config_dir(void);                            /* ~/.config/nema */

/* ------------------------------------------------------- event loop */
typedef void (*FdCb)(int fd, short revents, void *ud);
typedef void (*TimerCb)(void *ud);
extern volatile bool ev_quit;
bool ev_add(int fd, short events, FdCb cb, void *ud);
void ev_del(int fd);
int  timer_add(unsigned ms, TimerCb cb, void *ud);
void timer_cancel(int id);
void ev_set_pre_poll(void (*fn)(void));
void ev_step(void);

/* -------------------------------------------------------- processes */
bool cmd_exists(const char *cmd);
bool spawn_shell(const char *cmd);                       /* detached, never blocks */
typedef void (*RunCb)(const char *out, void *ud);
bool run_async(char *const argv[], RunCb cb, void *ud);  /* output captured, 3 s timeout */
void reap_children(void);

/* ----------------------------------------------------------- config */
#define MAX_PINNED 32
typedef struct {
    char name[64], exec[256], icon[64], wmclass[64];
} Pinned;

typedef struct {
    int      position;            /* 0 top, 1 bottom */
    int      height;              /* logical px */
    bool     autohide;
    double   opacity;             /* 0.2 .. 1.0 */
    double   scale;               /* 0 = automatic from DPI */
    char     theme[24];
    uint32_t bg, fg, accent;
    bool     has_bg, has_fg, has_accent;
    char     start_cmd[256];
    char     start_label[32];
    char     session_cmd[128];
    char     lock_cmd[192], suspend_cmd[192], logout_cmd[192], restart_cmd[192], shutdown_cmd[192];
    bool     confirm_power;       /* ask before logout / restart / shutdown */
    bool     lock_on_suspend;     /* lock the screen before suspending */
    bool     power_button;        /* show the power button on the panel */
    char     kbd_layouts[96];     /* e.g. "us,ara" (empty = leave the system setting alone) */
    char     kbd_options[96];     /* e.g. "grp:alt_shift_toggle" */
    char     kbd_shortcut[32];    /* e.g. "super+space", "none" */
    bool     all_workspaces;
    int      max_button_width;    /* logical px */
    char     clock_format[48];
    char     date_format[48];
    int      week_start;          /* 0 = Sunday ... 6 = Saturday */
    bool     shortcuts;
    char     tray_hide[256];      /* comma separated WM_CLASS / SNI ids */
    int      volume_step;
    int      toast_ms;
    bool     enable_notifications;
    bool     enable_sni;
    bool     enable_xembed;
    Pinned   pinned[MAX_PINNED];
    int      npinned;
} Config;

typedef struct { bool dnd; bool tray_expanded; } State;

void        config_defaults(Config *c);
int         config_load(Config *c);                      /* returns warning count, -1 if no file */
bool        config_update(const char *key, const char *const *vals, int n);
const char *config_file(void);
bool        state_load(State *s);
bool        state_save(const State *s);

/* ------------------------------------------------------------ icons */
cairo_surface_t *icon_by_name(const char *name, const char *extra_dir);   /* new ref or NULL */
cairo_surface_t *icon_from_argb32(const uint32_t *argb, int w, int h);    /* 0xAARRGGBB, non-premultiplied */

/* ---------------------------------------------------------- sysinfo */
typedef struct { bool present; int pct; bool charging; } BatteryInfo;
typedef enum { NET_NONE, NET_ETH, NET_WIFI } NetType;
typedef struct { NetType type; int signal; } NetInfo;
typedef struct { bool valid; int pct; bool muted; } VolInfo;

void  sys_battery(BatteryInfo *b);
void  sys_net(NetInfo *n);
void  vol_init(void (*changed)(void));
void  vol_refresh(void);
void  vol_adjust(int delta);
void  vol_set(int pct);
void  vol_toggle_mute(void);
const VolInfo *vol_get(void);

/* ------------------------------------------------------------ audio */
#define MAX_AUDIO_DEV 10
typedef struct { char name[160], desc[96]; bool is_default; } AudioDev;
typedef struct {
    AudioDev sink[MAX_AUDIO_DEV], src[MAX_AUDIO_DEV];
    int  nsink, nsrc;
    bool can_switch;                 /* device switching available (needs pactl) */
    bool mic_valid, mic_muted;
    int  mic_pct;
} AudioState;

void  audio_init(void (*changed)(void));
void  audio_refresh(void);           /* devices + microphone level, asynchronous */
const AudioState *audio_get(void);
void  audio_set_default_sink(int idx);
void  audio_set_default_source(int idx);
void  mic_set(int pct);
void  mic_toggle_mute(void);

/* ------------------------------------------------------------- power */
typedef enum { PWR_LOCK, PWR_SUSPEND, PWR_LOGOUT, PWR_RESTART, PWR_SHUTDOWN, PWR__COUNT } PowerAction;
const char *power_name(PowerAction a);                    /* "lock", "suspend", ... */
bool power_parse(const char *s, PowerAction *out);
/* The shell command that would run (empty string if nothing usable is installed). */
bool power_command(const Config *c, PowerAction a, char *out, size_t n);
/* Runs the action. Failures after the launch are reported through `done` (ok, message). */
typedef void (*PowerDone)(PowerAction a, bool ok, const char *msg);
bool power_do(const Config *c, PowerAction a, PowerDone done, char *err, size_t errn);

/* ------------------------------------------------------------ D-Bus */
typedef struct {
    char service[96], path[128], id[64], title[80], icon_name[96], theme_path[160];
    bool passive, item_is_menu;
    cairo_surface_t *icon;
} SniItem;

bool nbus_init(bool want_notifications, bool want_sni);
void nbus_shutdown(void);
bool nbus_has_notifications(void);
bool nbus_has_sni(void);
void nbus_notification_closed(uint32_t id, uint32_t reason);
int  sni_count(void);
const SniItem *sni_at(int i);
void sni_click(int i, int button, int x, int y);

/* callbacks implemented by the panel (main.c) and called from dbus.c */
uint32_t panel_notify(const char *app, uint32_t replaces, const char *summary,
                      const char *body, int urgency, int expire_ms);
void     panel_close_notification(uint32_t id);
void     panel_tray_changed(void);

#endif
