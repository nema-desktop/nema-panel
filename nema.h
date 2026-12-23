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

#define NEMA_VERSION "1.0.3"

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

    /* Power actions and keyboard layout settings. */
    char     lock_cmd[256];
    char     suspend_cmd[256];
    char     logout_cmd[256];
    char     restart_cmd[256];
    char     shutdown_cmd[256];
    bool     confirm_power;
    bool     lock_on_suspend;
    bool     power_button;
    char     kbd_layouts[128];
    char     kbd_options[128];
    char     kbd_shortcut[64];
    char     kbd_switch[48];      /* XKB group-switch option, e.g. grp:alt_shift_toggle; "none" = no XKB switch; "" = leave as is */
    char     kbd_caps[48];        /* Caps Lock behaviour option, e.g. caps:escape or ctrl:nocaps; "" = leave as is */
    int      kbd_repeat_delay;    /* ms before a held key repeats; 0 = leave as is */
    int      kbd_repeat_rate;     /* repeats per second; 0 = leave as is */

    bool     all_workspaces;
    bool     group_windows;       /* one button per application */
    int      direction;           /* 0 = auto (by language), 1 = ltr, 2 = rtl */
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

/* --------------------------------------------- keyboard layout database */
typedef struct { char code[24]; char variant[32]; char name[96]; } KbdEntry;   /* variant "" = the base layout */
typedef struct { char id[48]; char desc[112]; } KbdOption;
bool            kbddb_load(void);                       /* reads the XKB rules list once; false when none found */
void            kbddb_parse(const char *text);          /* exposed for tests */
int             kbddb_count(void);
const KbdEntry *kbddb_at(int i);
const char     *kbddb_name(const char *code, const char *variant);   /* English name or NULL */
const char     *kbddb_name_ar(const char *code);                      /* Arabic name of a common language or NULL */
const char     *kbddb_option(const char *id);                         /* description of an XKB option or NULL */
int             kbddb_search(const char *query, int *out, int max);   /* matches English or Arabic names and codes */

/* ------------------------------------------------------------ power */
typedef enum { PWR_LOCK, PWR_SUSPEND, PWR_LOGOUT, PWR_RESTART, PWR_SHUTDOWN, PWR__COUNT } PowerAction;
typedef void (*PowerDone)(PowerAction a, bool ok, const char *msg);
const char *power_name(PowerAction a);
bool power_parse(const char *s, PowerAction *out);
bool power_command(const Config *c, PowerAction a, char *out, size_t n);   /* the shell command that would run */
bool power_do(const Config *c, PowerAction a, PowerDone done, char *err, size_t errn);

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

/* audio devices and microphone (PulseAudio/PipeWire through pactl; wpctl as a fallback) */
#define MAX_AUDIO_DEV 12
typedef struct { char id[128]; char name[64]; bool is_default; } AudioDev;
typedef struct { int n; AudioDev dev[MAX_AUDIO_DEV]; } AudioList;
void  audio_refresh(void (*changed)(void));       /* async: sinks, sources, microphone level */
bool  audio_devices_supported(void);
const AudioList *audio_sinks(void);
const AudioList *audio_sources(void);
void  audio_set_default(bool source, int idx);     /* also moves the playing streams */
const VolInfo *mic_get(void);
void  mic_set(int pct);
void  mic_toggle_mute(void);

/* ------------------------------------------------------------ D-Bus */
typedef struct {
    char service[96], path[128], menu_path[128], id[64], title[80], icon_name[96], theme_path[160];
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

/* The menu of an application indicator (com.canonical.dbusmenu), read from the application and drawn by the panel. */
typedef struct { int id, parent; char label[96]; bool sep, enabled, check, checked, has_sub; } DmNode;
int  sni_menu_children(int parent, DmNode *out, int max);   /* the visible entries under `parent` (0 = the top) */
bool sni_menu_parent(int id, int *parent);
void sni_menu_event(int id);                                /* the user picked this entry */

/* callbacks implemented by the panel (main.c) and called from dbus.c */
uint32_t panel_notify(const char *app, uint32_t replaces, const char *summary,
                      const char *body, int urgency, int expire_ms);
void     panel_close_notification(uint32_t id);
void     panel_tray_changed(void);
void     panel_sni_menu(int x, int y);        /* a dbusmenu layout arrived: show it at x,y */

#endif
