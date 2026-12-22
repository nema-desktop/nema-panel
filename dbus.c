/* Nema Panel - D-Bus: org.freedesktop.Notifications server and
 * StatusNotifierItem (SNI) watcher + host.
 *
 * libdbus-1 is loaded with dlopen() so the panel starts and works (taskbar,
 * XEmbed tray, indicators) even when D-Bus or its development files are not
 * present. Only the tiny part of the ABI that we need is declared here. */
#include "nema.h"

#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage DBusMessage;
typedef struct DBusPendingCall DBusPendingCall;
typedef struct { const char *name; const char *message; unsigned int pad1; void *pad2; char pad3[16]; } DBusError;
typedef struct { void *a[16]; } DIter;                 /* >= sizeof(DBusMessageIter) */
typedef uint32_t dbus_bool_t;
typedef int  (*DBusFilter)(DBusConnection *, DBusMessage *, void *);
typedef void (*DBusPendingNotify)(DBusPendingCall *, void *);

#define DBUS_HANDLED 0
#define DBUS_NOT_YET 1
#define MSG_METHOD_CALL 1
#define MSG_ERROR 3
#define MSG_SIGNAL 4

#define DFUNCS(F) \
    F(void, dbus_error_init, (DBusError *)) \
    F(void, dbus_error_free, (DBusError *)) \
    F(dbus_bool_t, dbus_error_is_set, (const DBusError *)) \
    F(DBusConnection *, dbus_bus_get_private, (int, DBusError *)) \
    F(void, dbus_connection_set_exit_on_disconnect, (DBusConnection *, dbus_bool_t)) \
    F(dbus_bool_t, dbus_connection_get_unix_fd, (DBusConnection *, int *)) \
    F(dbus_bool_t, dbus_connection_read_write, (DBusConnection *, int)) \
    F(int, dbus_connection_dispatch, (DBusConnection *)) \
    F(int, dbus_connection_get_dispatch_status, (DBusConnection *)) \
    F(dbus_bool_t, dbus_connection_send, (DBusConnection *, DBusMessage *, uint32_t *)) \
    F(dbus_bool_t, dbus_connection_send_with_reply, (DBusConnection *, DBusMessage *, DBusPendingCall **, int)) \
    F(dbus_bool_t, dbus_connection_add_filter, (DBusConnection *, DBusFilter, void *, void (*)(void *))) \
    F(void, dbus_connection_close, (DBusConnection *)) \
    F(void, dbus_connection_unref, (DBusConnection *)) \
    F(int, dbus_bus_request_name, (DBusConnection *, const char *, unsigned int, DBusError *)) \
    F(void, dbus_bus_add_match, (DBusConnection *, const char *, DBusError *)) \
    F(int, dbus_message_get_type, (DBusMessage *)) \
    F(const char *, dbus_message_get_path, (DBusMessage *)) \
    F(const char *, dbus_message_get_interface, (DBusMessage *)) \
    F(const char *, dbus_message_get_member, (DBusMessage *)) \
    F(const char *, dbus_message_get_sender, (DBusMessage *)) \
    F(const char *, dbus_message_get_error_name, (DBusMessage *)) \
    F(DBusMessage *, dbus_message_new_method_return, (DBusMessage *)) \
    F(DBusMessage *, dbus_message_new_error, (DBusMessage *, const char *, const char *)) \
    F(DBusMessage *, dbus_message_new_method_call, (const char *, const char *, const char *, const char *)) \
    F(DBusMessage *, dbus_message_new_signal, (const char *, const char *, const char *)) \
    F(void, dbus_message_set_no_reply, (DBusMessage *, dbus_bool_t)) \
    F(void, dbus_message_unref, (DBusMessage *)) \
    F(dbus_bool_t, dbus_message_iter_init, (DBusMessage *, DIter *)) \
    F(dbus_bool_t, dbus_message_iter_next, (DIter *)) \
    F(int, dbus_message_iter_get_arg_type, (DIter *)) \
    F(void, dbus_message_iter_get_basic, (DIter *, void *)) \
    F(void, dbus_message_iter_recurse, (DIter *, DIter *)) \
    F(void, dbus_message_iter_get_fixed_array, (DIter *, void *, int *)) \
    F(void, dbus_message_iter_init_append, (DBusMessage *, DIter *)) \
    F(dbus_bool_t, dbus_message_iter_append_basic, (DIter *, int, const void *)) \
    F(dbus_bool_t, dbus_message_iter_open_container, (DIter *, int, const char *, DIter *)) \
    F(dbus_bool_t, dbus_message_iter_close_container, (DIter *, DIter *)) \
    F(dbus_bool_t, dbus_pending_call_set_notify, (DBusPendingCall *, DBusPendingNotify, void *, void (*)(void *))) \
    F(DBusMessage *, dbus_pending_call_steal_reply, (DBusPendingCall *)) \
    F(void, dbus_pending_call_unref, (DBusPendingCall *))

#define F(r, n, a) static r (*n) a;
DFUNCS(F)
#undef F

static void *lib;
static DBusConnection *bus;
static int  bus_fd = -1;
static bool in_pump, have_notif, have_sni;
static bool want_notif_g, want_sni_g;
static int  reconnect_tid;

#define NOTIF_PATH "/org/freedesktop/Notifications"
#define NOTIF_IFACE "org.freedesktop.Notifications"
#define WATCHER_PATH "/StatusNotifierWatcher"
#define WATCHER_IFACE "org.kde.StatusNotifierWatcher"
#define ITEM_IFACE "org.kde.StatusNotifierItem"

static bool load_lib(void)
{
    if (lib) return true;
    lib = dlopen("libdbus-1.so.3", RTLD_NOW | RTLD_LOCAL);
    if (!lib) lib = dlopen("libdbus-1.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) { LOGW("libdbus-1 not found: notifications and SNI tray disabled"); return false; }
#define F(r, n, a) \
    *(void **)(&n) = dlsym(lib, #n); \
    if (!n) { LOGE("libdbus-1: missing symbol %s", #n); dlclose(lib); lib = NULL; return false; }
    DFUNCS(F)
#undef F
    return true;
}

/* ---------------------------------------------------------- helpers */

static void bus_pump(void);

static void send_msg(DBusMessage *m)
{
    if (!m) return;
    if (bus) dbus_connection_send(bus, m, NULL);
    dbus_message_unref(m);
}

static void reply_empty(DBusMessage *msg) { send_msg(dbus_message_new_method_return(msg)); }

static void reply_error(DBusMessage *msg, const char *name, const char *text)
{
    send_msg(dbus_message_new_error(msg, name, text));
}

static void reply_string(DBusMessage *msg, const char *s)
{
    DBusMessage *r = dbus_message_new_method_return(msg);
    if (!r) return;
    DIter a;
    dbus_message_iter_init_append(r, &a);
    dbus_message_iter_append_basic(&a, 's', &s);
    send_msg(r);
}

static const char *INTRO_NOTIF =
    "<node><interface name=\"" NOTIF_IFACE "\">"
    "<method name=\"GetCapabilities\"><arg type=\"as\" direction=\"out\"/></method>"
    "<method name=\"Notify\"><arg type=\"s\" direction=\"in\"/><arg type=\"u\" direction=\"in\"/>"
    "<arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/>"
    "<arg type=\"as\" direction=\"in\"/><arg type=\"a{sv}\" direction=\"in\"/><arg type=\"i\" direction=\"in\"/>"
    "<arg type=\"u\" direction=\"out\"/></method>"
    "<method name=\"CloseNotification\"><arg type=\"u\" direction=\"in\"/></method>"
    "<method name=\"GetServerInformation\"><arg type=\"s\" direction=\"out\"/><arg type=\"s\" direction=\"out\"/>"
    "<arg type=\"s\" direction=\"out\"/><arg type=\"s\" direction=\"out\"/></method>"
    "<signal name=\"NotificationClosed\"><arg type=\"u\"/><arg type=\"u\"/></signal>"
    "</interface></node>";

static const char *INTRO_WATCHER =
    "<node><interface name=\"" WATCHER_IFACE "\">"
    "<method name=\"RegisterStatusNotifierItem\"><arg type=\"s\" direction=\"in\"/></method>"
    "<method name=\"RegisterStatusNotifierHost\"><arg type=\"s\" direction=\"in\"/></method>"
    "<property name=\"RegisteredStatusNotifierItems\" type=\"as\" access=\"read\"/>"
    "<property name=\"IsStatusNotifierHostRegistered\" type=\"b\" access=\"read\"/>"
    "<property name=\"ProtocolVersion\" type=\"i\" access=\"read\"/>"
    "<signal name=\"StatusNotifierItemRegistered\"><arg type=\"s\"/></signal>"
    "<signal name=\"StatusNotifierItemUnregistered\"><arg type=\"s\"/></signal>"
    "<signal name=\"StatusNotifierHostRegistered\"/>"
    "</interface></node>";

/* ----------------------------------------------------- notifications */

void nbus_notification_closed(uint32_t id, uint32_t reason)
{
    if (!bus || !have_notif) return;
    DBusMessage *m = dbus_message_new_signal(NOTIF_PATH, NOTIF_IFACE, "NotificationClosed");
    if (!m) return;
    DIter a;
    dbus_message_iter_init_append(m, &a);
    dbus_message_iter_append_basic(&a, 'u', &id);
    dbus_message_iter_append_basic(&a, 'u', &reason);
    send_msg(m);
    bus_pump();
}

static void handle_notify(DBusMessage *msg)
{
    DIter it;
    const char *app = "", *icon = "", *sum = "", *body = "";
    uint32_t rep = 0;
    int32_t expire = -1;
    int urgency = 1;

    if (!dbus_message_iter_init(msg, &it)) goto bad;
#define NEED(t) if (dbus_message_iter_get_arg_type(&it) != (t)) goto bad
    NEED('s'); dbus_message_iter_get_basic(&it, &app);  dbus_message_iter_next(&it);
    NEED('u'); dbus_message_iter_get_basic(&it, &rep);  dbus_message_iter_next(&it);
    NEED('s'); dbus_message_iter_get_basic(&it, &icon); dbus_message_iter_next(&it);
    NEED('s'); dbus_message_iter_get_basic(&it, &sum);  dbus_message_iter_next(&it);
    NEED('s'); dbus_message_iter_get_basic(&it, &body); dbus_message_iter_next(&it);
    NEED('a'); dbus_message_iter_next(&it);                     /* actions (ignored) */
    NEED('a');
    {
        DIter arr;
        dbus_message_iter_recurse(&it, &arr);
        while (dbus_message_iter_get_arg_type(&arr) == 'e') {
            DIter ent;
            dbus_message_iter_recurse(&arr, &ent);
            const char *k = NULL;
            if (dbus_message_iter_get_arg_type(&ent) == 's') {
                dbus_message_iter_get_basic(&ent, &k);
                dbus_message_iter_next(&ent);
                if (k && !strcmp(k, "urgency") && dbus_message_iter_get_arg_type(&ent) == 'v') {
                    DIter v;
                    dbus_message_iter_recurse(&ent, &v);
                    if (dbus_message_iter_get_arg_type(&v) == 'y') {
                        uint8_t u = 1;
                        dbus_message_iter_get_basic(&v, &u);
                        urgency = u > 2 ? 2 : u;
                    }
                }
            }
            dbus_message_iter_next(&arr);
        }
    }
    dbus_message_iter_next(&it);
    NEED('i'); dbus_message_iter_get_basic(&it, &expire);
#undef NEED

    uint32_t id = panel_notify(app, rep, sum, body, urgency, expire);
    DBusMessage *r = dbus_message_new_method_return(msg);
    if (!r) return;
    DIter a;
    dbus_message_iter_init_append(r, &a);
    dbus_message_iter_append_basic(&a, 'u', &id);
    send_msg(r);
    return;
bad:
    reply_error(msg, "org.freedesktop.DBus.Error.InvalidArgs", "bad Notify arguments");
}

static int handle_notifications(DBusMessage *msg, const char *iface, const char *member)
{
    if (!iface || !member) return DBUS_NOT_YET;
    if (!strcmp(iface, "org.freedesktop.DBus.Introspectable") && !strcmp(member, "Introspect")) {
        reply_string(msg, INTRO_NOTIF);
        return DBUS_HANDLED;
    }
    if (strcmp(iface, NOTIF_IFACE)) return DBUS_NOT_YET;

    if (!strcmp(member, "Notify")) {
        handle_notify(msg);
    } else if (!strcmp(member, "GetCapabilities")) {
        DBusMessage *r = dbus_message_new_method_return(msg);
        if (!r) return DBUS_HANDLED;
        DIter a, arr;
        dbus_message_iter_init_append(r, &a);
        dbus_message_iter_open_container(&a, 'a', "s", &arr);
        const char *cap = "body";
        dbus_message_iter_append_basic(&arr, 's', &cap);
        dbus_message_iter_close_container(&a, &arr);
        send_msg(r);
    } else if (!strcmp(member, "CloseNotification")) {
        DIter it;
        uint32_t id = 0;
        if (dbus_message_iter_init(msg, &it) && dbus_message_iter_get_arg_type(&it) == 'u') {
            dbus_message_iter_get_basic(&it, &id);
            panel_close_notification(id);
            nbus_notification_closed(id, 3);
        }
        reply_empty(msg);
    } else if (!strcmp(member, "GetServerInformation")) {
        DBusMessage *r = dbus_message_new_method_return(msg);
        if (!r) return DBUS_HANDLED;
        DIter a;
        dbus_message_iter_init_append(r, &a);
        const char *v[4] = { "nema-panel", "Nema Desktop", NEMA_VERSION, "1.2" };
        for (int i = 0; i < 4; i++) dbus_message_iter_append_basic(&a, 's', &v[i]);
        send_msg(r);
    } else {
        return DBUS_NOT_YET;
    }
    return DBUS_HANDLED;
}

/* --------------------------------------------------------------- SNI */

#define MAX_SNI 24
static SniItem items[MAX_SNI];
static int nitems;

int sni_count(void) { return nitems; }
const SniItem *sni_at(int i) { return (i >= 0 && i < nitems) ? &items[i] : NULL; }

static int item_find(const char *svc, const char *path)
{
    for (int i = 0; i < nitems; i++)
        if (!strcmp(items[i].service, svc) && !strcmp(items[i].path, path)) return i;
    return -1;
}

static void item_free(SniItem *it)
{
    if (it->icon) cairo_surface_destroy(it->icon);
    it->icon = NULL;
}

static void items_clear(void)
{
    for (int i = 0; i < nitems; i++) item_free(&items[i]);
    nitems = 0;
}

static void emit_watcher_signal(const char *name, const char *arg)
{
    if (!bus || !have_sni) return;
    DBusMessage *m = dbus_message_new_signal(WATCHER_PATH, WATCHER_IFACE, name);
    if (!m) return;
    if (arg) {
        DIter a;
        dbus_message_iter_init_append(m, &a);
        dbus_message_iter_append_basic(&a, 's', &arg);
    }
    send_msg(m);
}

static void item_remove(int i)
{
    char full[240];
    snprintf(full, sizeof full, "%.96s%.128s", items[i].service, items[i].path);
    item_free(&items[i]);
    memmove(&items[i], &items[i + 1], (size_t)(nitems - i - 1) * sizeof(SniItem));
    nitems--;
    emit_watcher_signal("StatusNotifierItemUnregistered", full);
    panel_tray_changed();
}

typedef struct { char service[96], path[128]; } FetchCtx;

static void parse_props(FetchCtx *c, DBusMessage *m)
{
    int idx = item_find(c->service, c->path);
    if (idx < 0) return;
    SniItem *it = &items[idx];
    DIter top;
    if (!dbus_message_iter_init(m, &top) || dbus_message_iter_get_arg_type(&top) != 'a') return;
    DIter arr;
    dbus_message_iter_recurse(&top, &arr);

    bool got_pix = false;
    int best_w = 0, best_h = 0;
    uint8_t *best = NULL;

    while (dbus_message_iter_get_arg_type(&arr) == 'e') {
        DIter ent, v;
        dbus_message_iter_recurse(&arr, &ent);
        const char *k = NULL;
        if (dbus_message_iter_get_arg_type(&ent) == 's') {
            dbus_message_iter_get_basic(&ent, &k);
            dbus_message_iter_next(&ent);
        }
        if (k && dbus_message_iter_get_arg_type(&ent) == 'v') {
            dbus_message_iter_recurse(&ent, &v);
            int t = dbus_message_iter_get_arg_type(&v);
            const char *s = NULL;
            if (t == 's' || t == 'o') dbus_message_iter_get_basic(&v, &s);
            if (!strcmp(k, "Menu") && t == 'o' && s) str_copy(it->menu_path, sizeof it->menu_path, s);
            else if (!strcmp(k, "Id") && t == 's' && s) str_copy(it->id, sizeof it->id, s);
            else if (!strcmp(k, "Title") && t == 's' && s) str_copy(it->title, sizeof it->title, s);
            else if (!strcmp(k, "Status") && t == 's' && s) it->passive = !strcmp(s, "Passive");
            else if (!strcmp(k, "IconName") && t == 's' && s) str_copy(it->icon_name, sizeof it->icon_name, s);
            else if (!strcmp(k, "IconThemePath") && t == 's' && s) str_copy(it->theme_path, sizeof it->theme_path, s);
            else if (!strcmp(k, "ItemIsMenu") && t == 'b') {
                dbus_bool_t b = 0;
                dbus_message_iter_get_basic(&v, &b);
                it->item_is_menu = b != 0;
            } else if (!strcmp(k, "IconPixmap") && t == 'a') {
                got_pix = true;
                DIter sa;
                dbus_message_iter_recurse(&v, &sa);
                while (dbus_message_iter_get_arg_type(&sa) == 'r') {
                    DIter st;
                    dbus_message_iter_recurse(&sa, &st);
                    int32_t w = 0, h = 0;
                    if (dbus_message_iter_get_arg_type(&st) == 'i') {
                        dbus_message_iter_get_basic(&st, &w);
                        dbus_message_iter_next(&st);
                        dbus_message_iter_get_basic(&st, &h);
                        dbus_message_iter_next(&st);
                        if (dbus_message_iter_get_arg_type(&st) == 'a' && w > 0 && h > 0 && w <= 512 && h <= 512) {
                            DIter ba;
                            dbus_message_iter_recurse(&st, &ba);
                            const uint8_t *data = NULL;
                            int n = 0;
                            dbus_message_iter_get_fixed_array(&ba, &data, &n);
                            bool better = !best || (best_w < 32 && w > best_w) || (w >= 32 && w < best_w);
                            if (data && n >= w * h * 4 && better) {
                                free(best);
                                best = malloc((size_t)w * h * 4);
                                if (best) { memcpy(best, data, (size_t)w * h * 4); best_w = w; best_h = h; }
                            }
                        }
                    }
                    dbus_message_iter_next(&sa);
                }
            }
        }
        dbus_message_iter_next(&arr);
    }

    if (got_pix) {
        item_free(it);
        if (best) {
            uint32_t *px = malloc((size_t)best_w * best_h * 4);
            if (px) {
                for (int i = 0; i < best_w * best_h; i++) {
                    const uint8_t *b = best + i * 4;    /* bytes are A R G B (network order) */
                    px[i] = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
                }
                it->icon = icon_from_argb32(px, best_w, best_h);
                free(px);
            }
        }
    }
    free(best);
    panel_tray_changed();
}

static void props_reply(DBusPendingCall *pc, void *ud)
{
    FetchCtx *c = ud;
    DBusMessage *m = dbus_pending_call_steal_reply(pc);
    dbus_pending_call_unref(pc);
    if (!m) return;
    if (dbus_message_get_type(m) == MSG_ERROR) {
        const char *en = dbus_message_get_error_name(m);
        LOGD("SNI GetAll failed for %s: %s", c->service, en ? en : "?");
        if (en && !strcmp(en, "org.freedesktop.DBus.Error.ServiceUnknown")) {
            int i = item_find(c->service, c->path);
            if (i >= 0) item_remove(i);
        }
    } else {
        parse_props(c, m);
    }
    dbus_message_unref(m);
}

static void sni_fetch(const SniItem *it)
{
    if (!bus) return;
    FetchCtx *c = malloc(sizeof *c);
    if (!c) return;
    str_copy(c->service, sizeof c->service, it->service);
    str_copy(c->path, sizeof c->path, it->path);
    DBusMessage *m = dbus_message_new_method_call(c->service, c->path, "org.freedesktop.DBus.Properties", "GetAll");
    if (!m) { free(c); return; }
    DIter a;
    const char *iface = ITEM_IFACE;
    dbus_message_iter_init_append(m, &a);
    dbus_message_iter_append_basic(&a, 's', &iface);
    DBusPendingCall *pc = NULL;
    if (!dbus_connection_send_with_reply(bus, m, &pc, 2000) || !pc) {
        free(c);
        dbus_message_unref(m);
        return;
    }
    dbus_pending_call_set_notify(pc, props_reply, c, free);
    dbus_message_unref(m);
}

static bool sane_name(const char *s)
{
    if (!s || !*s) return false;
    for (; *s; s++) if ((unsigned char)*s < 0x20 || *s == ' ') return false;
    return true;
}

static void sni_register(const char *sender, const char *arg)
{
    char svc[96], path[128];
    if (!arg || !sender) return;
    if (arg[0] == '/') {
        str_copy(svc, sizeof svc, sender);
        str_copy(path, sizeof path, arg);
    } else {
        const char *sl = strchr(arg, '/');
        if (sl) {
            size_t n = (size_t)(sl - arg);
            if (n >= sizeof svc) n = sizeof svc - 1;
            memcpy(svc, arg, n);
            svc[n] = 0;
            str_copy(path, sizeof path, sl);
        } else {
            str_copy(svc, sizeof svc, arg);
            str_copy(path, sizeof path, "/StatusNotifierItem");
        }
    }
    if (!sane_name(svc) || !sane_name(path) || path[0] != '/') { LOGW("SNI: rejected registration '%s'", arg); return; }
    int i = item_find(svc, path);
    if (i >= 0) { sni_fetch(&items[i]); return; }
    if (nitems >= MAX_SNI) { LOGW("SNI: too many items"); return; }
    SniItem *it = &items[nitems++];
    memset(it, 0, sizeof *it);
    str_copy(it->service, sizeof it->service, svc);
    str_copy(it->path, sizeof it->path, path);
    str_copy(it->title, sizeof it->title, svc);
    LOGI("SNI item registered: %s%s", svc, path);
    sni_fetch(it);
    char full[240];
    snprintf(full, sizeof full, "%.96s%.128s", svc, path);
    emit_watcher_signal("StatusNotifierItemRegistered", full);
    panel_tray_changed();
}

#define ITEM_MENU_IFACE "com.canonical.dbusmenu"

/* ------------------------------------------------------------ dbusmenu */

#define DM_MAX 160
static DmNode dm[DM_MAX];
static int dm_n;
static char dm_service[96], dm_path[128];

static void dm_clean_label(char *dst, size_t n, const char *src)
{
    size_t o = 0;
    for (; *src && o + 1 < n; src++) {              /* "_File" is a mnemonic, "__" is a real underscore */
        if (*src == '_') {
            if (src[1] != '_') continue;
            src++;
        }
        dst[o++] = *src;
    }
    dst[o] = 0;
}

/* st is positioned inside a layout struct (i id, a{sv} properties, av children) */
static void dm_parse(DIter *st, int parent, int depth)
{
    if (dm_n >= DM_MAX || depth > 6 || dbus_message_iter_get_arg_type(st) != 'i') return;
    int mine = dm_n++;
    DmNode *nd = &dm[mine];
    memset(nd, 0, sizeof *nd);
    nd->parent = parent;
    nd->enabled = true;
    bool visible = true, has_toggle = false;
    int32_t id = 0, state = 0;
    dbus_message_iter_get_basic(st, &id);
    nd->id = id;
    dbus_message_iter_next(st);
    if (dbus_message_iter_get_arg_type(st) == 'a') {
        DIter arr;
        dbus_message_iter_recurse(st, &arr);
        while (dbus_message_iter_get_arg_type(&arr) == 'e') {
            DIter ent, v;
            dbus_message_iter_recurse(&arr, &ent);
            const char *k = NULL;
            if (dbus_message_iter_get_arg_type(&ent) == 's') {
                dbus_message_iter_get_basic(&ent, &k);
                dbus_message_iter_next(&ent);
            }
            if (k && dbus_message_iter_get_arg_type(&ent) == 'v') {
                dbus_message_iter_recurse(&ent, &v);
                int t = dbus_message_iter_get_arg_type(&v);
                if (t == 's') {
                    const char *s = NULL;
                    dbus_message_iter_get_basic(&v, &s);
                    if (s && !strcmp(k, "label")) dm_clean_label(nd->label, sizeof nd->label, s);
                    else if (s && !strcmp(k, "type")) nd->sep = !strcmp(s, "separator");
                    else if (s && !strcmp(k, "toggle-type")) has_toggle = *s != 0;
                } else if (t == 'b') {
                    dbus_bool_t b = 0;
                    dbus_message_iter_get_basic(&v, &b);
                    if (!strcmp(k, "enabled")) nd->enabled = b != 0;
                    else if (!strcmp(k, "visible")) visible = b != 0;
                } else if (t == 'i' && !strcmp(k, "toggle-state")) {
                    dbus_message_iter_get_basic(&v, &state);
                }
            }
            dbus_message_iter_next(&arr);
        }
        dbus_message_iter_next(st);
    }
    nd->check = has_toggle;
    nd->checked = has_toggle && state == 1;
    if (!visible) nd->id = INT32_MIN;                  /* hidden entries are skipped when listing */
    if (dbus_message_iter_get_arg_type(st) == 'a') {
        DIter ch;
        dbus_message_iter_recurse(st, &ch);
        while (dbus_message_iter_get_arg_type(&ch) == 'v') {
            DIter v, sub;
            dbus_message_iter_recurse(&ch, &v);
            if (dbus_message_iter_get_arg_type(&v) == 'r') {
                dbus_message_iter_recurse(&v, &sub);
                dm_parse(&sub, id, depth + 1);
            }
            dbus_message_iter_next(&ch);
        }
    }
    nd->has_sub = dm_n - 1 > mine;
    if (!nd->label[0] && !nd->sep) nd->id = INT32_MIN;
}

int sni_menu_children(int parent, DmNode *out, int max)
{
    int n = 0;
    for (int i = 1; i < dm_n && n < max; i++) {
        if (dm[i].parent != parent || dm[i].id == INT32_MIN) continue;
        /* an entry whose children are all hidden is not worth showing as a submenu */
        out[n] = dm[i];
        if (out[n].has_sub) {
            int kids = 0;
            for (int j = 1; j < dm_n; j++) if (dm[j].parent == dm[i].id && dm[j].id != INT32_MIN) kids++;
            out[n].has_sub = kids > 0;
        }
        n++;
    }
    return n;
}

bool sni_menu_parent(int id, int *parent)
{
    for (int i = 0; i < dm_n; i++)
        if (dm[i].id == id) { *parent = dm[i].parent < 0 ? 0 : dm[i].parent; return true; }
    return false;
}

void sni_menu_event(int id)
{
    if (!bus || !dm_service[0]) return;
    DBusMessage *m = dbus_message_new_method_call(dm_service, dm_path, ITEM_MENU_IFACE, "Event");
    if (!m) return;
    DIter a, v;
    int32_t i = id, zero = 0;
    uint32_t ts = 0;
    const char *what = "clicked";
    dbus_message_iter_init_append(m, &a);
    dbus_message_iter_append_basic(&a, 'i', &i);
    dbus_message_iter_append_basic(&a, 's', &what);
    dbus_message_iter_open_container(&a, 'v', "i", &v);
    dbus_message_iter_append_basic(&v, 'i', &zero);
    dbus_message_iter_close_container(&a, &v);
    dbus_message_iter_append_basic(&a, 'u', &ts);
    dbus_message_set_no_reply(m, 1);
    send_msg(m);
    bus_pump();
}

typedef struct { char service[96], item_path[128], menu_path[128]; int x, y; } DmCtx;

static void context_menu_call(const char *service, const char *path, int x, int y)
{
    DBusMessage *m = dbus_message_new_method_call(service, path, ITEM_IFACE, "ContextMenu");
    if (!m) return;
    DIter a;
    int32_t xx = x, yy = y;
    dbus_message_iter_init_append(m, &a);
    dbus_message_iter_append_basic(&a, 'i', &xx);
    dbus_message_iter_append_basic(&a, 'i', &yy);
    dbus_message_set_no_reply(m, 1);
    send_msg(m);
    bus_pump();
}

static void dm_reply(DBusPendingCall *pc, void *ud)
{
    DmCtx *c = ud;
    DBusMessage *m = dbus_pending_call_steal_reply(pc);
    dbus_pending_call_unref(pc);
    if (!m) return;
    bool ok = false;
    if (dbus_message_get_type(m) != MSG_ERROR) {
        DIter top, st;
        dm_n = 0;
        if (dbus_message_iter_init(m, &top) && dbus_message_iter_get_arg_type(&top) == 'u') {
            dbus_message_iter_next(&top);
            if (dbus_message_iter_get_arg_type(&top) == 'r') {
                dbus_message_iter_recurse(&top, &st);
                dm_parse(&st, -1, 0);
            }
        }
        str_copy(dm_service, sizeof dm_service, c->service);
        str_copy(dm_path, sizeof dm_path, c->menu_path);
        DmNode probe[1];
        ok = sni_menu_children(0, probe, 1) > 0;
    }
    dbus_message_unref(m);
    if (ok) panel_sni_menu(c->x, c->y);
    else context_menu_call(c->service, c->item_path, c->x, c->y);   /* no usable menu: let the application draw it */
}

static bool dm_open(const SniItem *it, int x, int y)
{
    if (!bus) return false;
    DmCtx *c = malloc(sizeof *c);
    if (!c) return false;
    str_copy(c->service, sizeof c->service, it->service);
    str_copy(c->item_path, sizeof c->item_path, it->path);
    str_copy(c->menu_path, sizeof c->menu_path, it->menu_path);
    c->x = x; c->y = y;
    DBusMessage *a = dbus_message_new_method_call(c->service, c->menu_path, ITEM_MENU_IFACE, "AboutToShow");
    if (a) {                                        /* some applications fill their menu on this call */
        DIter ia;
        int32_t zero = 0;
        dbus_message_iter_init_append(a, &ia);
        dbus_message_iter_append_basic(&ia, 'i', &zero);
        dbus_message_set_no_reply(a, 1);
        send_msg(a);
    }
    DBusMessage *m = dbus_message_new_method_call(c->service, c->menu_path, ITEM_MENU_IFACE, "GetLayout");
    if (!m) { free(c); return false; }
    DIter ia, props;
    int32_t parent = 0, depth = -1;
    dbus_message_iter_init_append(m, &ia);
    dbus_message_iter_append_basic(&ia, 'i', &parent);
    dbus_message_iter_append_basic(&ia, 'i', &depth);
    dbus_message_iter_open_container(&ia, 'a', "s", &props);
    dbus_message_iter_close_container(&ia, &props);
    DBusPendingCall *pc = NULL;
    if (!dbus_connection_send_with_reply(bus, m, &pc, 2000) || !pc) {
        free(c);
        dbus_message_unref(m);
        return false;
    }
    dbus_pending_call_set_notify(pc, dm_reply, c, free);
    dbus_message_unref(m);
    bus_pump();
    return true;
}

static bool usable_menu_path(const char *p)
{
    return p && p[0] == '/' && p[1] && strcmp(p, "/NO_DBUSMENU") != 0;
}

void sni_click(int i, int button, int x, int y)
{
    if (!bus || i < 0 || i >= nitems) return;
    const SniItem *it = &items[i];
    /* an application that offers a dbusmenu gets its menu drawn by the panel (as KDE and GNOME do) */
    if ((button == 3 || (button == 1 && it->item_is_menu)) && usable_menu_path(it->menu_path) && dm_open(it, x, y))
        return;
    const char *method = button == 2 ? "SecondaryActivate" : button == 3 ? "ContextMenu"
                         : (it->item_is_menu ? "ContextMenu" : "Activate");
    DBusMessage *m = dbus_message_new_method_call(it->service, it->path, ITEM_IFACE, method);
    if (!m) return;
    dbus_message_set_no_reply(m, 1);
    DIter a;
    int32_t xx = x, yy = y;
    dbus_message_iter_init_append(m, &a);
    dbus_message_iter_append_basic(&a, 'i', &xx);
    dbus_message_iter_append_basic(&a, 'i', &yy);
    send_msg(m);
    bus_pump();
}

static bool append_prop_variant(DIter *parent, const char *prop)
{
    DIter v;
    if (!strcmp(prop, "IsStatusNotifierHostRegistered")) {
        dbus_bool_t b = 1;
        dbus_message_iter_open_container(parent, 'v', "b", &v);
        dbus_message_iter_append_basic(&v, 'b', &b);
        dbus_message_iter_close_container(parent, &v);
    } else if (!strcmp(prop, "ProtocolVersion")) {
        int32_t pv = 0;
        dbus_message_iter_open_container(parent, 'v', "i", &v);
        dbus_message_iter_append_basic(&v, 'i', &pv);
        dbus_message_iter_close_container(parent, &v);
    } else if (!strcmp(prop, "RegisteredStatusNotifierItems")) {
        DIter arr;
        dbus_message_iter_open_container(parent, 'v', "as", &v);
        dbus_message_iter_open_container(&v, 'a', "s", &arr);
        for (int i = 0; i < nitems; i++) {
            char buf[240];
            snprintf(buf, sizeof buf, "%.96s%.128s", items[i].service, items[i].path);
            const char *p = buf;
            dbus_message_iter_append_basic(&arr, 's', &p);
        }
        dbus_message_iter_close_container(&v, &arr);
        dbus_message_iter_close_container(parent, &v);
    } else {
        return false;
    }
    return true;
}

static int handle_watcher(DBusMessage *msg, const char *iface, const char *member, const char *sender)
{
    if (!iface || !member) return DBUS_NOT_YET;
    if (!strcmp(iface, "org.freedesktop.DBus.Introspectable") && !strcmp(member, "Introspect")) {
        reply_string(msg, INTRO_WATCHER);
        return DBUS_HANDLED;
    }
    if (!strcmp(iface, WATCHER_IFACE)) {
        if (!strcmp(member, "RegisterStatusNotifierItem")) {
            DIter it;
            const char *s = NULL;
            if (dbus_message_iter_init(msg, &it) && dbus_message_iter_get_arg_type(&it) == 's') {
                dbus_message_iter_get_basic(&it, &s);
                sni_register(sender, s);
                reply_empty(msg);
            } else {
                reply_error(msg, "org.freedesktop.DBus.Error.InvalidArgs", "expected string");
            }
            return DBUS_HANDLED;
        }
        if (!strcmp(member, "RegisterStatusNotifierHost")) { reply_empty(msg); return DBUS_HANDLED; }
        return DBUS_NOT_YET;
    }
    if (!strcmp(iface, "org.freedesktop.DBus.Properties")) {
        DIter it;
        const char *ifn = NULL, *prop = NULL;
        if (!dbus_message_iter_init(msg, &it) || dbus_message_iter_get_arg_type(&it) != 's') return DBUS_NOT_YET;
        dbus_message_iter_get_basic(&it, &ifn);
        if (!ifn || strcmp(ifn, WATCHER_IFACE)) { reply_error(msg, "org.freedesktop.DBus.Error.UnknownInterface", "unknown interface"); return DBUS_HANDLED; }
        if (!strcmp(member, "Get")) {
            dbus_message_iter_next(&it);
            if (dbus_message_iter_get_arg_type(&it) != 's') return DBUS_NOT_YET;
            dbus_message_iter_get_basic(&it, &prop);
            DBusMessage *r = dbus_message_new_method_return(msg);
            if (!r) return DBUS_HANDLED;
            DIter a;
            dbus_message_iter_init_append(r, &a);
            if (!append_prop_variant(&a, prop)) {
                dbus_message_unref(r);
                reply_error(msg, "org.freedesktop.DBus.Error.UnknownProperty", "unknown property");
            } else {
                send_msg(r);
            }
            return DBUS_HANDLED;
        }
        if (!strcmp(member, "GetAll")) {
            DBusMessage *r = dbus_message_new_method_return(msg);
            if (!r) return DBUS_HANDLED;
            DIter a, arr, ent;
            dbus_message_iter_init_append(r, &a);
            dbus_message_iter_open_container(&a, 'a', "{sv}", &arr);
            static const char *names[] = { "RegisteredStatusNotifierItems", "IsStatusNotifierHostRegistered", "ProtocolVersion" };
            for (int i = 0; i < 3; i++) {
                dbus_message_iter_open_container(&arr, 'e', NULL, &ent);
                dbus_message_iter_append_basic(&ent, 's', &names[i]);
                append_prop_variant(&ent, names[i]);
                dbus_message_iter_close_container(&arr, &ent);
            }
            dbus_message_iter_close_container(&a, &arr);
            send_msg(r);
            return DBUS_HANDLED;
        }
    }
    return DBUS_NOT_YET;
}

static void refetch_sender(const char *sender)
{
    if (!sender) return;
    bool any = false;
    for (int i = 0; i < nitems; i++)
        if (!strcmp(items[i].service, sender)) { sni_fetch(&items[i]); any = true; }
    if (!any)
        for (int i = 0; i < nitems; i++)
            if (items[i].service[0] != ':') sni_fetch(&items[i]);
}

/* ------------------------------------------------------ bus plumbing */

static int on_message(DBusConnection *c, DBusMessage *msg, void *ud)
{
    (void)c; (void)ud;
    int type = dbus_message_get_type(msg);
    const char *path = dbus_message_get_path(msg);
    const char *iface = dbus_message_get_interface(msg);
    const char *member = dbus_message_get_member(msg);

    if (type == MSG_METHOD_CALL && path) {
        if (have_notif && !strcmp(path, NOTIF_PATH)) return handle_notifications(msg, iface, member);
        if (have_sni && !strcmp(path, WATCHER_PATH))
            return handle_watcher(msg, iface, member, dbus_message_get_sender(msg));
        return DBUS_NOT_YET;
    }
    if (type == MSG_SIGNAL && have_sni && iface && member) {
        if (!strcmp(iface, "org.freedesktop.DBus") && !strcmp(member, "NameOwnerChanged")) {
            DIter it;
            const char *name = NULL, *oldo = NULL, *newo = NULL;
            if (dbus_message_iter_init(msg, &it) && dbus_message_iter_get_arg_type(&it) == 's') {
                dbus_message_iter_get_basic(&it, &name);
                dbus_message_iter_next(&it);
                dbus_message_iter_get_basic(&it, &oldo);
                dbus_message_iter_next(&it);
                dbus_message_iter_get_basic(&it, &newo);
                if (name && newo && !*newo)
                    for (int i = nitems - 1; i >= 0; i--)
                        if (!strcmp(items[i].service, name)) item_remove(i);
            }
            return DBUS_HANDLED;
        }
        if (!strcmp(iface, ITEM_IFACE)) {
            if (!strncmp(member, "New", 3)) refetch_sender(dbus_message_get_sender(msg));
            return DBUS_HANDLED;
        }
    }
    return DBUS_NOT_YET;
}

static bool bus_connect(void);

static void reconnect_cb(void *ud)
{
    (void)ud;
    reconnect_tid = 0;
    if (!bus && !bus_connect()) reconnect_tid = timer_add(10000, reconnect_cb, NULL);
}

static void bus_lost(void)
{
    if (!bus) return;
    LOGW("lost the D-Bus session connection; will retry");
    ev_del(bus_fd);
    dbus_connection_close(bus);
    dbus_connection_unref(bus);
    bus = NULL;
    bus_fd = -1;
    have_notif = have_sni = false;
    items_clear();
    panel_tray_changed();
    if (!reconnect_tid) reconnect_tid = timer_add(5000, reconnect_cb, NULL);
}

static void bus_pump(void)
{
    if (!bus || in_pump) return;
    in_pump = true;
    for (int round = 0; round < 8 && bus; round++) {
        if (!dbus_connection_read_write(bus, 0)) { in_pump = false; bus_lost(); return; }
        bool any = dbus_connection_get_dispatch_status(bus) == 0;
        int guard = 0;
        while (bus && dbus_connection_get_dispatch_status(bus) == 0 && guard++ < 256)
            dbus_connection_dispatch(bus);
        if (!any) break;
    }
    in_pump = false;
}

static void bus_cb(int fd, short rev, void *ud)
{
    (void)fd; (void)ud;
    if (rev & (POLLERR | POLLHUP | POLLNVAL)) { bus_lost(); return; }
    bus_pump();
}

static bool bus_connect(void)
{
    if (bus) return true;
    if (!want_notif_g && !want_sni_g) return false;
    if (!getenv("DBUS_SESSION_BUS_ADDRESS")) {
        char p[128];
        snprintf(p, sizeof p, "/run/user/%d/bus", (int)getuid());
        struct stat st;
        if (stat(p, &st) == 0) {
            char addr[160];
            snprintf(addr, sizeof addr, "unix:path=%s", p);
            setenv("DBUS_SESSION_BUS_ADDRESS", addr, 0);
        } else {
            LOGW("no D-Bus session bus found: notifications and SNI tray disabled");
            return false;
        }
    }
    if (!load_lib()) return false;

    DBusError e;
    dbus_error_init(&e);
    DBusConnection *c = dbus_bus_get_private(0, &e);
    if (!c) {
        LOGW("cannot connect to the session bus: %s", e.message ? e.message : "?");
        dbus_error_free(&e);
        return false;
    }
    dbus_connection_set_exit_on_disconnect(c, 0);
    int fd = -1;
    if (!dbus_connection_get_unix_fd(c, &fd) || fd < 0) {
        LOGE("cannot get D-Bus socket");
        dbus_connection_close(c);
        dbus_connection_unref(c);
        return false;
    }
    bus = c;
    bus_fd = fd;
    dbus_connection_add_filter(bus, on_message, NULL, NULL);

    if (want_notif_g) {
        int r = dbus_bus_request_name(bus, NOTIF_IFACE, 4 /* DO_NOT_QUEUE */, &e);
        have_notif = (r == 1 || r == 4);
        if (!have_notif) LOGI("another notification daemon is running; not taking over (code %d)", r);
        if (dbus_error_is_set(&e)) dbus_error_free(&e);
    }
    if (want_sni_g) {
        int r = dbus_bus_request_name(bus, WATCHER_IFACE, 4, &e);
        have_sni = (r == 1 || r == 4);
        if (!have_sni) LOGI("another StatusNotifierWatcher is running; SNI tray disabled (code %d)", r);
        if (dbus_error_is_set(&e)) dbus_error_free(&e);
        if (have_sni) {
            dbus_bus_add_match(bus, "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged'", &e);
            if (dbus_error_is_set(&e)) dbus_error_free(&e);
            dbus_bus_add_match(bus, "type='signal',interface='" ITEM_IFACE "'", &e);
            if (dbus_error_is_set(&e)) dbus_error_free(&e);
        }
    }
    if (!have_notif && !have_sni) {
        dbus_connection_close(bus);
        dbus_connection_unref(bus);
        bus = NULL;
        bus_fd = -1;
        return false;
    }
    ev_add(bus_fd, POLLIN, bus_cb, NULL);
    if (have_sni) emit_watcher_signal("StatusNotifierHostRegistered", NULL);
    LOGI("D-Bus ready (notifications=%d, sni=%d)", have_notif, have_sni);
    bus_pump();
    return true;
}

bool nbus_init(bool want_notifications, bool want_sni)
{
    want_notif_g = want_notifications;
    want_sni_g = want_sni;
    bool ok = bus_connect();
    if (!ok && !bus && (want_notifications || want_sni) && !reconnect_tid && getenv("DBUS_SESSION_BUS_ADDRESS"))
        reconnect_tid = timer_add(10000, reconnect_cb, NULL);
    return ok;
}

bool nbus_has_notifications(void) { return bus && have_notif; }
bool nbus_has_sni(void) { return bus && have_sni; }

void nbus_shutdown(void)
{
    timer_cancel(reconnect_tid);
    reconnect_tid = 0;
    if (bus) {
        ev_del(bus_fd);
        dbus_connection_close(bus);
        dbus_connection_unref(bus);
        bus = NULL;
    }
    have_notif = have_sni = false;
    items_clear();
}
