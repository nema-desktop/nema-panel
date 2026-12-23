/* Nema Panel - a small, robust X11 panel for the Nema Desktop (IceWM based).
 *
 *  - EWMH taskbar, workspaces, pinned launchers
 *  - XEmbed system tray + StatusNotifierItem tray
 *  - notifications server, indicators (volume, network, battery, layout, clock)
 *  - single threaded poll() loop: nothing in here blocks on slow things
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "nema.h"

#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <cairo/cairo-xlib.h>

#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef HAVE_PANGO
#include <pango/pangocairo.h>
#endif

/* ------------------------------------------------------------ atoms */

#define ATOM_LIST(X) \
    X(_NET_CLIENT_LIST) X(_NET_ACTIVE_WINDOW) X(_NET_CURRENT_DESKTOP) X(_NET_NUMBER_OF_DESKTOPS) \
    X(_NET_DESKTOP_NAMES) X(_NET_WM_DESKTOP) X(_NET_WM_NAME) X(_NET_WM_ICON) X(_NET_WM_STATE) \
    X(_NET_WM_STATE_HIDDEN) X(_NET_WM_STATE_SKIP_TASKBAR) X(_NET_WM_STATE_DEMANDS_ATTENTION) \
    X(_NET_WM_STATE_MAXIMIZED_VERT) X(_NET_WM_STATE_MAXIMIZED_HORZ) X(_NET_WM_STATE_ABOVE) \
    X(_NET_WM_STATE_STICKY) X(_NET_WM_WINDOW_TYPE) X(_NET_WM_WINDOW_TYPE_DOCK) \
    X(_NET_WM_WINDOW_TYPE_DESKTOP) X(_NET_WM_WINDOW_TYPE_SPLASH) X(_NET_WM_WINDOW_TYPE_NOTIFICATION) \
    X(_NET_WM_WINDOW_TYPE_TOOLTIP) X(_NET_WM_WINDOW_TYPE_MENU) X(_NET_WM_WINDOW_TYPE_DROPDOWN_MENU) \
    X(_NET_WM_WINDOW_TYPE_POPUP_MENU) X(_NET_WM_WINDOW_TYPE_COMBO) X(_NET_WM_WINDOW_TYPE_DND) \
    X(_NET_WM_STRUT) X(_NET_WM_STRUT_PARTIAL) X(_NET_WM_PID) X(_NET_CLOSE_WINDOW) X(UTF8_STRING) \
    X(WM_CHANGE_STATE) X(_XEMBED) X(_XEMBED_INFO) X(MANAGER) X(_NET_SYSTEM_TRAY_OPCODE) \
    X(_NET_SYSTEM_TRAY_ORIENTATION) X(_NET_SYSTEM_TRAY_VISUAL) X(WM_PROTOCOLS) X(WM_DELETE_WINDOW)

#define X_ENUM(n) A_##n,
#define X_NAME(n) #n,
enum { ATOM_LIST(X_ENUM) A__COUNT };
static const char *atom_names[] = { ATOM_LIST(X_NAME) };
#define ATOM(n) at[A_##n]

static Display *dpy;
static int      scr;
static Window   root;
static Atom     at[A__COUNT];
static Atom     a_tray_sel, a_cm_sel;

/* ----------------------------------------------------------- globals */

typedef struct { uint32_t bg, fg, dim, accent, hover, danger; } Theme;
static const struct { const char *name; Theme t; } THEMES[] = {
    { "nema",  { 0x1b2430, 0xe8eef5, 0x8a97a6, 0x2fb7a4, 0x2b394a, 0xe5484d } },
    { "dark",  { 0x202020, 0xf0f0f0, 0x909090, 0x3584e4, 0x333333, 0xe5484d } },
    { "light", { 0xf2f2f2, 0x202020, 0x707070, 0x1c71d8, 0xdcdcdc, 0xc01c28 } },
    { "nord",  { 0x2e3440, 0xeceff4, 0x8f99ad, 0x88c0d0, 0x3b4252, 0xbf616a } },
};

static Config   cfg;
static State    stt;
static Theme    th;
static double   g_scale = 1.0;
static Visual  *g_vis;
static int      g_depth;
static Colormap g_cmap;
static bool     g_argb;
static bool     g_dirty = true;
static bool     g_keygrab_failed;
static int      xkb_event = -1;

#define PX(v) ((int)((v) * g_scale + 0.5))
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static void mark_dirty(void) { g_dirty = true; }

static void set_rgb(cairo_t *cr, uint32_t c, double a)
{
    cairo_set_source_rgba(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0, a);
}

static void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r)
{
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

/* -------------------------------------------------------- X helpers */

static int x_error(Display *d, XErrorEvent *e)
{
    char t[80];
    XGetErrorText(d, e->error_code, t, sizeof t);
    LOGD("X error: %s (request %d.%d, resource 0x%lx)", t, e->request_code, e->minor_code, e->resourceid);
    if (e->request_code == 33 /* X_GrabKey */) g_keygrab_failed = true;
    return 0;
}

static char g_sock_path[256];

static int x_io_error(Display *d)
{
    (void)d;
    LOGE("lost the connection to the X server; exiting");
    if (g_sock_path[0]) unlink(g_sock_path);
    _exit(0);
}

/* Returns an XFree()-able buffer or NULL. For format 32, data is an array of long. */
static void *get_prop(Window w, Atom prop, Atom type, long maxlen, unsigned long *n)
{
    Atom rt;
    int rf;
    unsigned long items = 0, after = 0;
    unsigned char *data = NULL;
    *n = 0;
    if (XGetWindowProperty(dpy, w, prop, 0, maxlen, False, type, &rt, &rf, &items, &after, &data) != Success || !data)
        return NULL;
    if (rt == None || items == 0) { XFree(data); return NULL; }
    *n = items;
    return data;
}

static bool get_cardinal(Window w, Atom prop, unsigned long *out)
{
    unsigned long n;
    unsigned long *d = get_prop(w, prop, XA_CARDINAL, 1, &n);
    if (!d) return false;
    *out = d[0];
    XFree(d);
    return true;
}

static void send_root_msg(Window w, Atom type, long d0, long d1, long d2, long d3, long d4)
{
    XEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.xclient.type = ClientMessage;
    ev.xclient.window = w;
    ev.xclient.message_type = type;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = d0;
    ev.xclient.data.l[1] = d1;
    ev.xclient.data.l[2] = d2;
    ev.xclient.data.l[3] = d3;
    ev.xclient.data.l[4] = d4;
    XSendEvent(dpy, root, False, SubstructureRedirectMask | SubstructureNotifyMask, &ev);
}

static void get_text_prop(Window w, char *out, size_t n)
{
    out[0] = 0;
    unsigned long cnt;
    char *d = get_prop(w, ATOM(_NET_WM_NAME), ATOM(UTF8_STRING), 512, &cnt);
    if (d) {
        str_copy(out, n, d);
        XFree(d);
        return;
    }
    char *name = NULL;
    if (XFetchName(dpy, w, &name) && name) {            /* Latin-1 -> UTF-8 */
        size_t o = 0;
        for (const unsigned char *p = (const unsigned char *)name; *p && o + 3 < n; p++) {
            if (*p < 0x80) out[o++] = (char)*p;
            else { out[o++] = (char)(0xC0 | (*p >> 6)); out[o++] = (char)(0x80 | (*p & 0x3F)); }
        }
        out[o] = 0;
        XFree(name);
    }
}

/* ------------------------------------------------------------ theme */

static void theme_apply(void)
{
    const Theme *base = &THEMES[0].t;
    for (int i = 0; i < COUNT(THEMES); i++)
        if (!strcasecmp(cfg.theme, THEMES[i].name)) base = &THEMES[i].t;
    th = *base;
    if (cfg.has_bg) th.bg = cfg.bg;
    if (cfg.has_fg) th.fg = cfg.fg;
    if (cfg.has_accent) th.accent = cfg.accent;
}

static double detect_scale(void)
{
    if (cfg.scale > 0.1) return cfg.scale;
    double dpi = 0;
    char *rm = XResourceManagerString(dpy);
    if (rm) {
        const char *p = strstr(rm, "Xft.dpi:");
        if (p) dpi = atof(p + 8);
    }
    if (dpi < 40) {
        int mm = DisplayWidthMM(dpy, scr);
        if (mm > 0) dpi = DisplayWidth(dpy, scr) * 25.4 / mm;
    }
    if (dpi < 40) dpi = 96;
    double s = dpi / 96.0;
    if (s < 1.0) s = 1.0;
    if (s > 4.0) s = 4.0;
    return floor(s * 4.0 + 0.5) / 4.0;
}

/* ------------------------------------------------------------- text */

static cairo_t *meas_cr;
static cairo_t *measure_ctx(void)
{
    if (!meas_cr) {
        cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_A8, 8, 8);
        meas_cr = cairo_create(s);
        cairo_surface_destroy(s);
    }
    return meas_cr;
}

#ifdef HAVE_PANGO
static PangoLayout *make_layout(cairo_t *cr, const char *s, double px, bool bold, double maxw)
{
    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, "Sans");
    pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
    if (bold) pango_font_description_set_weight(fd, PANGO_WEIGHT_BOLD);
    pango_layout_set_font_description(l, fd);
    pango_font_description_free(fd);
    pango_layout_set_text(l, s, -1);
    if (maxw > 0) {
        pango_layout_set_width(l, (int)(maxw * PANGO_SCALE));
        pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
    }
    return l;
}

static double text_w(const char *s, double px, bool bold)
{
    PangoLayout *l = make_layout(measure_ctx(), s, px, bold, 0);
    int w, h;
    pango_layout_get_pixel_size(l, &w, &h);
    g_object_unref(l);
    return w;
}

/* align: 0 left, 1 centre, 2 right; x is the anchor, cy the vertical centre */
static void text_draw(cairo_t *cr, const char *s, double x, double cy, double maxw, double px,
                      bool bold, uint32_t col, double alpha, int align)
{
    if (!s || !*s) return;
    PangoLayout *l = make_layout(cr, s, px, bold, maxw);
    int w, h;
    pango_layout_get_pixel_size(l, &w, &h);
    double x0 = align == 1 ? x - w / 2.0 : align == 2 ? x - w : x;
    cairo_save(cr);
    set_rgb(cr, col, alpha);
    cairo_move_to(cr, x0, cy - h / 2.0);
    pango_cairo_show_layout(cr, l);
    cairo_new_path(cr);          /* move_to above leaves a current point; a later arc/line_to would draw a stray line from it */
    cairo_restore(cr);
    g_object_unref(l);
}
#else
static void toy_font(cairo_t *cr, double px, bool bold)
{
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, px);
}

static double text_w(const char *s, double px, bool bold)
{
    cairo_t *cr = measure_ctx();
    cairo_text_extents_t e;
    toy_font(cr, px, bold);
    cairo_text_extents(cr, s, &e);
    return e.x_advance;
}

static void text_draw(cairo_t *cr, const char *s, double x, double cy, double maxw, double px,
                      bool bold, uint32_t col, double alpha, int align)
{
    if (!s || !*s) return;
    char buf[512];
    str_copy(buf, sizeof buf, s);
    toy_font(cr, px, bold);
    cairo_text_extents_t e;
    cairo_text_extents(cr, buf, &e);
    if (maxw > 0 && e.x_advance > maxw) {                  /* ellipsize on UTF-8 boundaries */
        size_t len = strlen(buf);
        while (len > 0) {
            len--;
            while (len > 0 && ((unsigned char)buf[len] & 0xC0) == 0x80) len--;
            char tmp[520];
            memcpy(tmp, buf, len);
            strcpy(tmp + len, "\xE2\x80\xA6");
            cairo_text_extents(cr, tmp, &e);
            if (e.x_advance <= maxw) { str_copy(buf, sizeof buf, tmp); break; }
        }
        if (len == 0) return;
    }
    double w = e.x_advance;
    double x0 = align == 1 ? x - w / 2.0 : align == 2 ? x - w : x;
    cairo_font_extents_t fe;
    cairo_font_extents(cr, &fe);
    cairo_save(cr);
    set_rgb(cr, col, alpha);
    cairo_move_to(cr, x0, cy + (fe.ascent - fe.descent) / 2.0);
    cairo_show_text(cr, buf);
    cairo_new_path(cr);
    cairo_restore(cr);
}
#endif

/* ------------------------------------------------- vector icon glyphs */

static void glyph_speaker(cairo_t *cr, double x, double y, double s, uint32_t col, int pct, bool muted)
{
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, s, s);
    set_rgb(cr, col, muted ? 0.6 : 1.0);
    cairo_move_to(cr, 0.12, 0.38);
    cairo_line_to(cr, 0.30, 0.38);
    cairo_line_to(cr, 0.55, 0.17);
    cairo_line_to(cr, 0.55, 0.83);
    cairo_line_to(cr, 0.30, 0.62);
    cairo_line_to(cr, 0.12, 0.62);
    cairo_close_path(cr);
    cairo_fill(cr);
    cairo_set_line_width(cr, 0.07);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    if (muted) {
        cairo_move_to(cr, 0.68, 0.38); cairo_line_to(cr, 0.92, 0.62);
        cairo_move_to(cr, 0.92, 0.38); cairo_line_to(cr, 0.68, 0.62);
        cairo_stroke(cr);
    } else {
        int waves = pct < 1 ? 0 : pct < 34 ? 1 : pct < 67 ? 2 : 3;
        for (int i = 0; i < waves; i++) {
            cairo_new_path(cr);
            cairo_arc(cr, 0.52, 0.5, 0.16 + 0.14 * i, -0.75, 0.75);
            cairo_stroke(cr);
        }
    }
    cairo_restore(cr);
}

static void glyph_wifi(cairo_t *cr, double x, double y, double s, uint32_t col, int strength, bool slash)
{
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, s, s);
    cairo_set_line_width(cr, 0.09);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    for (int i = 0; i < 3; i++) {
        bool lit = strength >= 20 + i * 28;
        set_rgb(cr, col, lit ? 1.0 : 0.3);
        cairo_new_path(cr);
        cairo_arc(cr, 0.5, 0.86, 0.22 + 0.2 * i, -M_PI * 0.80, -M_PI * 0.20);
        cairo_stroke(cr);
    }
    set_rgb(cr, col, 1.0);
    cairo_new_path(cr);
    cairo_arc(cr, 0.5, 0.86, 0.065, 0, 2 * M_PI);
    cairo_fill(cr);
    if (slash) {
        cairo_set_line_width(cr, 0.09);
        cairo_move_to(cr, 0.12, 0.12);
        cairo_line_to(cr, 0.88, 0.92);
        cairo_stroke(cr);
    }
    cairo_restore(cr);
}

static void glyph_ethernet(cairo_t *cr, double x, double y, double s, uint32_t col)
{
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, s, s);
    set_rgb(cr, col, 1.0);
    cairo_set_line_width(cr, 0.08);
    rounded_rect(cr, 0.18, 0.14, 0.64, 0.42, 0.06);
    cairo_stroke(cr);
    for (int i = 0; i < 3; i++) { cairo_rectangle(cr, 0.30 + i * 0.16, 0.24, 0.06, 0.14); cairo_fill(cr); }
    cairo_move_to(cr, 0.5, 0.56); cairo_line_to(cr, 0.5, 0.78);
    cairo_move_to(cr, 0.28, 0.78); cairo_line_to(cr, 0.72, 0.78);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static void glyph_battery(cairo_t *cr, double x, double y, double s, uint32_t col, uint32_t low, int pct, bool charging)
{
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, s, s);
    set_rgb(cr, col, 1.0);
    cairo_set_line_width(cr, 0.07);
    rounded_rect(cr, 0.06, 0.30, 0.78, 0.40, 0.06);
    cairo_stroke(cr);
    cairo_rectangle(cr, 0.86, 0.42, 0.07, 0.16);
    cairo_fill(cr);
    set_rgb(cr, pct <= 15 && !charging ? low : col, 1.0);
    double fw = 0.64 * pct / 100.0;
    if (fw < 0.03) fw = 0.03;
    cairo_rectangle(cr, 0.13, 0.37, fw, 0.26);
    cairo_fill(cr);
    if (charging) {
        cairo_set_source_rgba(cr, 0, 0, 0, 0.75);
        cairo_move_to(cr, 0.50, 0.26); cairo_line_to(cr, 0.34, 0.52); cairo_line_to(cr, 0.46, 0.52);
        cairo_line_to(cr, 0.40, 0.74); cairo_line_to(cr, 0.60, 0.46); cairo_line_to(cr, 0.48, 0.46);
        cairo_close_path(cr);
        cairo_fill(cr);
    }
    cairo_restore(cr);
}

static void glyph_power(cairo_t *cr, double x, double y, double s, uint32_t col)
{
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, s, s);
    set_rgb(cr, col, 1.0);
    cairo_set_line_width(cr, 0.10);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_new_path(cr);
    cairo_arc(cr, 0.5, 0.54, 0.30, -M_PI / 2 + 0.65, -M_PI / 2 + 2 * M_PI - 0.65);
    cairo_stroke(cr);
    cairo_move_to(cr, 0.5, 0.14);
    cairo_line_to(cr, 0.5, 0.50);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static void glyph_bell(cairo_t *cr, double x, double y, double s, uint32_t col, bool dnd)
{
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, s, s);
    set_rgb(cr, col, dnd ? 0.55 : 1.0);
    cairo_move_to(cr, 0.20, 0.72);
    cairo_curve_to(cr, 0.28, 0.64, 0.30, 0.54, 0.30, 0.42);
    cairo_curve_to(cr, 0.30, 0.26, 0.40, 0.18, 0.50, 0.18);
    cairo_curve_to(cr, 0.60, 0.18, 0.70, 0.26, 0.70, 0.42);
    cairo_curve_to(cr, 0.70, 0.54, 0.72, 0.64, 0.80, 0.72);
    cairo_close_path(cr);
    cairo_fill(cr);
    cairo_arc(cr, 0.5, 0.80, 0.07, 0, M_PI);
    cairo_fill(cr);
    if (dnd) {
        cairo_set_line_width(cr, 0.08);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_move_to(cr, 0.14, 0.14);
        cairo_line_to(cr, 0.88, 0.88);
        cairo_stroke(cr);
    }
    cairo_restore(cr);
}

static void glyph_chevron(cairo_t *cr, double x, double y, double s, uint32_t col, bool left)
{
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, s, s);
    set_rgb(cr, col, 1.0);
    cairo_set_line_width(cr, 0.1);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    if (left) { cairo_move_to(cr, 0.62, 0.25); cairo_line_to(cr, 0.38, 0.5); cairo_line_to(cr, 0.62, 0.75); }
    else      { cairo_move_to(cr, 0.38, 0.25); cairo_line_to(cr, 0.62, 0.5); cairo_line_to(cr, 0.38, 0.75); }
    cairo_stroke(cr);
    cairo_restore(cr);
}

static void glyph_start(cairo_t *cr, double x, double y, double s, uint32_t col)
{
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, s, s);
    set_rgb(cr, col, 1.0);
    for (int i = 0; i < 2; i++)
        for (int j = 0; j < 2; j++) {
            rounded_rect(cr, 0.14 + i * 0.38, 0.14 + j * 0.38, 0.34, 0.34, 0.08);
            cairo_fill(cr);
        }
    cairo_restore(cr);
}

/* Draws an icon surface scaled into a size x size box. */
static void draw_surface(cairo_t *cr, cairo_surface_t *s, double x, double y, double size)
{
    int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
    if (w <= 0 || h <= 0) return;
    double k = size / (w > h ? w : h);
    cairo_save(cr);
    cairo_translate(cr, x + (size - w * k) / 2, y + (size - h * k) / 2);
    cairo_scale(cr, k, k);
    cairo_set_source_surface(cr, s, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_paint(cr);
    cairo_restore(cr);
}

/* Fallback when an application has no icon: a coloured disc with its first letter. */
static void draw_letter_icon(cairo_t *cr, const char *name, double x, double y, double size)
{
    unsigned h = 5381;
    for (const char *p = name; *p; p++) h = h * 33 + (unsigned char)*p;
    double r = 0.35 + (h & 0xFF) / 700.0, g = 0.35 + ((h >> 8) & 0xFF) / 700.0, b = 0.35 + ((h >> 16) & 0xFF) / 700.0;
    cairo_save(cr);
    cairo_set_source_rgba(cr, r, g, b, 1);
    rounded_rect(cr, x, y, size, size, size * 0.25);
    cairo_fill(cr);
    cairo_restore(cr);
    char letter[8] = { 0 };
    const unsigned char *p = (const unsigned char *)name;
    if (*p) {
        size_t n = (*p < 0x80) ? 1 : (*p >= 0xF0) ? 4 : (*p >= 0xE0) ? 3 : 2;
        for (size_t i = 0; i < n && p[i]; i++) letter[i] = (char)p[i];
        if (n == 1) letter[0] = (char)toupper(letter[0]);
        text_draw(cr, letter, x + size / 2, y + size / 2, 0, size * 0.55, true, 0xffffff, 1.0, 1);
    }
}

/* ======================================================================
 *  Window list (EWMH), desktops, keyboard layout, indicators
 * ====================================================================== */

typedef struct {
    Window w;
    char title[160], cls[64], inst[64];
    unsigned long desktop, pid;
    bool skip, hidden, urgent, maximized;
    cairo_surface_t *icon;
} Client;

#define MAX_CLIENTS 256
#define STICKY 0xFFFFFFFFUL
static Client clients[MAX_CLIENTS];
static int    nclients;
static Window active_win;
static unsigned long cur_desktop, ndesktops = 1;
static char   dnames[32][32];

static bool is_own_window(Window w);

static uint32_t contrast(uint32_t c)
{
    double l = 0.299 * ((c >> 16) & 255) + 0.587 * ((c >> 8) & 255) + 0.114 * (c & 255);
    return l > 150 ? 0x101418 : 0xffffff;
}

static void client_load_title(Client *c) { get_text_prop(c->w, c->title, sizeof c->title); }

static void client_load_class(Client *c)
{
    XClassHint ch;
    c->cls[0] = c->inst[0] = 0;
    if (XGetClassHint(dpy, c->w, &ch)) {
        if (ch.res_class) { str_copy(c->cls, sizeof c->cls, ch.res_class); XFree(ch.res_class); }
        if (ch.res_name) { str_copy(c->inst, sizeof c->inst, ch.res_name); XFree(ch.res_name); }
    }
}

static void client_load_state(Client *c)
{
    unsigned long n;
    c->hidden = c->skip = c->urgent = c->maximized = false;
    Atom *a = get_prop(c->w, ATOM(_NET_WM_STATE), XA_ATOM, 64, &n);
    if (!a) return;
    for (unsigned long i = 0; i < n; i++) {
        if (a[i] == ATOM(_NET_WM_STATE_HIDDEN)) c->hidden = true;
        else if (a[i] == ATOM(_NET_WM_STATE_SKIP_TASKBAR)) c->skip = true;
        else if (a[i] == ATOM(_NET_WM_STATE_DEMANDS_ATTENTION)) c->urgent = true;
        else if (a[i] == ATOM(_NET_WM_STATE_MAXIMIZED_VERT)) c->maximized = true;
    }
    XFree(a);
    XWMHints *h = XGetWMHints(dpy, c->w);
    if (h) {
        if (h->flags & XUrgencyHint) c->urgent = true;
        XFree(h);
    }
}

static bool window_type_skipped(Window w)
{
    unsigned long n;
    Atom *a = get_prop(w, ATOM(_NET_WM_WINDOW_TYPE), XA_ATOM, 16, &n);
    if (!a) return false;
    Atom t = a[0];
    bool skip = t == ATOM(_NET_WM_WINDOW_TYPE_DOCK) || t == ATOM(_NET_WM_WINDOW_TYPE_DESKTOP) ||
                t == ATOM(_NET_WM_WINDOW_TYPE_SPLASH) || t == ATOM(_NET_WM_WINDOW_TYPE_NOTIFICATION) ||
                t == ATOM(_NET_WM_WINDOW_TYPE_TOOLTIP) || t == ATOM(_NET_WM_WINDOW_TYPE_MENU) ||
                t == ATOM(_NET_WM_WINDOW_TYPE_DROPDOWN_MENU) || t == ATOM(_NET_WM_WINDOW_TYPE_POPUP_MENU) ||
                t == ATOM(_NET_WM_WINDOW_TYPE_COMBO) || t == ATOM(_NET_WM_WINDOW_TYPE_DND);
    XFree(a);
    return skip;
}

static void client_load_desktop(Client *c)
{
    unsigned long v;
    c->desktop = get_cardinal(c->w, ATOM(_NET_WM_DESKTOP), &v) ? v : STICKY;
}

static void client_load_icon(Client *c)
{
    if (c->icon) { cairo_surface_destroy(c->icon); c->icon = NULL; }
    unsigned long n;
    unsigned long *d = get_prop(c->w, ATOM(_NET_WM_ICON), XA_CARDINAL, 1 << 18, &n);
    if (!d) return;
    unsigned long pos = 0, bw = 0, bh = 0, bpos = 0;
    unsigned want = (unsigned)PX(24);
    while (pos + 2 <= n) {
        unsigned long w = d[pos], h = d[pos + 1];
        if (w == 0 || h == 0 || w > 512 || h > 512 || pos + 2 + w * h > n) break;
        bool better = bw == 0 || (bw < want && w > bw) || (w >= want && w < bw);
        if (better) { bw = w; bh = h; bpos = pos + 2; }
        pos += 2 + w * h;
    }
    if (bw) {
        uint32_t *px = malloc(bw * bh * 4);
        if (px) {
            for (unsigned long i = 0; i < bw * bh; i++) px[i] = (uint32_t)d[bpos + i];
            c->icon = icon_from_argb32(px, (int)bw, (int)bh);
            free(px);
        }
    }
    XFree(d);
}

static void client_init(Client *c, Window w)
{
    memset(c, 0, sizeof *c);
    c->w = w;
    XSelectInput(dpy, w, PropertyChangeMask);
    client_load_title(c);
    client_load_class(c);
    client_load_state(c);
    client_load_desktop(c);
    client_load_icon(c);
    unsigned long pid;
    c->pid = get_cardinal(w, ATOM(_NET_WM_PID), &pid) ? pid : 0;
    if (window_type_skipped(w)) c->skip = true;
}

static void clients_update(void)
{
    static Client scratch[MAX_CLIENTS];
    unsigned long n;
    Window *list = get_prop(root, ATOM(_NET_CLIENT_LIST), XA_WINDOW, MAX_CLIENTS, &n);
    int nn = 0;
    for (unsigned long i = 0; list && i < n && nn < MAX_CLIENTS; i++) {
        Window w = list[i];
        if (is_own_window(w)) continue;
        int found = -1;
        for (int k = 0; k < nclients; k++) if (clients[k].w == w) { found = k; break; }
        if (found >= 0) { scratch[nn++] = clients[found]; clients[found].w = 0; clients[found].icon = NULL; }
        else client_init(&scratch[nn++], w);
    }
    if (list) XFree(list);
    for (int k = 0; k < nclients; k++)
        if (clients[k].icon) cairo_surface_destroy(clients[k].icon);
    memcpy(clients, scratch, (size_t)nn * sizeof(Client));
    nclients = nn;
    mark_dirty();
}

static int client_index(Window w)
{
    for (int i = 0; i < nclients; i++) if (clients[i].w == w) return i;
    return -1;
}

static void desktops_update(void)
{
    unsigned long v;
    ndesktops = get_cardinal(root, ATOM(_NET_NUMBER_OF_DESKTOPS), &v) ? v : 1;
    if (ndesktops < 1) ndesktops = 1;
    if (ndesktops > 32) ndesktops = 32;
    cur_desktop = get_cardinal(root, ATOM(_NET_CURRENT_DESKTOP), &v) ? v : 0;
    if (cur_desktop >= ndesktops) cur_desktop = 0;
    for (unsigned long i = 0; i < 32; i++) snprintf(dnames[i], sizeof dnames[i], "%lu", i + 1);
    unsigned long n;
    char *names = get_prop(root, ATOM(_NET_DESKTOP_NAMES), ATOM(UTF8_STRING), 512, &n);
    if (names) {
        unsigned long off = 0;
        for (int i = 0; i < 32 && off < n; i++) {
            if (names[off]) str_copy(dnames[i], sizeof dnames[i], names + off);
            off += strlen(names + off) + 1;
        }
        XFree(names);
    }
    mark_dirty();
}

static void active_update(void)
{
    unsigned long n;
    Window *w = get_prop(root, ATOM(_NET_ACTIVE_WINDOW), XA_WINDOW, 1, &n);
    active_win = w ? w[0] : 0;
    if (w) XFree(w);
    mark_dirty();
}

static bool client_visible(const Client *c)
{
    return !c->skip && (cfg.all_workspaces || c->desktop == cur_desktop || c->desktop == STICKY);
}

/* ------------------------------------------------- keyboard layout */

static int  kbd_ngroups, kbd_group;
static char kbd_code[4][8] = { "G1", "G2", "G3", "G4" };
static char kbd_name[4][48];

static void kbd_short(const char *name, char *out, size_t n)
{
    static const struct { const char *name, *code; } map[] = {
        { "English", "EN" }, { "Arabic", "AR" }, { "French", "FR" }, { "German", "DE" }, { "Spanish", "ES" },
        { "Russian", "RU" }, { "Turkish", "TR" }, { "Persian", "FA" }, { "Italian", "IT" }, { "Portuguese", "PT" },
        { "Hebrew", "HE" }, { "Chinese", "ZH" }, { "Japanese", "JA" }, { "Korean", "KO" }, { "Greek", "EL" },
        { "Ukrainian", "UK" }, { "Polish", "PL" }, { "Dutch", "NL" }, { "Hindi", "HI" }, { "Urdu", "UR" },
    };
    for (int i = 0; i < COUNT(map); i++)
        if (!strncasecmp(name, map[i].name, strlen(map[i].name))) { str_copy(out, n, map[i].code); return; }
    size_t o = 0;
    for (const char *p = name; *p && o < 2; p++)
        if (isascii((unsigned char)*p) && isalpha((unsigned char)*p)) out[o++] = (char)toupper((unsigned char)*p);
    out[o] = 0;
    if (!o) str_copy(out, n, "??");
}

static void kbd_reload(void)
{
    XkbDescPtr d = XkbAllocKeyboard();
    if (!d) return;
    if (XkbGetNames(dpy, XkbGroupNamesMask, d) == Success && d->names) {
        int cnt = 0;
        for (int i = 0; i < XkbNumKbdGroups && i < 4; i++) {
            Atom a = d->names->groups[i];
            if (!a) continue;
            char *nm = XGetAtomName(dpy, a);
            if (nm) { kbd_short(nm, kbd_code[i], sizeof kbd_code[i]); str_copy(kbd_name[i], sizeof kbd_name[i], nm); XFree(nm); cnt = i + 1; }
        }
        kbd_ngroups = cnt;
    }
    XkbFreeNames(d, XkbGroupNamesMask, True);
    XkbFreeKeyboard(d, 0, True);
    XkbStateRec s;
    if (XkbGetState(dpy, XkbUseCoreKbd, &s) == Success) kbd_group = s.group;
    mark_dirty();
}

static void kbd_init(void)
{
    int opcode, err, major = XkbMajorVersion, minor = XkbMinorVersion;
    if (!XkbQueryExtension(dpy, &opcode, &xkb_event, &err, &major, &minor)) { xkb_event = -1; return; }
    XkbSelectEvents(dpy, XkbUseCoreKbd, XkbNewKeyboardNotifyMask | XkbNamesNotifyMask | XkbStateNotifyMask,
                    XkbNewKeyboardNotifyMask | XkbNamesNotifyMask | XkbStateNotifyMask);
    XkbSelectEventDetails(dpy, XkbUseCoreKbd, XkbStateNotify, XkbAllStateComponentsMask, XkbGroupStateMask);
    kbd_reload();
}

static void kbd_next(void)
{
    if (kbd_ngroups > 1) XkbLockGroup(dpy, XkbUseCoreKbd, (unsigned)((kbd_group + 1) % kbd_ngroups));
}

static void kbd_prev(void)
{
    if (kbd_ngroups > 1) XkbLockGroup(dpy, XkbUseCoreKbd, (unsigned)((kbd_group + kbd_ngroups - 1) % kbd_ngroups));
}

static void kbd_set(int g)
{
    if (g >= 0 && g < kbd_ngroups) XkbLockGroup(dpy, XkbUseCoreKbd, (unsigned)g);
}

/* ---- layout management: list, add, remove (setxkbmap) and keep panel.conf in sync ----
 * Nothing else is needed for this: no helper package. XKB keeps the layouts as "groups";
 * the panel reads them, switches between them, and (when asked) changes the list with
 * setxkbmap. The list is saved as kbd_layouts in panel.conf and re-applied at the next
 * start, so it survives X server resets and sessions that never configured a second layout. */

static const char *T(const char *en, const char *ar);
static void toast_message(const char *summary, const char *body);

#define KBD_MAX 4
typedef struct { int n; char lay[KBD_MAX][32]; char var[KBD_MAX][32]; } KbdSet;

static char kbd_layout[160], kbd_variant[160], kbd_opts[320];   /* from "setxkbmap -query" */
static bool kbd_known;

/* A layout list is "us,ara(azerty)": a code, optionally followed by its variant in brackets. */
static void kbd_split(const char *layouts, const char *variants, KbdSet *k)
{
    memset(k, 0, sizeof *k);
    char l[200];
    str_copy(l, sizeof l, layouts ? layouts : "");
    bool inl[KBD_MAX] = { false };
    char *sp = NULL;
    for (char *t = strtok_r(l, ",", &sp); t && k->n < KBD_MAX; t = strtok_r(NULL, ",", &sp)) {
        str_trim(t);
        if (!*t) continue;
        char *par = strchr(t, '(');
        if (par) {
            *par++ = 0;
            char *e = strchr(par, ')');
            if (e) *e = 0;
            str_trim(par);
            str_copy(k->var[k->n], sizeof k->var[0], par);
            inl[k->n] = true;
            str_trim(t);
        }
        str_copy(k->lay[k->n], sizeof k->lay[0], t);
        k->n++;
    }
    const char *v = variants ? variants : "";
    for (int i = 0; i < KBD_MAX; i++) {                 /* positional: empty entries are allowed */
        const char *c = strchr(v, ',');
        size_t len = c ? (size_t)(c - v) : strlen(v);
        char tmp[sizeof k->var[0]];
        if (len >= sizeof tmp) len = sizeof tmp - 1;
        memcpy(tmp, v, len);
        tmp[len] = 0;
        str_trim(tmp);
        if (i < k->n && !inl[i]) str_copy(k->var[i], sizeof k->var[0], tmp);
        if (!c) break;
        v = c + 1;
    }
}

static void kbd_join(const KbdSet *k, char *lay, size_t ln, char *var, size_t vn)
{
    lay[0] = var[0] = 0;
    bool anyvar = false;
    for (int i = 0; i < k->n; i++) {
        size_t l = strlen(lay), v = strlen(var);
        snprintf(lay + l, ln - l, "%s%s", i ? "," : "", k->lay[i]);
        snprintf(var + v, vn - v, "%s%s", i ? "," : "", k->var[i]);
        if (k->var[i][0]) anyvar = true;
    }
    if (!anyvar) var[0] = 0;
}

/* the form kept in panel.conf: us,ara(azerty) */
static void kbd_join_conf(const KbdSet *k, char *out, size_t n)
{
    out[0] = 0;
    for (int i = 0; i < k->n; i++) {
        size_t l = strlen(out);
        if (k->var[i][0]) snprintf(out + l, n - l, "%s%s(%s)", i ? "," : "", k->lay[i], k->var[i]);
        else snprintf(out + l, n - l, "%s%s", i ? "," : "", k->lay[i]);
    }
}

/* Name of a layout (and variant) for menus and lists; Arabic names when the UI is Arabic. */
static void kbd_label(const char *code, const char *var, char *out, size_t n)
{
    const char *nm = kbddb_name(code, var);
    const char *ar = var[0] ? NULL : kbddb_name_ar(code);
    if (nm) snprintf(out, n, "%s", T(nm, ar ? ar : nm));
    else if (var[0]) snprintf(out, n, "%s (%s)", code, var);
    else snprintf(out, n, "%s", code);
}

static void kbd_parse_query(const char *out)
{
    char lay[160] = "", var[160] = "", opt[320] = "";
    char buf[1024];
    str_copy(buf, sizeof buf, out);
    char *sp = NULL;
    for (char *line = strtok_r(buf, "\n", &sp); line; line = strtok_r(NULL, "\n", &sp)) {
        char *v = strchr(line, ':');
        if (!v) continue;
        *v++ = 0;
        str_trim(line);
        str_trim(v);
        if (!strcmp(line, "layout")) str_copy(lay, sizeof lay, v);
        else if (!strcmp(line, "variant")) str_copy(var, sizeof var, v);
        else if (!strcmp(line, "options")) str_copy(opt, sizeof opt, v);
    }
    if (lay[0]) {
        str_copy(kbd_layout, sizeof kbd_layout, lay);
        str_copy(kbd_variant, sizeof kbd_variant, var);
        str_copy(kbd_opts, sizeof kbd_opts, opt);
        kbd_known = true;
    }
    mark_dirty();
}

static void kbd_query_async(RunCb cb)
{
    char *argv[] = { "setxkbmap", "-query", NULL };
    if (!run_async(argv, cb, NULL)) LOGW("keyboard: could not run setxkbmap -query");
}

static void kbd_refresh_cb(const char *out, void *ud) { (void)ud; kbd_parse_query(out); }

/* ---- XKB options the panel manages: the group switch (grp:*) and the Caps Lock behaviour ---- */
static bool opt_is_switch(const char *t) { return !strncmp(t, "grp:", 4); }
static bool opt_is_caps(const char *t)
{
    return !strncmp(t, "caps:", 5) || !strncmp(t, "ctrl:nocaps", 11) || !strncmp(t, "ctrl:swapcaps", 13);
}

static void opt_append(char *out, size_t n, const char *t)
{
    size_t l = strlen(out);
    snprintf(out + l, n - l, "%s%s", l ? "," : "", t);
}

/* The full option list to give setxkbmap: what X has now, with the managed ones replaced by panel.conf.
 * When several layouts exist and nothing switches between them, kbd_options (Alt+Shift) is the fallback. */
static void kbd_build_opts(const KbdSet *k, char *out, size_t n)
{
    char cur[320];
    str_copy(cur, sizeof cur, kbd_opts);
    out[0] = 0;
    bool havegrp = false;
    char *sp = NULL;
    for (char *t = strtok_r(cur, ",", &sp); t; t = strtok_r(NULL, ",", &sp)) {
        str_trim(t);
        if (!*t) continue;
        if (cfg.kbd_switch[0] && opt_is_switch(t)) continue;
        if (cfg.kbd_caps[0] && opt_is_caps(t)) continue;
        if (opt_is_switch(t)) havegrp = true;
        opt_append(out, n, t);
    }
    if (cfg.kbd_switch[0]) {
        havegrp = true;                                   /* "none" is a choice too: no fallback then */
        if (strcmp(cfg.kbd_switch, "none")) opt_append(out, n, cfg.kbd_switch);
    }
    if (cfg.kbd_caps[0] && strcmp(cfg.kbd_caps, "default")) opt_append(out, n, cfg.kbd_caps);
    if (k->n > 1 && !havegrp && cfg.kbd_options[0]) opt_append(out, n, cfg.kbd_options);
}

static bool opts_same(const char *a, const char *b)
{
    char x[320], y[320];
    str_copy(x, sizeof x, a);
    str_copy(y, sizeof y, b);
    int na = 0, nb = 0;
    char *sp = NULL;
    for (char *t = strtok_r(y, ",", &sp); t; t = strtok_r(NULL, ",", &sp)) nb++;
    str_copy(y, sizeof y, b);
    for (char *t = strtok_r(x, ",", &sp); t; t = strtok_r(NULL, ",", &sp)) {
        na++;
        char *sp2 = NULL, yy[320];
        bool found = false;
        str_copy(yy, sizeof yy, y);
        for (char *u = strtok_r(yy, ",", &sp2); u; u = strtok_r(NULL, ",", &sp2)) if (!strcmp(t, u)) found = true;
        if (!found) return false;
    }
    return na == nb;
}

/* Key repeat: XKB keeps one delay and one interval for the whole keyboard. */
static void kbd_apply_repeat(void)
{
    if (xkb_event < 0 || (!cfg.kbd_repeat_delay && !cfg.kbd_repeat_rate)) return;
    unsigned d = 500, i = 33;
    XkbGetAutoRepeatRate(dpy, XkbUseCoreKbd, &d, &i);
    if (cfg.kbd_repeat_delay) d = (unsigned)cfg.kbd_repeat_delay;
    if (cfg.kbd_repeat_rate) i = (unsigned)(1000 / cfg.kbd_repeat_rate);
    XkbSetAutoRepeatRate(dpy, XkbUseCoreKbd, d, i);
    XFlush(dpy);
}

/* setxkbmap -layout L [-variant V] -option "" -option O...   (the option list comes from kbd_build_opts) */
static bool kbd_apply_set(const KbdSet *k, bool persist);

static void kbd_apply_done(const char *out, void *ud)
{
    (void)ud;
    if (strncmp(out, "rc=0", 4)) {
        const char *msg = strchr(out, '\n');
        LOGW("keyboard: setxkbmap failed: %s", out);
        toast_message(T("Could not change the keyboard layout", "تعذر تغيير لغة لوحة المفاتيح"), msg ? msg + 1 : out);
        return;
    }
    kbd_apply_repeat();                                   /* a new keymap can reset the repeat rate */
    kbd_query_async(kbd_refresh_cb);
}

static char kbd_persist_buf[200];
static void kbd_apply_done_persist(const char *out, void *ud)
{
    kbd_apply_done(out, ud);
    if (!strncmp(out, "rc=0", 4)) {
        const char *v[1] = { kbd_persist_buf };
        if (!config_update("kbd_layouts", v, 1)) LOGW("keyboard: could not save kbd_layouts");
        str_copy(cfg.kbd_layouts, sizeof cfg.kbd_layouts, kbd_persist_buf);
    }
}

static bool kbd_apply_set(const KbdSet *k, bool persist)
{
    if (k->n < 1) return false;
    char lay[200], var[200], optbuf[320];
    kbd_join(k, lay, sizeof lay, var, sizeof var);
    kbd_build_opts(k, optbuf, sizeof optbuf);

    char *argv[40];
    int a = 0;
    argv[a++] = "sh";
    argv[a++] = "-c";
    argv[a++] = "out=$(\"$@\" 2>&1); echo \"rc=$?\"; echo \"$out\"";
    argv[a++] = "sh";
    argv[a++] = "setxkbmap";
    argv[a++] = "-layout";
    argv[a++] = lay;
    if (var[0]) { argv[a++] = "-variant"; argv[a++] = var; }
    argv[a++] = "-option";
    argv[a++] = "";
    char *sp = NULL;
    for (char *t = strtok_r(optbuf, ",", &sp); t && a < 36; t = strtok_r(NULL, ",", &sp)) {
        str_trim(t);
        if (!*t) continue;
        argv[a++] = "-option";
        argv[a++] = t;
    }
    argv[a] = NULL;
    LOGI("keyboard: applying layouts %s%s%s", lay, var[0] ? " variants " : "", var);
    if (persist) {
        kbd_join_conf(k, kbd_persist_buf, sizeof kbd_persist_buf);
        return run_async(argv, kbd_apply_done_persist, kbd_persist_buf);
    }
    return run_async(argv, kbd_apply_done, NULL);
}

static void kbd_current(KbdSet *k) { kbd_split(kbd_layout, kbd_variant, k); }

static bool kbd_add_entry(const char *code, const char *var)
{
    if (!kbd_known || !code || !*code) return false;
    if (!var) var = "";
    KbdSet k;
    kbd_current(&k);
    for (int i = 0; i < k.n; i++) if (!strcmp(k.lay[i], code) && !strcmp(k.var[i], var)) return false;
    if (k.n >= KBD_MAX) {
        toast_message(T("Keyboard layouts", "لغات لوحة المفاتيح"),
                      T("At most 4 layouts can be active at once. Remove one first.", "الحد الأقصى 4 لغات في نفس الوقت. احذف واحدة أولاً."));
        return false;
    }
    str_copy(k.lay[k.n], sizeof k.lay[0], code);
    str_copy(k.var[k.n], sizeof k.var[0], var);
    k.n++;
    return kbd_apply_set(&k, true);
}

static void kbd_remove(int idx)
{
    KbdSet k;
    kbd_current(&k);
    if (!kbd_known || k.n < 2 || idx < 0 || idx >= k.n) return;
    for (int i = idx; i < k.n - 1; i++) {
        memcpy(k.lay[i], k.lay[i + 1], sizeof k.lay[0]);
        memcpy(k.var[i], k.var[i + 1], sizeof k.var[0]);
    }
    k.n--;
    kbd_apply_set(&k, true);
}

static void kbd_move_up(int idx)
{
    KbdSet k;
    kbd_current(&k);
    if (!kbd_known || idx < 1 || idx >= k.n) return;
    char t[sizeof k.lay[0]];
    memcpy(t, k.lay[idx], sizeof t); memcpy(k.lay[idx], k.lay[idx - 1], sizeof t); memcpy(k.lay[idx - 1], t, sizeof t);
    memcpy(t, k.var[idx], sizeof t); memcpy(k.var[idx], k.var[idx - 1], sizeof t); memcpy(k.var[idx - 1], t, sizeof t);
    kbd_apply_set(&k, true);
}

/* A managed setting changed: keep it in panel.conf and apply it now. */
static void kbd_set_option(const char *key, const char *val)
{
    if (!strcmp(key, "kbd_switch")) str_copy(cfg.kbd_switch, sizeof cfg.kbd_switch, val);
    else if (!strcmp(key, "kbd_caps")) str_copy(cfg.kbd_caps, sizeof cfg.kbd_caps, val);
    const char *v[1] = { val };
    if (!config_update(key, v, 1)) LOGW("keyboard: could not save %s", key);
    KbdSet k;
    kbd_current(&k);
    if (kbd_known && k.n > 0) kbd_apply_set(&k, false);
}

static void kbd_set_repeat(int delay, int rate)
{
    if (delay >= 0) cfg.kbd_repeat_delay = delay;
    if (rate >= 0) cfg.kbd_repeat_rate = rate;
    char a[16], b[16];
    snprintf(a, sizeof a, "%d", cfg.kbd_repeat_delay);
    snprintf(b, sizeof b, "%d", cfg.kbd_repeat_rate);
    const char *va[1] = { a }, *vb[1] = { b };
    config_update("kbd_repeat_delay", va, 1);
    config_update("kbd_repeat_rate", vb, 1);
    kbd_apply_repeat();
}

/* panel.conf: kbd_layouts / kbd_switch / kbd_caps / kbd_repeat_* are applied at start and on reload when X differs */
static void kbd_boot_cb(const char *out, void *ud)
{
    (void)ud;
    kbd_parse_query(out);
    if (!kbd_known) return;
    if (!cfg.kbd_layouts[0] && !cfg.kbd_switch[0] && !cfg.kbd_caps[0]) { kbd_apply_repeat(); return; }
    KbdSet want, cur;
    if (cfg.kbd_layouts[0]) kbd_split(cfg.kbd_layouts, "", &want);
    else kbd_current(&want);
    kbd_current(&cur);
    char wl[200], wv[200], cl[200], cv[200], wo[320];
    kbd_join(&want, wl, sizeof wl, wv, sizeof wv);
    kbd_join(&cur, cl, sizeof cl, cv, sizeof cv);
    kbd_build_opts(&want, wo, sizeof wo);
    if (want.n >= 1 && (strcmp(wl, cl) || strcmp(wv, cv) || !opts_same(wo, kbd_opts))) kbd_apply_set(&want, false);
    else kbd_apply_repeat();
}

static void kbd_boot(void) { kbd_query_async(kbd_boot_cb); }

/* ----------------------------------------------- cached indicators */

static BatteryInfo g_bat;
static NetInfo     g_net;

static void sys_poll(void *ud)
{
    (void)ud;
    BatteryInfo b;
    NetInfo n;
    sys_battery(&b);
    sys_net(&n);
    if (memcmp(&b, &g_bat, sizeof b) || memcmp(&n, &g_net, sizeof n)) { g_bat = b; g_net = n; mark_dirty(); }
    vol_refresh();
    timer_add(5000, sys_poll, NULL);
}

static void clock_strings(char *t, size_t tn, char *d, size_t dn)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    t[0] = d[0] = 0;
    if (!strftime(t, tn, cfg.clock_format, &tm)) t[0] = 0;
    if (!strftime(d, dn, cfg.date_format, &tm)) d[0] = 0;
}

static void clock_tick(void *ud)
{
    (void)ud;
    mark_dirty();
    time_t now = time(NULL);
    unsigned ms = (unsigned)((60 - now % 60) * 1000 + 50);
    timer_add(ms, clock_tick, NULL);
}

/* ======================================================================
 *  Notifications store (toasts and the notification centre use it)
 * ====================================================================== */

typedef struct {
    uint32_t id;
    char app[48], summary[128], body[256];
    int urgency;
    time_t ts;
} Notif;

#define MAX_NOTIFS 40
static Notif    notifs[MAX_NOTIFS];       /* oldest first */
static int      nnotifs;
static uint32_t next_nid = 1;

/* ======================================================================
 *  System tray (XEmbed) data
 * ====================================================================== */

typedef struct {
    Window w;
    bool wants_map;       /* _XEMBED_INFO says "mapped" */
    bool cfg_hidden;      /* matched cfg.tray_hide */
    bool shown;           /* currently mapped by us */
    char cls[64];
    int  x, y, size;
} TrayIcon;

#define MAX_TRAY 32
static TrayIcon tray[MAX_TRAY];
static int      ntray;
static Window   tray_owner;

static bool in_csv(const char *csv, const char *name)
{
    if (!name || !*name) return false;
    size_t nl = strlen(name);
    const char *p = csv;
    while (*p) {
        while (*p == ' ' || *p == ',') p++;
        const char *e = p;
        while (*e && *e != ',') e++;
        const char *t = e;
        while (t > p && t[-1] == ' ') t--;
        if ((size_t)(t - p) == nl && !strncasecmp(p, name, nl)) return true;
        p = e;
    }
    return false;
}

/* ======================================================================
 *  Panels: geometry, drawing
 * ====================================================================== */

typedef enum { R_NONE, R_START, R_WS, R_TASK, R_LAUNCH, R_TRAYTOG, R_SNI, R_KBD, R_VOL, R_NET, R_BAT, R_NOTIF, R_CLOCK, R_POWER } RKind;
typedef struct { int x, y, w, h; RKind kind; int arg; Window win; } PRegion;

#define MAX_REGIONS 160
typedef struct {
    Window win;
    cairo_surface_t *surf;
    int mx, my, mw, mh;          /* monitor rectangle */
    int wx, wy, w, h;            /* current window geometry */
    bool primary, hidden;
    int hover;
    PRegion reg[MAX_REGIONS];
    int nreg;
    int hide_tid;
} Panel;

#define MAX_PANELS 8
static Panel panels[MAX_PANELS];
static int   npanels;

static void reg_add(Panel *p, int x, int y, int w, int h, RKind k, int arg, Window win)
{
    if (p->nreg >= MAX_REGIONS) return;
    p->reg[p->nreg++] = (PRegion){ x, y, w, h, k, arg, win };
}

static int region_at(Panel *p, int x, int y)
{
    for (int i = p->nreg - 1; i >= 0; i--) {
        PRegion *r = &p->reg[i];
        if (x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h) return i;
    }
    return -1;
}

static bool pinned_matches(const Pinned *p, const Client *c)
{
    char key[64];
    if (p->wmclass[0]) str_copy(key, sizeof key, p->wmclass);
    else {
        char ex[256];
        str_copy(ex, sizeof ex, p->exec);
        char *sp = strchr(ex, ' ');
        if (sp) *sp = 0;
        const char *b = strrchr(ex, '/');
        str_copy(key, sizeof key, b ? b + 1 : ex);
    }
    return !strcasecmp(key, c->cls) || !strcasecmp(key, c->inst);
}

typedef struct { bool launcher; int idx; int count; bool urgent; } TaskItem;

static int build_tasks(TaskItem *out, int max)
{
    bool used[MAX_CLIENTS] = { false };
    int n = 0;
    for (int p = 0; p < cfg.npinned; p++) {
        bool any = false;
        for (int c = 0; c < nclients && n < max; c++) {
            if (!used[c] && client_visible(&clients[c]) && pinned_matches(&cfg.pinned[p], &clients[c])) {
                out[n++] = (TaskItem){ false, c, 1, false };
                used[c] = true;
                any = true;
            }
        }
        if (!any && n < max) out[n++] = (TaskItem){ true, p, 1, false };
    }
    for (int c = 0; c < nclients && n < max; c++)
        if (!used[c] && client_visible(&clients[c])) out[n++] = (TaskItem){ false, c, 1, false };
    return n;
}

static bool same_app(const Client *a, const Client *b)
{
    return a->cls[0] && !strcasecmp(a->cls, b->cls);
}

/* group_windows: fold the windows of one application into its first button;
 * the active window, if it is one of them, represents the group. */
static int group_tasks(TaskItem *t, int n)
{
    int out = 0;
    for (int i = 0; i < n; i++) {
        TaskItem it = t[i];
        if (!it.launcher) {
            const Client *c = &clients[it.idx];
            int j = 0;
            while (j < out && (t[j].launcher || !same_app(&clients[t[j].idx], c))) j++;
            it.count = 1;
            it.urgent = c->urgent;
            if (j < out) {
                t[j].count++;
                t[j].urgent = t[j].urgent || c->urgent;
                if (c->w == active_win) t[j].idx = it.idx;
                continue;
            }
        }
        t[out++] = it;
    }
    return out;
}

static void lower_name(const char *in, char *out, size_t n)
{
    size_t i = 0;
    for (; in[i] && i < n - 1; i++) out[i] = (char)tolower((unsigned char)in[i]);
    out[i] = 0;
}

static void draw_client_icon(cairo_t *cr, Client *c, double x, double y, double size)
{
    if (c->icon) { draw_surface(cr, c->icon, x, y, size); return; }
    char key[64];
    lower_name(c->cls[0] ? c->cls : c->inst, key, sizeof key);
    cairo_surface_t *s = icon_by_name(key, NULL);
    if (s) { draw_surface(cr, s, x, y, size); cairo_surface_destroy(s); }
    else draw_letter_icon(cr, c->cls[0] ? c->cls : (c->title[0] ? c->title : "?"), x, y, size);
}

static void draw_pinned_icon(cairo_t *cr, const Pinned *p, double x, double y, double size)
{
    char key[96];
    if (p->icon[0]) str_copy(key, sizeof key, p->icon);
    else lower_name(p->name, key, sizeof key);
    cairo_surface_t *s = icon_by_name(key, NULL);
    if (s) { draw_surface(cr, s, x, y, size); cairo_surface_destroy(s); }
    else draw_letter_icon(cr, p->name, x, y, size);
}

static bool sni_hidden(const SniItem *it)
{
    return in_csv(cfg.tray_hide, it->id) || in_csv(cfg.tray_hide, it->title);
}

static int tray_visible_count(void)
{
    int n = 0;
    for (int i = 0; i < ntray; i++)
        if (tray[i].wants_map && (stt.tray_expanded || !tray[i].cfg_hidden)) n++;
    for (int i = 0; i < sni_count(); i++) {
        const SniItem *it = sni_at(i);
        if (!it->passive && (stt.tray_expanded || !sni_hidden(it))) n++;
    }
    return n;
}

static void tray_position(Panel *p, int x0, int isz, int gap, int cy)
{
    int x = x0;
    for (int i = 0; i < ntray; i++) {
        TrayIcon *t = &tray[i];
        bool vis = t->wants_map && (stt.tray_expanded || !t->cfg_hidden);
        if (vis) {
            int ty = cy - isz / 2;
            if (t->x != x || t->y != ty || t->size != isz) {
                XMoveResizeWindow(dpy, t->w, x, ty, (unsigned)isz, (unsigned)isz);
                t->x = x; t->y = ty; t->size = isz;
            }
            if (!t->shown) { XMapRaised(dpy, t->w); t->shown = true; }
            x += isz + gap;
        } else if (t->shown) {
            XUnmapWindow(dpy, t->w);
            t->shown = false;
        }
    }
    (void)p;
}

static const char *T(const char *en, const char *ar);
static bool panel_rtl(void) { return cfg.direction == 2 || (cfg.direction == 0 && !strcmp(T("l", "r"), "r")); }
/* the x of a box of width w, laid out left-to-right at x, on a panel of width W */
static int flip(int x, int w, int W) { return panel_rtl() ? W - x - w : x; }

static void panel_draw(Panel *p)
{
    if (!p->surf) return;
    cairo_t *cr = cairo_create(p->surf);
    cairo_push_group(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    set_rgb(cr, th.bg, g_argb ? cfg.opacity : 1.0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    p->nreg = 0;
    const int W = p->w, H = p->h;

    if (p->hidden) {
        set_rgb(cr, th.accent, 1.0);
        cairo_rectangle(cr, 0, cfg.position == 0 ? H - PX(2) : 0, W, PX(2));
        cairo_fill(cr);
        goto done;
    }

    {
        set_rgb(cr, th.dim, 0.35);
        cairo_rectangle(cr, 0, cfg.position == 0 ? H - 1 : 0, W, 1);
        cairo_fill(cr);

        const int pad = PX(4), gap = PX(2);
        const int bh = H - 2 * PX(4), by = (H - bh) / 2;
        const int isz = bh * 55 / 100 > PX(16) ? (bh * 62 / 100) : PX(16);
        const int cy = H / 2;
        const double fpx = PX(12);
        int x = pad, right = W - pad;
        char buf[160];

        /* ---- start button ---- */
        {
            double lw = text_w(cfg.start_label, fpx, true);
            int w = PX(10) + isz * 3 / 4 + PX(6) + (int)lw + PX(12);
            bool hv = p->hover == p->nreg;
            int sx = flip(x, w, W);
            bool rtl = panel_rtl();
            reg_add(p, sx, by, w, bh, R_START, 0, 0);
            set_rgb(cr, th.accent, hv ? 1.0 : 0.88);
            rounded_rect(cr, sx, by, w, bh, PX(7));
            cairo_fill(cr);
            uint32_t fg = contrast(th.accent);
            glyph_start(cr, rtl ? sx + w - PX(8) - isz * 3 / 4.0 : sx + PX(8), cy - isz * 3 / 8.0, isz * 3 / 4.0, fg);
            text_draw(cr, cfg.start_label, rtl ? sx + w - PX(10) - isz * 3 / 4.0 - PX(6) : sx + PX(10) + isz * 3 / 4.0 + PX(6),
                      cy, 0, fpx, true, fg, 1.0, rtl ? 2 : 0);
            x += w + PX(6);
        }

        /* ---- right side, laid out from the edge inwards ---- */
        if (cfg.power_button) {   /* power menu: lock, suspend, log out, restart, shut down */
            int w = PX(30);
            int cx = flip(right - w, w, W);
            bool hv = p->hover == p->nreg;
            reg_add(p, cx, by, w, bh, R_POWER, 0, 0);
            if (hv) { set_rgb(cr, th.hover, 1.0); rounded_rect(cr, cx, by, w, bh, PX(6)); cairo_fill(cr); }
            glyph_power(cr, cx + PX(5), cy - PX(10), PX(20), hv ? th.danger : th.fg);
            right -= w + gap;
        }
        {
            char tm[48], dt[48];
            clock_strings(tm, sizeof tm, dt, sizeof dt);
            bool two = H >= PX(34) && dt[0];
            double tw = text_w(tm, two ? PX(13) : PX(13), true), dw = two ? text_w(dt, PX(10), false) : 0;
            int w = (int)(tw > dw ? tw : dw) + PX(16);
            int cx = flip(right - w, w, W);
            bool hv = p->hover == p->nreg;
            reg_add(p, cx, by, w, bh, R_CLOCK, 0, 0);
            if (hv) { set_rgb(cr, th.hover, 1.0); rounded_rect(cr, cx, by, w, bh, PX(6)); cairo_fill(cr); }
            if (two) {
                text_draw(cr, tm, cx + w / 2.0, cy - PX(6), 0, PX(13), true, th.fg, 1.0, 1);
                text_draw(cr, dt, cx + w / 2.0, cy + PX(8), 0, PX(10), false, th.fg, 0.75, 1);
            } else {
                text_draw(cr, tm, cx + w / 2.0, cy, 0, PX(13), true, th.fg, 1.0, 1);
            }
            right -= w + gap;
        }
        {   /* notifications */
            int w = PX(32) + (nnotifs ? PX(8) : 0);
            int cx = flip(right - w, w, W);
            bool hv = p->hover == p->nreg;
            reg_add(p, cx, by, w, bh, R_NOTIF, 0, 0);
            if (hv) { set_rgb(cr, th.hover, 1.0); rounded_rect(cr, cx, by, w, bh, PX(6)); cairo_fill(cr); }
            glyph_bell(cr, cx + PX(6), cy - PX(10), PX(20), th.fg, stt.dnd);
            if (nnotifs && !stt.dnd) {
                int r = PX(7);
                set_rgb(cr, th.danger, 1.0);
                cairo_arc(cr, cx + w - r - PX(2), cy - PX(6), r, 0, 2 * M_PI);
                cairo_fill(cr);
                snprintf(buf, sizeof buf, "%d", nnotifs > 99 ? 99 : nnotifs);
                text_draw(cr, buf, cx + w - r - PX(2), cy - PX(6), 0, PX(9), true, 0xffffff, 1.0, 1);
            }
            right -= w + gap;
        }
        if (g_bat.present) {
            snprintf(buf, sizeof buf, "%d%%", g_bat.pct);
            double tw = text_w(buf, PX(11), false);
            int w = PX(8) + PX(20) + (int)tw + PX(6);
            int cx = flip(right - w, w, W);
            bool hv = p->hover == p->nreg;
            reg_add(p, cx, by, w, bh, R_BAT, 0, 0);
            if (hv) { set_rgb(cr, th.hover, 1.0); rounded_rect(cr, cx, by, w, bh, PX(6)); cairo_fill(cr); }
            bool rtl = panel_rtl();
            glyph_battery(cr, rtl ? cx + w - PX(24) : cx + PX(4), cy - PX(10), PX(20), th.fg, th.danger, g_bat.pct, g_bat.charging);
            text_draw(cr, buf, rtl ? cx + PX(6) : cx + PX(26), cy, 0, PX(11), false, th.fg, 0.9, 0);
            right -= w + gap;
        }
        {   /* network */
            int w = PX(30);
            int cx = flip(right - w, w, W);
            bool hv = p->hover == p->nreg;
            reg_add(p, cx, by, w, bh, R_NET, 0, 0);
            if (hv) { set_rgb(cr, th.hover, 1.0); rounded_rect(cr, cx, by, w, bh, PX(6)); cairo_fill(cr); }
            if (g_net.type == NET_ETH) glyph_ethernet(cr, cx + PX(5), cy - PX(10), PX(20), th.fg);
            else if (g_net.type == NET_WIFI) glyph_wifi(cr, cx + PX(5), cy - PX(10), PX(20), th.fg, g_net.signal, false);
            else glyph_wifi(cr, cx + PX(5), cy - PX(10), PX(20), th.dim, 0, true);
            right -= w + gap;
        }
        if (vol_get()->valid) {
            int w = PX(30);
            int cx = flip(right - w, w, W);
            bool hv = p->hover == p->nreg;
            reg_add(p, cx, by, w, bh, R_VOL, 0, 0);
            if (hv) { set_rgb(cr, th.hover, 1.0); rounded_rect(cr, cx, by, w, bh, PX(6)); cairo_fill(cr); }
            glyph_speaker(cr, cx + PX(5), cy - PX(10), PX(20), th.fg, vol_get()->pct, vol_get()->muted);
            right -= w + gap;
        }
        if (kbd_ngroups > 0 || xkb_event >= 0) {   /* always visible: with one layout a click opens the layout menu */
            const char *code = kbd_ngroups > 0 ? kbd_code[kbd_group & 3] : "--";
            int w = (int)text_w(code, PX(11), true) + PX(14);
            int cx = flip(right - w, w, W);
            bool hv = p->hover == p->nreg;
            reg_add(p, cx, by, w, bh, R_KBD, 0, 0);
            set_rgb(cr, hv ? th.accent : th.hover, 1.0);
            rounded_rect(cr, cx, cy - PX(10), w, PX(20), PX(5));
            cairo_fill(cr);
            text_draw(cr, code, cx + w / 2.0, cy, 0, PX(11), true, hv ? contrast(th.accent) : th.fg, 1.0, 1);
            right -= w + gap;
        }

        /* ---- tray (primary panel only) ---- */
        if (p->primary) {
            int nvis = tray_visible_count();
            int total_icons = ntray + sni_count();
            int tisz = PX(20) < bh ? PX(20) : bh - PX(4);
            if (total_icons > 0) {
                int cw = PX(18);
                int w = cw + nvis * (tisz + PX(4)) + PX(2);
                int bx = flip(right - w, w, W);
                int cx = panel_rtl() ? bx + w - cw : bx;
                bool hv = p->hover == p->nreg;
                reg_add(p, cx, by, cw, bh, R_TRAYTOG, 0, 0);
                if (hv) { set_rgb(cr, th.hover, 1.0); rounded_rect(cr, cx, by, cw, bh, PX(6)); cairo_fill(cr); }
                glyph_chevron(cr, cx + PX(1), cy - PX(8), PX(16), th.fg, panel_rtl() ? stt.tray_expanded : !stt.tray_expanded);
                int ix = panel_rtl() ? bx + PX(2) : cx + cw + PX(2);
                tray_position(p, ix, tisz, PX(4), cy);
                int xi = ix;
                for (int i = 0; i < ntray; i++)
                    if (tray[i].wants_map && (stt.tray_expanded || !tray[i].cfg_hidden)) xi += tisz + PX(4);
                for (int i = 0; i < sni_count(); i++) {
                    const SniItem *it = sni_at(i);
                    if (it->passive || (!stt.tray_expanded && sni_hidden(it))) continue;
                    bool ihv = p->hover == p->nreg;
                    reg_add(p, xi, cy - tisz / 2 - PX(2), tisz + PX(4), tisz + PX(4), R_SNI, i, 0);
                    if (ihv) { set_rgb(cr, th.hover, 1.0); rounded_rect(cr, xi - PX(2), cy - tisz / 2 - PX(2), tisz + PX(4), tisz + PX(4), PX(5)); cairo_fill(cr); }
                    if (it->icon) draw_surface(cr, it->icon, xi, cy - tisz / 2, tisz);
                    else {
                        cairo_surface_t *s = icon_by_name(it->icon_name, it->theme_path);
                        if (s) { draw_surface(cr, s, xi, cy - tisz / 2, tisz); cairo_surface_destroy(s); }
                        else draw_letter_icon(cr, it->title[0] ? it->title : "?", xi, cy - tisz / 2, tisz);
                    }
                    xi += tisz + PX(4);
                }
                right -= w + PX(4);
            } else {
                tray_position(p, 0, tisz, PX(4), cy);
            }
        }

        /* ---- workspaces ---- */
        if (ndesktops > 1) {
            for (unsigned long i = 0; i < ndesktops; i++) {
                double lw = text_w(dnames[i], fpx, i == cur_desktop);
                int w = (int)lw + PX(14);
                if (w < PX(26)) w = PX(26);
                bool hv = p->hover == p->nreg;
                int dx = flip(x, w, W);
                reg_add(p, dx, by, w, bh, R_WS, (int)i, 0);
                if (i == cur_desktop) { set_rgb(cr, th.accent, 1.0); rounded_rect(cr, dx, by, w, bh, PX(6)); cairo_fill(cr); }
                else if (hv) { set_rgb(cr, th.hover, 1.0); rounded_rect(cr, dx, by, w, bh, PX(6)); cairo_fill(cr); }
                text_draw(cr, dnames[i], dx + w / 2.0, cy, 0, fpx, i == cur_desktop,
                          i == cur_desktop ? contrast(th.accent) : th.fg, i == cur_desktop ? 1.0 : 0.85, 1);
                x += w + gap;
            }
            x += PX(6);
        }

        /* ---- tasks ---- */
        {
            TaskItem items[MAX_CLIENTS + MAX_PINNED];
            int n = build_tasks(items, COUNT(items));
            if (cfg.group_windows) n = group_tasks(items, n);
            int avail = right - x - PX(4);
            int nlaunch = 0;
            for (int i = 0; i < n; i++) if (items[i].launcher) nlaunch++;
            int nwin = n - nlaunch;
            int lw = bh;
            int bw = PX(cfg.max_button_width);
            if (nwin > 0) {
                int share = (avail - nlaunch * (lw + gap) - nwin * gap) / nwin;
                if (share < bw) bw = share;
                if (bw < PX(34)) bw = PX(34);
            }
            for (int i = 0; i < n; i++) {
                int w = items[i].launcher ? lw : bw;
                if (x + w > right - PX(4)) break;
                bool hv = p->hover == p->nreg;
                int dx = flip(x, w, W);
                bool rtl = panel_rtl();
                if (items[i].launcher) {
                    const Pinned *pi = &cfg.pinned[items[i].idx];
                    reg_add(p, dx, by, w, bh, R_LAUNCH, items[i].idx, 0);
                    if (hv) { set_rgb(cr, th.hover, 1.0); rounded_rect(cr, dx, by, w, bh, PX(6)); cairo_fill(cr); }
                    draw_pinned_icon(cr, pi, dx + (w - isz) / 2.0, cy - isz / 2.0, isz);
                } else {
                    Client *c = &clients[items[i].idx];
                    bool act = c->w == active_win;
                    reg_add(p, dx, by, w, bh, R_TASK, items[i].idx, c->w);
                    if (act) { set_rgb(cr, th.hover, 1.0); rounded_rect(cr, dx, by, w, bh, PX(6)); cairo_fill(cr); }
                    else if (hv) { set_rgb(cr, th.hover, 0.7); rounded_rect(cr, dx, by, w, bh, PX(6)); cairo_fill(cr); }
                    bool labels = w > PX(70);
                    double ix = !labels ? dx + (w - isz) / 2.0 : rtl ? dx + w - PX(7) - isz : dx + PX(7);
                    int count = cfg.group_windows ? items[i].count : 1;
                    draw_client_icon(cr, c, ix, cy - isz / 2.0, isz);
                    if (labels) {
                        const char *lab = count > 1 || !c->title[0] ? c->cls : c->title;
                        double tw = w - isz - PX(19) - (count > 1 ? PX(18) : 0);
                        text_draw(cr, lab, rtl ? ix - PX(6) : ix + isz + PX(6), cy,
                                  tw, PX(12), act, th.fg, c->hidden ? 0.55 : 1.0, rtl ? 2 : 0);
                    }
                    if (count > 1) {
                        snprintf(buf, sizeof buf, "%d", count);
                        double bx = labels ? (rtl ? dx + PX(11) : dx + w - PX(11)) : dx + w - PX(8);
                        double bcy = labels ? cy : cy - PX(8);
                        set_rgb(cr, th.accent, 1.0);
                        cairo_new_path(cr);
                        cairo_arc(cr, bx, bcy, PX(7), 0, 2 * M_PI);
                        cairo_fill(cr);
                        text_draw(cr, buf, bx, bcy, 0, PX(9), true, contrast(th.accent), 1.0, 1);
                    }
                    bool urgent = cfg.group_windows ? items[i].urgent : c->urgent;
                    if (act || urgent) {
                        set_rgb(cr, urgent ? th.danger : th.accent, 1.0);
                        int iw = w - PX(14);
                        cairo_rectangle(cr, dx + PX(7), cfg.position == 0 ? by + bh - PX(2) : by, iw, PX(2));
                        cairo_fill(cr);
                    }
                }
                x += w + gap;
            }
        }
    }

done:
    cairo_pop_group_to_source(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(p->surf);
}

/* ======================================================================
 *  Monitors, panel windows, struts, auto-hide
 * ====================================================================== */

typedef struct { int x, y, w, h; } Rect;
static Rect mons[MAX_PANELS];
static int  nmons;
static bool g_ar;                                    /* Arabic UI strings */
static const char *T(const char *en, const char *ar) { return g_ar ? ar : en; }

typedef struct { int screen_number; short x_org, y_org, width, height; } XinScreen;
static XinScreen *(*p_XineramaQueryScreens)(Display *, int *);
static int (*p_XineramaIsActive)(Display *);

static int root_h;                      /* set by mons_query */

static void mons_query(void)
{
    static bool tried;
    if (!tried) {
        tried = true;
        void *h = dlopen("libXinerama.so.1", RTLD_NOW | RTLD_LOCAL);
        if (h) {
            *(void **)(&p_XineramaQueryScreens) = dlsym(h, "XineramaQueryScreens");
            *(void **)(&p_XineramaIsActive) = dlsym(h, "XineramaIsActive");
        }
    }
    /* The live size of the root window: DisplayWidth/Height keep the values from
     * connection time, and some servers (Xvfb) can report a Xinerama screen
     * larger than the root, which would put a bottom panel off screen. */
    Window rr;
    int gx, gy;
    unsigned gw, gh, gb, gd;
    int rw = DisplayWidth(dpy, scr), rh = DisplayHeight(dpy, scr);
    if (XGetGeometry(dpy, root, &rr, &gx, &gy, &gw, &gh, &gb, &gd)) { rw = (int)gw; rh = (int)gh; }
    root_h = rh;
    nmons = 0;
    if (p_XineramaQueryScreens && p_XineramaIsActive && p_XineramaIsActive(dpy)) {
        int n = 0;
        XinScreen *s = p_XineramaQueryScreens(dpy, &n);
        for (int i = 0; s && i < n && nmons < MAX_PANELS; i++) {
            if (s[i].x_org >= rw || s[i].y_org >= rh) continue;
            if (s[i].x_org + s[i].width > rw) s[i].width = (short)(rw - s[i].x_org);
            if (s[i].y_org + s[i].height > rh) s[i].height = (short)(rh - s[i].y_org);
            bool dup = false;                       /* mirrored outputs */
            for (int k = 0; k < nmons; k++)
                if (mons[k].x == s[i].x_org && mons[k].y == s[i].y_org && mons[k].w == s[i].width) dup = true;
            if (!dup) mons[nmons++] = (Rect){ s[i].x_org, s[i].y_org, s[i].width, s[i].height };
        }
        if (s) XFree(s);
    }
    if (nmons == 0) mons[nmons++] = (Rect){ 0, 0, rw, rh };
}

static int mon_for_point(int x, int y)
{
    for (int i = 0; i < nmons; i++)
        if (x >= mons[i].x && x < mons[i].x + mons[i].w && y >= mons[i].y && y < mons[i].y + mons[i].h) return i;
    return 0;
}

static void panel_struts(Panel *p)
{
    long s[12] = { 0 };
    if (!cfg.autohide) {
        int ph = PX(cfg.height);
        if (cfg.position == 0) { s[2] = p->my + ph; s[8] = p->mx; s[9] = p->mx + p->mw - 1; }
        else { s[3] = root_h - (p->my + p->mh) + ph; s[10] = p->mx; s[11] = p->mx + p->mw - 1; }
    }
    XChangeProperty(dpy, p->win, ATOM(_NET_WM_STRUT_PARTIAL), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)s, 12);
    XChangeProperty(dpy, p->win, ATOM(_NET_WM_STRUT), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)s, 4);
}

static void panel_geometry(Panel *p)
{
    p->w = p->mw;
    p->h = p->hidden ? PX(2) : PX(cfg.height);
    p->wx = p->mx;
    p->wy = cfg.position == 0 ? p->my : p->my + p->mh - p->h;
}

static void panel_apply(Panel *p)
{
    panel_geometry(p);
    XMoveResizeWindow(dpy, p->win, p->wx, p->wy, (unsigned)p->w, (unsigned)p->h);
    if (p->surf) cairo_xlib_surface_set_size(p->surf, p->w, p->h);
    panel_struts(p);
    mark_dirty();
}

static void panel_create(Panel *p)
{
    memset(p, 0, sizeof *p);
    p->hover = -1;
    p->hidden = false;
}

static void panel_realize(Panel *p)
{
    panel_geometry(p);
    XSetWindowAttributes a;
    memset(&a, 0, sizeof a);
    a.colormap = g_cmap;
    a.border_pixel = 0;
    a.background_pixel = 0;
    a.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | LeaveWindowMask |
                   EnterWindowMask | StructureNotifyMask;
    p->win = XCreateWindow(dpy, root, p->wx, p->wy, (unsigned)p->w, (unsigned)p->h, 0, g_depth, InputOutput, g_vis,
                           CWColormap | CWBorderPixel | CWBackPixel | CWEventMask, &a);
    Atom type = ATOM(_NET_WM_WINDOW_TYPE_DOCK);
    XChangeProperty(dpy, p->win, ATOM(_NET_WM_WINDOW_TYPE), XA_ATOM, 32, PropModeReplace, (unsigned char *)&type, 1);
    Atom state[3] = { ATOM(_NET_WM_STATE_ABOVE), ATOM(_NET_WM_STATE_STICKY), ATOM(_NET_WM_STATE_SKIP_TASKBAR) };
    XChangeProperty(dpy, p->win, ATOM(_NET_WM_STATE), XA_ATOM, 32, PropModeReplace, (unsigned char *)state, 3);
    long desk = (long)0xFFFFFFFFUL;
    XChangeProperty(dpy, p->win, ATOM(_NET_WM_DESKTOP), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&desk, 1);
    XStoreName(dpy, p->win, "Nema Panel");
    XClassHint ch = { "nema-panel", "Nema-panel" };
    XSetClassHint(dpy, p->win, &ch);
    XWMHints wmh;
    memset(&wmh, 0, sizeof wmh);
    wmh.flags = InputHint;
    wmh.input = False;
    XSetWMHints(dpy, p->win, &wmh);
    XSizeHints sh;
    memset(&sh, 0, sizeof sh);
    sh.flags = USPosition | USSize | PPosition | PSize;
    sh.x = p->wx; sh.y = p->wy; sh.width = p->w; sh.height = p->h;
    XSetWMNormalHints(dpy, p->win, &sh);
    panel_struts(p);
    p->surf = cairo_xlib_surface_create(dpy, p->win, g_vis, p->w, p->h);
    XMapRaised(dpy, p->win);
}

static void panel_destroy(Panel *p)
{
    timer_cancel(p->hide_tid);
    if (p->surf) cairo_surface_destroy(p->surf);
    if (p->win) XDestroyWindow(dpy, p->win);
    memset(p, 0, sizeof *p);
}

static void panels_sync(void)
{
    mons_query();
    for (int i = 0; i < nmons; i++) {
        if (i >= npanels) { panel_create(&panels[npanels]); npanels++; }
        Panel *p = &panels[i];
        p->mx = mons[i].x; p->my = mons[i].y; p->mw = mons[i].w; p->mh = mons[i].h;
        p->primary = i == 0;
        if (!p->win) panel_realize(p);
        else panel_apply(p);
    }
    while (npanels > nmons) { panel_destroy(&panels[npanels - 1]); npanels--; }
    mark_dirty();
}

static Panel *panel_by_window(Window w)
{
    for (int i = 0; i < npanels; i++) if (panels[i].win == w) return &panels[i];
    return NULL;
}

static void panel_set_hidden(Panel *p, bool hide)
{
    if (!cfg.autohide) hide = false;
    if (p->hidden == hide) return;
    p->hidden = hide;
    panel_apply(p);
}

static void popup_kbd_closed(void);
static bool popup_is_open(void);

static void visual_init(void)
{
    g_vis = DefaultVisual(dpy, scr);
    g_depth = DefaultDepth(dpy, scr);
    g_cmap = DefaultColormap(dpy, scr);
    g_argb = false;
    char name[40];
    snprintf(name, sizeof name, "_NET_WM_CM_S%d", scr);
    a_cm_sel = XInternAtom(dpy, name, False);
    if (XGetSelectionOwner(dpy, a_cm_sel) != None) {
        XVisualInfo vi;
        if (XMatchVisualInfo(dpy, scr, 32, TrueColor, &vi)) {
            g_vis = vi.visual;
            g_depth = 32;
            g_cmap = XCreateColormap(dpy, root, g_vis, AllocNone);
            g_argb = true;
            LOGI("compositor detected: translucent panel enabled");
        }
    }
}

/* ======================================================================
 *  XEmbed system tray
 * ====================================================================== */

static void xembed_send(Window w, long msg, long detail, long d3, long d4)
{
    XEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.xclient.type = ClientMessage;
    ev.xclient.window = w;
    ev.xclient.message_type = ATOM(_XEMBED);
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = CurrentTime;
    ev.xclient.data.l[1] = msg;
    ev.xclient.data.l[2] = detail;
    ev.xclient.data.l[3] = d3;
    ev.xclient.data.l[4] = d4;
    XSendEvent(dpy, w, False, NoEventMask, &ev);
}

static int tray_find(Window w)
{
    for (int i = 0; i < ntray; i++) if (tray[i].w == w) return i;
    return -1;
}

static void tray_read_info(TrayIcon *t)
{
    unsigned long n;
    unsigned long *d = get_prop(t->w, ATOM(_XEMBED_INFO), ATOM(_XEMBED_INFO), 2, &n);
    t->wants_map = true;
    if (d && n >= 2) t->wants_map = (d[1] & 1) != 0;
    if (d) XFree(d);
}

/* Forward pointer events intercepted by the tray manager back to the XEmbed client.
 * The passive grab keeps clicks working even when the panel's parent window is
 * otherwise the only window receiving pointer events in the tray area. */
static void tray_forward_button(const XButtonEvent *src, int type)
{
    if (tray_find(src->window) < 0) return;

    XEvent out;
    memset(&out, 0, sizeof out);
    out.xbutton = *src;
    out.xbutton.type = type;
    out.xbutton.display = dpy;
    out.xbutton.window = src->window;
    out.xbutton.subwindow = None;
    out.xbutton.send_event = True;

    long mask = type == ButtonPress ? ButtonPressMask : ButtonReleaseMask;
    XSendEvent(dpy, src->window, False, mask, &out);
}

static void tray_add(Window w)
{
    if (w == None || tray_find(w) >= 0 || ntray >= MAX_TRAY || !npanels) return;
    XWindowAttributes wa;
    if (!XGetWindowAttributes(dpy, w, &wa)) return;
    TrayIcon *t = &tray[ntray];
    memset(t, 0, sizeof *t);
    t->w = w;
    XSelectInput(dpy, w, StructureNotifyMask | PropertyChangeMask);
    tray_read_info(t);
    XClassHint ch;
    if (XGetClassHint(dpy, w, &ch)) {
        if (ch.res_class) { str_copy(t->cls, sizeof t->cls, ch.res_class); XFree(ch.res_class); }
        if (ch.res_name) {
            if (!t->cls[0]) str_copy(t->cls, sizeof t->cls, ch.res_name);
            t->cfg_hidden = in_csv(cfg.tray_hide, ch.res_name);
            XFree(ch.res_name);
        }
        t->cfg_hidden = t->cfg_hidden || in_csv(cfg.tray_hide, t->cls);
    }
    XReparentWindow(dpy, w, panels[0].win, 0, 0);
    /* Receive button events here, then relay them to the embedded client. */
    XGrabButton(dpy, AnyButton, AnyModifier, w, False,
                ButtonPressMask | ButtonReleaseMask,
                GrabModeAsync, GrabModeAsync, None, None);
    if (wa.depth == g_depth) XSetWindowBackgroundPixmap(dpy, w, ParentRelative);
    xembed_send(w, 0 /* EMBEDDED_NOTIFY */, 0, (long)panels[0].win, 0);
    t->x = t->y = -1;
    ntray++;
    LOGI("tray: docked window 0x%lx (%s)", w, t->cls);
    mark_dirty();
}

static void tray_remove(int i)
{
    if (i < 0 || i >= ntray) return;
    XUngrabButton(dpy, AnyButton, AnyModifier, tray[i].w);
    memmove(&tray[i], &tray[i + 1], (size_t)(ntray - i - 1) * sizeof(TrayIcon));
    ntray--;
    mark_dirty();
}

static void tray_release_all(void)
{
    for (int i = 0; i < ntray; i++) {
        XUngrabButton(dpy, AnyButton, AnyModifier, tray[i].w);
        XUnmapWindow(dpy, tray[i].w);
        XReparentWindow(dpy, tray[i].w, root, 0, 0);
    }
    ntray = 0;
}

static void tray_init(void)
{
    if (!cfg.enable_xembed || tray_owner) return;
    char name[40];
    snprintf(name, sizeof name, "_NET_SYSTEM_TRAY_S%d", scr);
    a_tray_sel = XInternAtom(dpy, name, False);
    if (XGetSelectionOwner(dpy, a_tray_sel) != None) { LOGI("another system tray is running; XEmbed tray disabled"); return; }
    tray_owner = XCreateSimpleWindow(dpy, root, -10, -10, 1, 1, 0, 0, 0);
    long orient = 0;
    XChangeProperty(dpy, tray_owner, ATOM(_NET_SYSTEM_TRAY_ORIENTATION), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&orient, 1);
    long vid = (long)XVisualIDFromVisual(g_vis);
    XChangeProperty(dpy, tray_owner, ATOM(_NET_SYSTEM_TRAY_VISUAL), XA_VISUALID, 32, PropModeReplace, (unsigned char *)&vid, 1);
    XSetSelectionOwner(dpy, a_tray_sel, tray_owner, CurrentTime);
    if (XGetSelectionOwner(dpy, a_tray_sel) != tray_owner) {
        XDestroyWindow(dpy, tray_owner);
        tray_owner = None;
        return;
    }
    XEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.xclient.type = ClientMessage;
    ev.xclient.window = root;
    ev.xclient.message_type = ATOM(MANAGER);
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = CurrentTime;
    ev.xclient.data.l[1] = (long)a_tray_sel;
    ev.xclient.data.l[2] = (long)tray_owner;
    XSendEvent(dpy, root, False, StructureNotifyMask, &ev);
    LOGI("XEmbed tray ready");
}

/* ======================================================================
 *  Popups: menu, calendar, volume, notification centre, toast
 * ====================================================================== */

typedef enum { PK_NONE, PK_MENU, PK_CALENDAR, PK_VOLUME, PK_NOTIFS, PK_KBD } PopKind;
typedef enum {
    M_NONE, M_GROUP_ACT, M_ACTIVATE, M_MINIMIZE, M_MAXIMIZE, M_CLOSE, M_MOVE_WS, M_PIN, M_UNPIN, M_LAUNCH,
    M_POS_TOP, M_POS_BOTTOM, M_AUTOHIDE, M_DND, M_RELOAD, M_TRAY_HIDE, M_TRAY_SNI_HIDE, M_TRAY_EXPAND, M_LOGOUT, M_KBD_SET, M_KBD_ADDLANG, M_POWER, M_POWER_YES, M_KBD_SETTINGS, M_SNI_ITEM, M_SNI_SUB
} MenuId;
typedef struct { char label[96]; int id, arg; bool sep, check, disabled; } MenuItem;

static struct {
    PopKind kind;
    Window win;
    cairo_surface_t *surf;
    int x, y, w, h;
    MenuItem items[32];
    int nitems, hover;
    Window target;
    int target_idx;
    RKind owner;
    int cal_y, cal_m;
    int tid;
    bool dragging, drag_mic;
    char sni_id[64];
} pop;

static struct { Window win; cairo_surface_t *surf; uint32_t id; int tid; int w, h; Notif n; } toast;

static void act_start(void);
static void config_reload(const char *why);
static void apply_config(void);
static void notif_dismiss(uint32_t id);
static void notif_clear_all(void);
static void save_state(void) { if (!state_save(&stt)) LOGW("could not save state"); }

static bool popup_is_open(void) { return pop.kind != PK_NONE; }

static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void autohide_arm_all(void);
static void autohide_check(void *ud);

static void popup_close(void)
{
    if (pop.kind == PK_NONE) return;
    timer_cancel(pop.tid);
    pop.tid = 0;
    XUngrabPointer(dpy, CurrentTime);
    XUngrabKeyboard(dpy, CurrentTime);
    if (pop.kind == PK_KBD) popup_kbd_closed();
    if (pop.surf) cairo_surface_destroy(pop.surf);
    if (pop.win) XDestroyWindow(dpy, pop.win);
    pop.surf = NULL;
    pop.win = None;
    pop.kind = PK_NONE;
    pop.dragging = false;
    autohide_arm_all();
    mark_dirty();
    XFlush(dpy);
}

static void popup_idle_close(void *ud) { (void)ud; pop.tid = 0; popup_close(); }

static void popup_touch(void)
{
    timer_cancel(pop.tid);
    pop.tid = timer_add(60000, popup_idle_close, NULL);
}

static void popup_open(PopKind kind, RKind owner, int x, int y, int w, int h)
{
    popup_close();
    int m = mon_for_point(x, y);
    if (x + w + 2 > mons[m].x + mons[m].w) x = mons[m].x + mons[m].w - w - 2;
    if (x < mons[m].x) x = mons[m].x;
    if (y + h + 2 > mons[m].y + mons[m].h) y = mons[m].y + mons[m].h - h - 2;
    if (y < mons[m].y) y = mons[m].y;
    XSetWindowAttributes a;
    memset(&a, 0, sizeof a);
    a.override_redirect = True;
    a.background_pixel = DefaultVisual(dpy, scr) ? th.bg : 0;
    a.border_pixel = th.dim;
    a.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | KeyPressMask;
    Window win = XCreateWindow(dpy, root, x, y, (unsigned)w, (unsigned)h, 1, DefaultDepth(dpy, scr), InputOutput,
                               DefaultVisual(dpy, scr), CWOverrideRedirect | CWBackPixel | CWBorderPixel | CWEventMask, &a);
    pop.kind = kind;
    pop.owner = owner;
    pop.win = win;
    pop.x = x; pop.y = y; pop.w = w; pop.h = h;
    pop.hover = -1;
    pop.surf = cairo_xlib_surface_create(dpy, win, DefaultVisual(dpy, scr), w, h);
    XMapRaised(dpy, win);
    if (XGrabPointer(dpy, win, True, ButtonPressMask | ButtonReleaseMask | PointerMotionMask, GrabModeAsync,
                     GrabModeAsync, None, None, CurrentTime) != GrabSuccess)
        LOGD("pointer grab failed for popup");
    XGrabKeyboard(dpy, win, True, GrabModeAsync, GrabModeAsync, CurrentTime);
    popup_touch();
    mark_dirty();
}

static void popup_resize(int w, int h)
{
    if (w == pop.w && h == pop.h) return;
    pop.w = w; pop.h = h;
    XResizeWindow(dpy, pop.win, (unsigned)w, (unsigned)h);
    cairo_xlib_surface_set_size(pop.surf, w, h);
}

/* Where to put a popup anchored to a region of a panel. */
static void anchor_xy(Panel *p, PRegion *r, int w, int h, int *x, int *y)
{
    *x = p->wx + r->x + r->w / 2 - w / 2;
    *y = cfg.position == 0 ? p->wy + p->h + 4 : p->wy - h - 6;
}

/* ---- menus ---- */

static void menu_reset(void) { pop.nitems = 0; pop.target = None; pop.target_idx = -1; }

static void menu_add(const char *label, int id, int arg, bool check, bool disabled)
{
    if (pop.nitems >= 32) return;
    MenuItem *m = &pop.items[pop.nitems++];
    memset(m, 0, sizeof *m);
    str_copy(m->label, sizeof m->label, label);
    m->id = id; m->arg = arg; m->check = check; m->disabled = disabled;
}

static void menu_sep(void)
{
    if (pop.nitems >= 32 || pop.nitems == 0) return;
    pop.items[pop.nitems] = (MenuItem){ .sep = true };
    pop.nitems++;
}

/* menu_reset() / menu_add() build into `pop` before it is opened, so save the
 * pieces popup_open() would clear. */
static void menu_show(int px, int py)
{
    MenuItem items[32];
    int n = pop.nitems;
    Window tw = pop.target;
    int ti = pop.target_idx;
    char sid[64];
    str_copy(sid, sizeof sid, pop.sni_id);
    memcpy(items, pop.items, sizeof items);
    int w = PX(160), h = PX(8);
    for (int i = 0; i < n; i++) {
        if (items[i].sep) { h += PX(9); continue; }
        int tw2 = (int)text_w(items[i].label, PX(13), false) + PX(52);
        if (tw2 > w) w = tw2;
        h += PX(28);
    }
    int y = cfg.position == 1 ? py - h - 2 : py + 2;
    popup_open(PK_MENU, R_NONE, px, y, w, h);
    memcpy(pop.items, items, sizeof items);
    pop.nitems = n;
    pop.target = tw;
    pop.target_idx = ti;
    str_copy(pop.sni_id, sizeof pop.sni_id, sid);
}

static int menu_item_at(int y)
{
    int yy = PX(4);
    for (int i = 0; i < pop.nitems; i++) {
        int rh = pop.items[i].sep ? PX(9) : PX(28);
        if (y >= yy && y < yy + rh) return pop.items[i].sep ? -1 : i;
        yy += rh;
    }
    return -1;
}

/* ---- calendar ---- */

static void cal_today(void)
{
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    pop.cal_y = tm.tm_year + 1900;
    pop.cal_m = tm.tm_mon;
}

static void calendar_geom(int *cell, int *pad, int *head, int *dhead)
{
    *cell = PX(34); *pad = PX(10); *head = PX(40); *dhead = PX(24);
}

static void calendar_draw(cairo_t *cr)
{
    int cell, pad, head, dhead;
    calendar_geom(&cell, &pad, &head, &dhead);
    char title[64];
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    tm.tm_year = pop.cal_y - 1900; tm.tm_mon = pop.cal_m; tm.tm_mday = 1; tm.tm_hour = 12;
    mktime(&tm);
    if (!strftime(title, sizeof title, "%B %Y", &tm)) title[0] = 0;
    glyph_chevron(cr, pad, pad + (head - PX(24)) / 2.0 - PX(4), PX(24), th.fg, true);
    glyph_chevron(cr, pop.w - pad - PX(24), pad + (head - PX(24)) / 2.0 - PX(4), PX(24), th.fg, false);
    text_draw(cr, title, pop.w / 2.0, pad + head / 2.0 - PX(4), 0, PX(14), true, th.fg, 1.0, 1);
    for (int c = 0; c < 7; c++) {
        struct tm d;
        memset(&d, 0, sizeof d);
        d.tm_wday = (cfg.week_start + c) % 7;
        char nm[24];
        if (!strftime(nm, sizeof nm, "%a", &d)) nm[0] = 0;
        text_draw(cr, nm, pad + c * cell + cell / 2.0, pad + head + dhead / 2.0, cell - 2, PX(10), false, th.dim, 1.0, 1);
    }
    int col = (tm.tm_wday - cfg.week_start + 7) % 7;
    struct tm nx = tm;
    nx.tm_mon++; nx.tm_mday = 0;
    mktime(&nx);
    int dim = nx.tm_mday;
    time_t now = time(NULL);
    struct tm today;
    localtime_r(&now, &today);
    int ch = PX(30);
    for (int d = 1; d <= dim; d++) {
        int idx = col + d - 1;
        int r = idx / 7, c = idx % 7;
        double cx = pad + c * cell + cell / 2.0, cyy = pad + head + dhead + r * ch + ch / 2.0;
        bool is_today = today.tm_year + 1900 == pop.cal_y && today.tm_mon == pop.cal_m && today.tm_mday == d;
        if (is_today) {
            set_rgb(cr, th.accent, 1.0);
            rounded_rect(cr, cx - cell / 2.0 + 2, cyy - ch / 2.0 + 2, cell - 4, ch - 4, PX(6));
            cairo_fill(cr);
        }
        char nb[16];
        snprintf(nb, sizeof nb, "%d", d);
        text_draw(cr, nb, cx, cyy, 0, PX(12), is_today, is_today ? contrast(th.accent) : th.fg, 1.0, 1);
    }
}

static void calendar_open(Panel *p, PRegion *r)
{
    int cell, pad, head, dhead;
    calendar_geom(&cell, &pad, &head, &dhead);
    int w = 7 * cell + 2 * pad, h = pad * 2 + head + dhead + 6 * PX(30);
    int x, y;
    anchor_xy(p, r, w, h, &x, &y);
    popup_open(PK_CALENDAR, R_CLOCK, x, y, w, h);
    cal_today();
}

/* ---- volume, output device, microphone ---- */

static int vol_slider_x0(void) { return PX(18); }
static int vol_slider_x1(void) { return pop.w - PX(18); }

typedef struct { int out_title, out_y0, mic_y, in_title, in_y0, height; } VolLayout;

static VolLayout vol_layout(void)
{
    VolLayout L;
    memset(&L, 0, sizeof L);
    const AudioList *o = audio_sinks(), *in = audio_sources();
    int y = PX(84);
    if (o->n > 0) { L.out_title = y; y += PX(24); L.out_y0 = y; y += o->n * PX(30); }
    if (mic_get()->valid || in->n > 0) {
        y += PX(8);
        L.mic_y = y;
        y += PX(84);
        if (in->n > 0) { L.in_title = y; y += PX(24); L.in_y0 = y; y += in->n * PX(30); }
    }
    L.height = y + PX(8);
    return L;
}

/* Which device row is at y? */
static bool vol_row_at(const VolLayout *L, int y, bool *source, int *idx)
{
    const AudioList *o = audio_sinks(), *in = audio_sources();
    if (o->n > 0 && y >= L->out_y0 && y < L->out_y0 + o->n * PX(30)) { *source = false; *idx = (y - L->out_y0) / PX(30); return true; }
    if (L->mic_y && in->n > 0 && y >= L->in_y0 && y < L->in_y0 + in->n * PX(30)) { *source = true; *idx = (y - L->in_y0) / PX(30); return true; }
    return false;
}

static void glyph_mic(cairo_t *cr, double x, double y, double s, uint32_t col, bool muted)
{
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, s / 24.0, s / 24.0);
    set_rgb(cr, col, muted ? 0.55 : 1.0);
    rounded_rect(cr, 9, 3, 6, 11, 3);
    cairo_fill(cr);
    cairo_set_line_width(cr, 1.8);
    cairo_arc(cr, 12, 11, 6.5, 0.15 * M_PI, 0.85 * M_PI);
    cairo_stroke(cr);
    cairo_move_to(cr, 12, 17.5); cairo_line_to(cr, 12, 21);
    cairo_move_to(cr, 8.5, 21); cairo_line_to(cr, 15.5, 21);
    cairo_stroke(cr);
    if (muted) {
        set_rgb(cr, th.danger, 1.0);
        cairo_set_line_width(cr, 2.2);
        cairo_move_to(cr, 4, 4); cairo_line_to(cr, 20, 20);
        cairo_stroke(cr);
    }
    cairo_restore(cr);
}

static void slider_draw(cairo_t *cr, int y, int pct, bool muted)
{
    int x0 = vol_slider_x0(), x1 = vol_slider_x1();
    set_rgb(cr, th.hover, 1.0);
    rounded_rect(cr, x0, y - PX(3), x1 - x0, PX(6), PX(3));
    cairo_fill(cr);
    if (pct > 100) pct = 100;
    if (pct < 0) pct = 0;
    int kx = x0 + (x1 - x0) * pct / 100;
    set_rgb(cr, muted ? th.dim : th.accent, 1.0);
    rounded_rect(cr, x0, y - PX(3), kx - x0, PX(6), PX(3));
    cairo_fill(cr);
    set_rgb(cr, th.fg, 1.0);
    cairo_arc(cr, kx, y, PX(8), 0, 2 * M_PI);
    cairo_fill(cr);
}

static void device_rows_draw(cairo_t *cr, const AudioList *l, int title_y, int y0, const char *title, bool source)
{
    text_draw(cr, title, PX(16), title_y + PX(14), pop.w - PX(32), PX(11), false, th.dim, 1.0, 0);
    for (int i = 0; i < l->n; i++) {
        int y = y0 + i * PX(30);
        bool hv = pop.hover == (source ? 2000 : 1000) + i;
        if (hv) { set_rgb(cr, th.hover, 1.0); rounded_rect(cr, PX(6), y, pop.w - PX(12), PX(28), PX(6)); cairo_fill(cr); }
        if (l->dev[i].is_default) {
            set_rgb(cr, th.accent, 1.0);
            cairo_arc(cr, PX(20), y + PX(14), PX(4.5), 0, 2 * M_PI);
            cairo_fill(cr);
        }
        text_draw(cr, l->dev[i].name, PX(34), y + PX(14), pop.w - PX(48), PX(13), l->dev[i].is_default, th.fg,
                  l->dev[i].is_default ? 1.0 : 0.85, 0);
    }
}

static void volume_draw(cairo_t *cr)
{
    const VolInfo *v = vol_get();
    VolLayout L = vol_layout();
    glyph_speaker(cr, PX(14), PX(10), PX(28), th.fg, v->pct, v->muted);
    char b[24];
    snprintf(b, sizeof b, "%d%%", v->pct);
    text_draw(cr, b, pop.w - PX(16), PX(24), 0, PX(14), true, th.fg, 1.0, 2);
    text_draw(cr, T("Volume", "مستوى الصوت"), PX(52), PX(24), 0, PX(13), false, th.fg, 0.85, 0);
    slider_draw(cr, PX(58), v->pct, v->muted);

    if (L.out_title)
        device_rows_draw(cr, audio_sinks(), L.out_title, L.out_y0, T("Output device", "مخرج الصوت"), false);

    if (L.mic_y) {
        const VolInfo *m = mic_get();
        set_rgb(cr, th.dim, 0.4);
        cairo_rectangle(cr, PX(10), L.mic_y - PX(4), pop.w - PX(20), 1);
        cairo_fill(cr);
        glyph_mic(cr, PX(14), L.mic_y + PX(10), PX(28), th.fg, m->muted);
        snprintf(b, sizeof b, "%d%%", m->valid ? m->pct : 0);
        text_draw(cr, b, pop.w - PX(16), L.mic_y + PX(24), 0, PX(14), true, th.fg, 1.0, 2);
        text_draw(cr, T("Microphone", "الميكروفون"), PX(52), L.mic_y + PX(24), 0, PX(13), false, th.fg, 0.85, 0);
        slider_draw(cr, L.mic_y + PX(58), m->valid ? m->pct : 0, m->muted);
        if (L.in_title)
            device_rows_draw(cr, audio_sources(), L.in_title, L.in_y0, T("Input device", "مدخل الصوت"), true);
    }
}

static int slider_pct(int x)
{
    int x0 = vol_slider_x0(), x1 = vol_slider_x1();
    int pct = (x - x0) * 100 / (x1 - x0);
    return pct < 0 ? 0 : pct > 100 ? 100 : pct;
}

static void volume_drag(int x)
{
    static int64_t last;
    int pct = slider_pct(x);
    int64_t now = mono_ms();
    if (now - last < 70 && pct != 0 && pct != 100) return;
    last = now;
    if (pop.drag_mic) mic_set(pct); else vol_set(pct);
}

static void audio_changed_cb(void) { mark_dirty(); }

/* ---- notification centre ---- */

static int nc_row(void) { return PX(62); }
static int nc_head(void) { return PX(46); }
static int nc_visible(void) { return nnotifs > 7 ? 7 : nnotifs; }
static int nc_height(void) { return nc_head() + (nnotifs ? nc_visible() * nc_row() : PX(54)) + PX(6); }

static void notifs_draw(cairo_t *cr)
{
    int W = pop.w;
    char b[80];
    snprintf(b, sizeof b, "%s (%d)", T("Notifications", "الإشعارات"), nnotifs);
    text_draw(cr, b, PX(14), nc_head() / 2.0, W / 2.0, PX(14), true, th.fg, 1.0, 0);
    int bw = PX(86), bh = PX(26), by = (nc_head() - bh) / 2;
    int cx = W - PX(10) - bw;
    set_rgb(cr, th.hover, 1.0);
    rounded_rect(cr, cx, by, bw, bh, PX(6)); cairo_fill(cr);
    text_draw(cr, T("Clear all", "مسح الكل"), cx + bw / 2.0, by + bh / 2.0, bw - 6, PX(12), false, th.fg, 1.0, 1);
    int dx = cx - PX(8) - bw;
    set_rgb(cr, stt.dnd ? th.accent : th.hover, 1.0);
    rounded_rect(cr, dx, by, bw, bh, PX(6)); cairo_fill(cr);
    text_draw(cr, T("Do not disturb", "عدم الإزعاج"), dx + bw / 2.0, by + bh / 2.0, bw - 6, PX(11), false,
              stt.dnd ? contrast(th.accent) : th.fg, 1.0, 1);
    if (!nnotifs) {
        text_draw(cr, T("No new notifications", "لا توجد إشعارات جديدة"), W / 2.0, nc_head() + PX(27), W - 20, PX(13), false, th.dim, 1.0, 1);
        return;
    }
    for (int i = 0; i < nc_visible(); i++) {
        Notif *n = &notifs[nnotifs - 1 - i];
        int y = nc_head() + i * nc_row();
        set_rgb(cr, th.dim, 0.25);
        cairo_rectangle(cr, PX(10), y, W - PX(20), 1);
        cairo_fill(cr);
        set_rgb(cr, n->urgency >= 2 ? th.danger : th.accent, 1.0);
        cairo_rectangle(cr, PX(10), y + PX(10), PX(3), nc_row() - PX(20));
        cairo_fill(cr);
        char tm[16];
        struct tm t;
        localtime_r(&n->ts, &t);
        if (!strftime(tm, sizeof tm, "%H:%M", &t)) tm[0] = 0;
        snprintf(b, sizeof b, "%s  ·  %s", n->app[0] ? n->app : "?", tm);
        text_draw(cr, b, PX(22), y + PX(15), W - PX(70), PX(10), false, th.dim, 1.0, 0);
        text_draw(cr, n->summary, PX(22), y + PX(32), W - PX(70), PX(13), true, th.fg, 1.0, 0);
        text_draw(cr, n->body, PX(22), y + PX(49), W - PX(70), PX(11), false, th.fg, 0.8, 0);
        text_draw(cr, "\xC3\x97", W - PX(24), y + nc_row() / 2.0, 0, PX(18), false, th.dim, 1.0, 1);
    }
}

static void notifs_open(Panel *p, PRegion *r)
{
    int w = PX(380), h = nc_height();
    int x, y;
    anchor_xy(p, r, w, h, &x, &y);
    popup_open(PK_NOTIFS, R_NOTIF, x, y, w, h);
}

static void volume_open(Panel *p, PRegion *r)
{
    int w = PX(300);
    int h = vol_layout().height;
    int x, y;
    anchor_xy(p, r, w, h, &x, &y);
    popup_open(PK_VOLUME, R_VOL, x, y, w, h);
    vol_refresh();
    audio_refresh(audio_changed_cb);
}

/* ---- keyboard: layouts (every XKB language, with search) and settings ---- */

enum { KZ_NONE, KZ_TAB, KZ_ACTIVE, KZ_UP, KZ_DEL, KZ_SEARCH, KZ_RES, KZ_OPT };
#define KUI_OPTS    5
#define KUI_MAXRES  1024
#define KUI_HEAD    PX(40)
#define KUI_ROW     PX(30)
#define KUI_RES     PX(26)
#define KUI_OROW    PX(36)

static struct {
    int  tab;                       /* 0 = layouts, 1 = settings */
    char q[64];
    int  res[KUI_MAXRES], nres, scroll, sel;
    XIM  im;
    XIC  ic;
    bool im_tried;
} kui;

static void grab_keys(void);

static const char *const kui_switch_vals[] = {
    "grp:alt_shift_toggle", "grp:ctrl_shift_toggle", "grp:alt_space_toggle", "grp:win_space_toggle",
    "grp:ctrl_space_toggle", "grp:caps_toggle", "grp:shifts_toggle", "grp:alts_toggle", "grp:ctrls_toggle",
    "grp:ctrl_alt_toggle", "none" };
static const char *const kui_caps_vals[] = {
    "default", "caps:escape", "caps:swapescape", "ctrl:nocaps", "caps:backspace", "caps:super", "caps:none" };
static const char *const kui_shortcut_vals[] = { "super+space", "ctrl+space", "alt+space", "ctrl+alt+space", "none" };
static const int kui_delay_vals[] = { 150, 200, 250, 300, 400, 500, 660, 800, 1000 };
static const int kui_rate_vals[]  = { 10, 15, 20, 25, 30, 40, 50, 60 };

static int kui_nact(void)
{
    KbdSet k;
    kbd_current(&k);
    return kbd_known && k.n > 0 ? k.n : 1;
}

static int kui_rows(void)
{
    int maxh = mons[0].h - PX(120);
    int fixed = KUI_HEAD + 4 * KUI_ROW + PX(8) + PX(32) + PX(6) + PX(10);
    int r = (maxh - fixed) / KUI_RES;
    return r < 3 ? 3 : r > 8 ? 8 : r;
}

static int kui_height(void)
{
    if (kui.tab == 1) return KUI_HEAD + PX(4) + KUI_OPTS * KUI_OROW + PX(10);
    return KUI_HEAD + kui_nact() * KUI_ROW + PX(8) + PX(32) + PX(6) + kui_rows() * KUI_RES + PX(10);
}

static void kui_clamp(void)
{
    int rows = kui_rows();
    if (kui.sel >= 0) {
        if (kui.sel < kui.scroll) kui.scroll = kui.sel;
        if (kui.sel >= kui.scroll + rows) kui.scroll = kui.sel - rows + 1;
    }
    int mx = kui.nres - rows;
    if (mx < 0) mx = 0;
    if (kui.scroll > mx) kui.scroll = mx;
    if (kui.scroll < 0) kui.scroll = 0;
}

static void kui_refilter(void)
{
    kui.nres = kbddb_search(kui.q, kui.res, KUI_MAXRES);
    kui.scroll = 0;
    kui.sel = kui.nres ? 0 : -1;
}

static bool kui_hit(int x, int y, int *z, int *i)
{
    *z = KZ_NONE;
    *i = 0;
    if (y < KUI_HEAD) {
        for (int t = 0; t < 2; t++) {
            int tx = PX(10) + t * (PX(130) + PX(6));
            if (x >= tx && x < tx + PX(130) && y >= PX(6) && y < PX(34)) { *z = KZ_TAB; *i = t; return true; }
        }
        return false;
    }
    if (kui.tab == 1) {
        int y0 = KUI_HEAD + PX(4);
        if (y < y0) return false;
        int r = (y - y0) / KUI_OROW;
        if (r < KUI_OPTS) { *z = KZ_OPT; *i = r; return true; }
        return false;
    }
    int n = kui_nact();
    if (y < KUI_HEAD + n * KUI_ROW) {
        int r = (y - KUI_HEAD) / KUI_ROW;
        *i = r;
        *z = x >= pop.w - PX(36) ? KZ_DEL : x >= pop.w - PX(70) ? KZ_UP : KZ_ACTIVE;
        return true;
    }
    int ys = KUI_HEAD + n * KUI_ROW + PX(8);
    if (y >= ys && y < ys + PX(32)) { *z = KZ_SEARCH; return true; }
    int yr = ys + PX(32) + PX(6);
    if (y >= yr) {
        int r = (y - yr) / KUI_RES;
        if (r < kui_rows() && kui.scroll + r < kui.nres) { *z = KZ_RES; *i = r; return true; }
    }
    return false;
}

/* ---- the settings rows ---- */
static const char *kui_cur_switch(void)
{
    if (cfg.kbd_switch[0]) return cfg.kbd_switch;
    static char b[48];
    char o[320];
    str_copy(o, sizeof o, kbd_opts);
    char *sp = NULL;
    for (char *t = strtok_r(o, ",", &sp); t; t = strtok_r(NULL, ",", &sp)) if (opt_is_switch(t)) { str_copy(b, sizeof b, t); return b; }
    return "none";
}

static const char *kui_cur_caps(void)
{
    if (cfg.kbd_caps[0]) return cfg.kbd_caps;
    static char b[48];
    char o[320];
    str_copy(o, sizeof o, kbd_opts);
    char *sp = NULL;
    for (char *t = strtok_r(o, ",", &sp); t; t = strtok_r(NULL, ",", &sp)) if (opt_is_caps(t)) { str_copy(b, sizeof b, t); return b; }
    return "default";
}

static void kui_cur_repeat(int *delay, int *rate)
{
    unsigned d = 500, i = 33;
    if (xkb_event >= 0) XkbGetAutoRepeatRate(dpy, XkbUseCoreKbd, &d, &i);
    *delay = cfg.kbd_repeat_delay ? cfg.kbd_repeat_delay : (int)d;
    *rate = cfg.kbd_repeat_rate ? cfg.kbd_repeat_rate : (i ? (int)(1000 / i) : 30);
}

static const char *kui_value_text(int row, char *buf, size_t n)
{
    buf[0] = 0;
    if (row == 0) {
        const char *v = kui_cur_switch();
        if (!strcmp(v, "none")) return T("Disabled", "معطل");
        const char *d = kbddb_option(v);
        snprintf(buf, n, "%s", d ? d : v);
    } else if (row == 1) {
        const char *v = kui_cur_caps();
        if (!strcmp(v, "default")) return T("Default", "الافتراضي");
        if (!strcmp(v, "caps:escape")) return T("Also acts as Esc", "يعمل أيضاً كـ Esc");
        if (!strcmp(v, "caps:swapescape")) return T("Swap with Esc", "تبديل مع Esc");
        if (!strcmp(v, "ctrl:nocaps")) return T("Acts as Ctrl", "يعمل كـ Ctrl");
        if (!strcmp(v, "caps:backspace")) return T("Acts as Backspace", "يعمل كـ Backspace");
        if (!strcmp(v, "caps:super")) return T("Acts as Super", "يعمل كـ Super");
        if (!strcmp(v, "caps:none")) return T("Disabled", "معطل");
        snprintf(buf, n, "%s", v);
    } else if (row == 2) {
        int d, r;
        kui_cur_repeat(&d, &r);
        snprintf(buf, n, "%d ms", d);
    } else if (row == 3) {
        int d, r;
        kui_cur_repeat(&d, &r);
        snprintf(buf, n, "%d / s", r);
    } else {
        if (!strcasecmp(cfg.kbd_shortcut, "none") || !cfg.kbd_shortcut[0]) return T("Disabled", "معطل");
        snprintf(buf, n, "%s", cfg.kbd_shortcut);
        for (char *c = buf; *c; c++) { if (c == buf || c[-1] == '+') *c = (char)toupper((unsigned char)*c); }
    }
    return buf;
}

static const char *cycle_str(const char *const *v, int n, const char *cur, int dir)
{
    int idx = -1;
    for (int i = 0; i < n; i++) if (!strcmp(v[i], cur)) idx = i;
    if (idx < 0) return dir > 0 ? v[0] : v[n - 1];
    return v[(idx + dir + n) % n];
}

static int cycle_num(const int *v, int n, int cur, int dir)
{
    if (dir > 0) { for (int i = 0; i < n; i++) if (v[i] > cur) return v[i]; return v[0]; }
    for (int i = n - 1; i >= 0; i--) if (v[i] < cur) return v[i];
    return v[n - 1];
}

static void kui_cycle(int row, int dir)
{
    int d, r;
    kui_cur_repeat(&d, &r);
    if (row == 0) kbd_set_option("kbd_switch", cycle_str(kui_switch_vals, COUNT(kui_switch_vals), kui_cur_switch(), dir));
    else if (row == 1) kbd_set_option("kbd_caps", cycle_str(kui_caps_vals, COUNT(kui_caps_vals), kui_cur_caps(), dir));
    else if (row == 2) kbd_set_repeat(cycle_num(kui_delay_vals, COUNT(kui_delay_vals), d, dir), r);
    else if (row == 3) kbd_set_repeat(d, cycle_num(kui_rate_vals, COUNT(kui_rate_vals), r, dir));
    else if (row == 4) {
        const char *nv = cycle_str(kui_shortcut_vals, COUNT(kui_shortcut_vals), cfg.kbd_shortcut, dir);
        str_copy(cfg.kbd_shortcut, sizeof cfg.kbd_shortcut, nv);
        const char *v[1] = { nv };
        config_update("kbd_shortcut", v, 1);
        grab_keys();
    }
    mark_dirty();
}

/* ---- drawing ---- */
static void kui_draw(cairo_t *cr)
{
    const int W = pop.w;
    const char *tabs[2] = { T("Languages", "اللغات"), T("Settings", "الإعدادات") };
    for (int t = 0; t < 2; t++) {
        int tx = PX(10) + t * (PX(130) + PX(6));
        bool act = kui.tab == t, hv = pop.hover == KZ_TAB * 1000 + t;
        if (act || hv) {
            set_rgb(cr, act ? th.accent : th.hover, act ? 0.95 : 1.0);
            rounded_rect(cr, tx, PX(6), PX(130), PX(28), PX(6));
            cairo_fill(cr);
        }
        text_draw(cr, tabs[t], tx + PX(65), PX(20), PX(120), PX(13), act, act ? contrast(th.accent) : th.fg, 1.0, 1);
    }

    if (kui.tab == 1) {
        for (int r = 0; r < KUI_OPTS; r++) {
            static const char *en[KUI_OPTS] = { "Switch layout with", "Caps Lock key", "Repeat delay", "Repeat speed", "Panel shortcut" };
            static const char *ar[KUI_OPTS] = { "تبديل اللغة بـ", "زر Caps Lock", "تأخير التكرار", "سرعة التكرار", "اختصار اللوحة" };
            int yy = KUI_HEAD + PX(4) + r * KUI_OROW;
            if (pop.hover == KZ_OPT * 1000 + r) { set_rgb(cr, th.hover, 1.0); rounded_rect(cr, PX(6), yy, W - PX(12), KUI_OROW - PX(2), PX(6)); cairo_fill(cr); }
            int pw = PX(200), px = W - PX(14) - pw;
            text_draw(cr, T(en[r], ar[r]), PX(16), yy + KUI_OROW / 2.0, px - PX(24), PX(13), false, th.fg, 1.0, 0);
            glyph_chevron(cr, px - PX(2), yy + (KUI_OROW - PX(20)) / 2.0 - PX(1), PX(20), th.dim, true);
            glyph_chevron(cr, px + pw - PX(18), yy + (KUI_OROW - PX(20)) / 2.0 - PX(1), PX(20), th.dim, false);
            char vb[160];
            const char *vt = kui_value_text(r, vb, sizeof vb);
            text_draw(cr, vt, px + pw / 2.0, yy + KUI_OROW / 2.0, pw - PX(44), PX(13), true, th.accent, 1.0, 1);
        }
        return;
    }

    KbdSet k;
    kbd_current(&k);
    int n = kui_nact();
    for (int i = 0; i < n; i++) {
        int yy = KUI_HEAD + i * KUI_ROW;
        int hz = pop.hover / 1000, hi = pop.hover % 1000;
        bool rowhv = hi == i && (hz == KZ_ACTIVE || hz == KZ_UP || hz == KZ_DEL);
        if (rowhv) { set_rgb(cr, th.hover, 1.0); rounded_rect(cr, PX(4), yy, W - PX(8), KUI_ROW - PX(2), PX(5)); cairo_fill(cr); }
        if (!kbd_known || k.n == 0) {
            text_draw(cr, T("Layouts are not available (setxkbmap not found)", "اللغات غير متاحة (setxkbmap غير موجود)"),
                      PX(16), yy + KUI_ROW / 2.0, W - PX(32), PX(12), false, th.dim, 1.0, 0);
            break;
        }
        if (i == kbd_group) {
            set_rgb(cr, th.accent, 1.0);
            cairo_set_line_width(cr, PX(2));
            cairo_move_to(cr, PX(11), yy + KUI_ROW / 2.0);
            cairo_line_to(cr, PX(15), yy + KUI_ROW / 2.0 + PX(4));
            cairo_line_to(cr, PX(22), yy + KUI_ROW / 2.0 - PX(5));
            cairo_stroke(cr);
        }
        char lb[128];
        kbd_label(k.lay[i], k.var[i], lb, sizeof lb);
        text_draw(cr, lb, PX(30), yy + KUI_ROW / 2.0, W - PX(110), PX(13), i == kbd_group, th.fg, 1.0, 0);
        if (n > 1) {
            if (i > 0) {
                bool h = rowhv && hz == KZ_UP;
                set_rgb(cr, h ? th.accent : th.dim, 1.0);
                cairo_set_line_width(cr, PX(2));
                double cx = W - PX(52), cy = yy + KUI_ROW / 2.0;
                cairo_move_to(cr, cx - PX(5), cy + PX(3));
                cairo_line_to(cr, cx, cy - PX(3));
                cairo_line_to(cr, cx + PX(5), cy + PX(3));
                cairo_stroke(cr);
            }
            bool h = rowhv && hz == KZ_DEL;
            text_draw(cr, "\xC3\x97", W - PX(18), yy + KUI_ROW / 2.0, 0, PX(18), false, h ? th.danger : th.dim, 1.0, 1);
        }
    }

    int ys = KUI_HEAD + n * KUI_ROW + PX(8);
    set_rgb(cr, th.hover, 1.0);
    rounded_rect(cr, PX(10), ys, W - PX(20), PX(32), PX(6));
    cairo_fill(cr);
    if (kui.q[0]) {
        text_draw(cr, kui.q, PX(20), ys + PX(16), W - PX(90), PX(13), false, th.fg, 1.0, 0);
        double cx = PX(20) + text_w(kui.q, PX(13), false) + 1;
        set_rgb(cr, th.accent, 1.0);
        cairo_rectangle(cr, cx, ys + PX(8), PX(1) > 1 ? PX(1) : 1, PX(16));
        cairo_fill(cr);
    } else {
        text_draw(cr, T("Type to search all languages…", "اكتب للبحث في كل اللغات…"), PX(20), ys + PX(16), W - PX(90), PX(13), false, th.dim, 1.0, 0);
    }
    char cnt[24];
    snprintf(cnt, sizeof cnt, "%d", kui.nres);
    text_draw(cr, cnt, W - PX(18), ys + PX(16), 0, PX(11), false, th.dim, 1.0, 2);

    int yr = ys + PX(32) + PX(6), rows = kui_rows();
    if (!kui.nres) text_draw(cr, T("No matching language", "لا توجد لغة مطابقة"), W / 2.0, yr + PX(14), W - PX(32), PX(12), false, th.dim, 1.0, 1);
    for (int r = 0; r < rows; r++) {
        int idx = kui.scroll + r;
        if (idx >= kui.nres) break;
        const KbdEntry *e = kbddb_at(kui.res[idx]);
        if (!e) continue;
        int yy = yr + r * KUI_RES;
        bool on = false;
        for (int j = 0; j < k.n; j++) if (!strcmp(k.lay[j], e->code) && !strcmp(k.var[j], e->variant)) on = true;
        bool hl = idx == kui.sel;
        if (hl) { set_rgb(cr, th.accent, 0.95); rounded_rect(cr, PX(4), yy, W - PX(14), KUI_RES - PX(2), PX(5)); cairo_fill(cr); }
        uint32_t fg = hl ? contrast(th.accent) : th.fg;
        if (on) {
            set_rgb(cr, fg, 1.0);
            cairo_set_line_width(cr, PX(2));
            cairo_move_to(cr, PX(11), yy + KUI_RES / 2.0);
            cairo_line_to(cr, PX(15), yy + KUI_RES / 2.0 + PX(4));
            cairo_line_to(cr, PX(22), yy + KUI_RES / 2.0 - PX(5));
            cairo_stroke(cr);
        }
        char lb[160], code[80];
        kbd_label(e->code, e->variant, lb, sizeof lb);
        if (e->variant[0]) snprintf(code, sizeof code, "%s(%s)", e->code, e->variant); else snprintf(code, sizeof code, "%s", e->code);
        int cw = (int)text_w(code, PX(11), false) + PX(6);
        if (cw > PX(120)) cw = PX(120);
        text_draw(cr, lb, PX(30), yy + KUI_RES / 2.0, W - PX(60) - cw, PX(13), false, fg, 1.0, 0);
        text_draw(cr, code, W - PX(18), yy + KUI_RES / 2.0, PX(120), PX(11), false, fg, 0.65, 2);
    }
    if (kui.nres > rows) {
        double th_ = rows * (double)KUI_RES, tr = th_ * rows / kui.nres;
        if (tr < PX(16)) tr = PX(16);
        double ty = yr + (th_ - tr) * kui.scroll / (kui.nres - rows);
        set_rgb(cr, th.dim, 0.5);
        rounded_rect(cr, W - PX(7), ty, PX(3), tr, PX(1.5));
        cairo_fill(cr);
    }
}

/* ---- input ---- */
static void kui_toggle_entry(int idx)
{
    const KbdEntry *e = idx >= 0 && idx < kui.nres ? kbddb_at(kui.res[idx]) : NULL;
    if (!e) return;
    KbdSet k;
    kbd_current(&k);
    for (int j = 0; j < k.n; j++)
        if (!strcmp(k.lay[j], e->code) && !strcmp(k.var[j], e->variant)) { kbd_remove(j); return; }   /* already active: remove it */
    kbd_add_entry(e->code, e->variant);
}

static void kui_press(int x, int y, int b)
{
    if (b == 4 || b == 5) {
        if (kui.tab == 0) { kui.scroll += b == 4 ? -3 : 3; kui_clamp(); mark_dirty(); }
        return;
    }
    int z, i;
    if (!kui_hit(x, y, &z, &i)) return;
    switch (z) {
    case KZ_TAB: if (b == 1) kui.tab = i; break;
    case KZ_ACTIVE: if (b == 1) kbd_set(i); break;
    case KZ_UP: if (b == 1) kbd_move_up(i); break;
    case KZ_DEL: if (b == 1) kbd_remove(i); break;
    case KZ_RES: if (b == 1) kui_toggle_entry(kui.scroll + i); break;
    case KZ_OPT: if (b == 1 || b == 3) kui_cycle(i, b == 1 ? 1 : -1); break;
    default: break;
    }
    mark_dirty();
}

static void kui_motion(int x, int y)
{
    int z, i, hv = -1;
    if (kui_hit(x, y, &z, &i) && z != KZ_SEARCH) {
        hv = z * 1000 + i;
        if (z == KZ_RES) kui.sel = kui.scroll + i;
    }
    if (hv != pop.hover) { pop.hover = hv; mark_dirty(); }
}

/* returns true when the key was used */
static bool kui_key(XKeyEvent *e, KeySym ks)
{
    if (ks == XK_Escape) return false;
    if (ks == XK_Tab) { kui.tab = !kui.tab; popup_resize(pop.w, kui_height()); mark_dirty(); return true; }
    if (kui.tab != 0) return true;
    int rows = kui_rows();
    if (ks == XK_Down || ks == XK_Up || ks == XK_Page_Down || ks == XK_Page_Up || ks == XK_Home || ks == XK_End) {
        if (kui.nres) {
            int s = kui.sel < 0 ? 0 : kui.sel;
            if (ks == XK_Down) s++;
            else if (ks == XK_Up) s--;
            else if (ks == XK_Page_Down) s += rows;
            else if (ks == XK_Page_Up) s -= rows;
            else if (ks == XK_Home) s = 0;
            else s = kui.nres - 1;
            kui.sel = s < 0 ? 0 : s >= kui.nres ? kui.nres - 1 : s;
            pop.hover = -1;
            kui_clamp();
        }
        mark_dirty();
        return true;
    }
    if (ks == XK_Return || ks == XK_KP_Enter) { if (kui.sel >= 0) kui_toggle_entry(kui.sel); mark_dirty(); return true; }
    if (ks == XK_BackSpace) {
        size_t l = strlen(kui.q);
        while (l > 0) { l--; if (((unsigned char)kui.q[l] & 0xC0) != 0x80) break; }
        kui.q[l] = 0;
        kui_refilter();
        mark_dirty();
        return true;
    }
    if (e->state & (ControlMask | Mod1Mask | Mod4Mask)) return true;
    char buf[32];
    int len = 0;
    KeySym k2;
    if (kui.ic) {
        Status st = 0;
        len = Xutf8LookupString(kui.ic, e, buf, (int)sizeof buf - 1, &k2, &st);
        if (st != XLookupChars && st != XLookupBoth) len = 0;
    } else {
        len = XLookupString(e, buf, (int)sizeof buf - 1, &k2, NULL);
    }
    if (len <= 0) return true;
    buf[len] = 0;
    if (len == 1 && ((unsigned char)buf[0] < 0x20 || buf[0] == 0x7f)) return true;
    if (strlen(kui.q) + (size_t)len < sizeof kui.q) {
        strcat(kui.q, buf);
        kui_refilter();
        mark_dirty();
    }
    return true;
}

static void kbd_ui_open(int tab)
{
    kbddb_load();
    kui.tab = tab ? 1 : 0;
    kui.q[0] = 0;
    kui_refilter();
    Panel *pp = NULL;
    PRegion *rr = NULL;
    for (int i = 0; i < npanels && !rr; i++)
        for (int j = 0; j < panels[i].nreg; j++)
            if (panels[i].reg[j].kind == R_KBD) { pp = &panels[i]; rr = &pp->reg[j]; break; }
    int w = PX(400), h = kui_height(), x, y;
    if (rr) anchor_xy(pp, rr, w, h, &x, &y);
    else { x = mons[0].x + mons[0].w - w - PX(10); y = cfg.position == 0 ? PX(50) : mons[0].y + mons[0].h - h - PX(50); }
    popup_open(PK_KBD, R_KBD, x, y, w, h);
    if (!kui.im_tried) {
        kui.im_tried = true;
        XSetLocaleModifiers("@im=none");
        kui.im = XOpenIM(dpy, NULL, NULL, NULL);
    }
    if (kui.im)
        kui.ic = XCreateIC(kui.im, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow, pop.win,
                           XNFocusWindow, pop.win, NULL);
}

static void popup_kbd_closed(void)
{
    if (kui.ic) { XDestroyIC(kui.ic); kui.ic = NULL; }
}

static void popup_draw(void)
{
    if (pop.kind == PK_NONE || !pop.surf) return;
    if (pop.kind == PK_NOTIFS) popup_resize(pop.w, nc_height());
    if (pop.kind == PK_VOLUME) {
        int nh = vol_layout().height;
        if (nh != pop.h) {
            if (cfg.position != 0) { pop.y -= nh - pop.h; if (pop.y < 0) pop.y = 0; }
            XMoveWindow(dpy, pop.win, pop.x, pop.y);
            popup_resize(pop.w, nh);
        }
    }
    if (pop.kind == PK_KBD) {
        int nh = kui_height();
        if (nh != pop.h) {
            if (cfg.position != 0) { pop.y -= nh - pop.h; if (pop.y < 0) pop.y = 0; }
            XMoveWindow(dpy, pop.win, pop.x, pop.y);
            popup_resize(pop.w, nh);
        }
    }
    cairo_t *cr = cairo_create(pop.surf);
    set_rgb(cr, th.bg, 1.0);
    cairo_paint(cr);
    switch (pop.kind) {
    case PK_MENU: {
        int y = PX(4);
        for (int i = 0; i < pop.nitems; i++) {
            MenuItem *m = &pop.items[i];
            if (m->sep) {
                set_rgb(cr, th.dim, 0.4);
                cairo_rectangle(cr, PX(8), y + PX(4), pop.w - PX(16), 1);
                cairo_fill(cr);
                y += PX(9);
                continue;
            }
            int rh = PX(28);
            bool hv = i == pop.hover && !m->disabled;
            if (hv) { set_rgb(cr, th.accent, 0.95); rounded_rect(cr, PX(4), y, pop.w - PX(8), rh, PX(5)); cairo_fill(cr); }
            uint32_t fg = hv ? contrast(th.accent) : th.fg;
            if (m->check) {
                set_rgb(cr, fg, 1.0);
                cairo_set_line_width(cr, PX(2));
                cairo_move_to(cr, PX(11), y + rh / 2.0);
                cairo_line_to(cr, PX(15), y + rh / 2.0 + PX(4));
                cairo_line_to(cr, PX(22), y + rh / 2.0 - PX(5));
                cairo_stroke(cr);
            }
            text_draw(cr, m->label, PX(30), y + rh / 2.0, pop.w - PX(40), PX(13), false, fg, m->disabled ? 0.45 : 1.0, 0);
            y += rh;
        }
        break;
    }
    case PK_CALENDAR: calendar_draw(cr); break;
    case PK_VOLUME:   volume_draw(cr); break;
    case PK_NOTIFS:   notifs_draw(cr); break;
    case PK_KBD:      kui_draw(cr); break;
    default: break;
    }
    cairo_destroy(cr);
    cairo_surface_flush(pop.surf);
}

/* ---- toast ---- */

static void toast_hide(void)
{
    timer_cancel(toast.tid);
    toast.tid = 0;
    toast.id = 0;
    if (toast.surf) { cairo_surface_destroy(toast.surf); toast.surf = NULL; }
    if (toast.win) { XDestroyWindow(dpy, toast.win); toast.win = None; }
}

static void toast_expire(void *ud) { (void)ud; toast.tid = 0; toast_hide(); }

static void toast_draw(void)
{
    if (!toast.win || !toast.surf) return;
    cairo_t *cr = cairo_create(toast.surf);
    set_rgb(cr, th.bg, 1.0);
    cairo_paint(cr);
    set_rgb(cr, toast.n.urgency >= 2 ? th.danger : th.accent, 1.0);
    cairo_rectangle(cr, 0, 0, PX(5), toast.h);
    cairo_fill(cr);
    text_draw(cr, toast.n.app, PX(16), PX(15), toast.w - PX(30), PX(10), false, th.dim, 1.0, 0);
    text_draw(cr, toast.n.summary, PX(16), PX(35), toast.w - PX(30), PX(14), true, th.fg, 1.0, 0);
    text_draw(cr, toast.n.body, PX(16), PX(56), toast.w - PX(30), PX(12), false, th.fg, 0.85, 0);
    cairo_destroy(cr);
    cairo_surface_flush(toast.surf);
}

static void toast_show(const Notif *n, int ms)
{
    toast_hide();
    toast.n = *n;
    toast.id = n->id;
    toast.w = PX(340);
    toast.h = PX(72);
    int h0 = npanels ? panels[0].h : PX(cfg.height);
    int x = mons[0].x + mons[0].w - toast.w - PX(12);
    int y = cfg.position == 0 ? mons[0].y + h0 + PX(8) : mons[0].y + mons[0].h - h0 - toast.h - PX(8);
    XSetWindowAttributes a;
    memset(&a, 0, sizeof a);
    a.override_redirect = True;
    a.background_pixel = th.bg;
    a.border_pixel = th.dim;
    a.event_mask = ExposureMask | ButtonPressMask;
    toast.win = XCreateWindow(dpy, root, x, y, (unsigned)toast.w, (unsigned)toast.h, 1, DefaultDepth(dpy, scr),
                              InputOutput, DefaultVisual(dpy, scr),
                              CWOverrideRedirect | CWBackPixel | CWBorderPixel | CWEventMask, &a);
    toast.surf = cairo_xlib_surface_create(dpy, toast.win, DefaultVisual(dpy, scr), toast.w, toast.h);
    XMapRaised(dpy, toast.win);
    toast.tid = timer_add((unsigned)ms, toast_expire, NULL);
    mark_dirty();
}

static void toast_message(const char *summary, const char *body)
{
    Notif n;
    memset(&n, 0, sizeof n);
    str_copy(n.app, sizeof n.app, "Nema Panel");
    str_copy(n.summary, sizeof n.summary, summary);
    str_copy(n.body, sizeof n.body, body);
    n.urgency = 1;
    n.ts = time(NULL);
    toast_show(&n, 4000);
}

/* ---- notification store API (called from dbus.c too) ---- */

uint32_t panel_notify(const char *app, uint32_t replaces, const char *summary, const char *body, int urgency, int expire_ms)
{
    int idx = -1;
    if (replaces) for (int i = 0; i < nnotifs; i++) if (notifs[i].id == replaces) { idx = i; break; }
    Notif n;
    memset(&n, 0, sizeof n);
    n.id = idx >= 0 ? replaces : next_nid++;
    if (next_nid == 0) next_nid = 1;
    str_copy(n.app, sizeof n.app, app);
    str_copy(n.summary, sizeof n.summary, summary);
    str_copy(n.body, sizeof n.body, body);
    n.urgency = urgency;
    n.ts = time(NULL);
    if (idx >= 0) { memmove(&notifs[idx], &notifs[idx + 1], (size_t)(nnotifs - idx - 1) * sizeof(Notif)); nnotifs--; }
    if (nnotifs >= MAX_NOTIFS) { memmove(&notifs[0], &notifs[1], (size_t)(nnotifs - 1) * sizeof(Notif)); nnotifs--; }
    notifs[nnotifs++] = n;
    if (!stt.dnd) {
        int ms = expire_ms > 0 ? expire_ms : (expire_ms == 0 ? 15000 : cfg.toast_ms);
        if (urgency >= 2 && ms < 10000) ms = 10000;
        toast_show(&n, ms);
    }
    mark_dirty();
    return n.id;
}

void panel_close_notification(uint32_t id)
{
    for (int i = 0; i < nnotifs; i++)
        if (notifs[i].id == id) { memmove(&notifs[i], &notifs[i + 1], (size_t)(nnotifs - i - 1) * sizeof(Notif)); nnotifs--; break; }
    if (toast.id == id) toast_hide();
    mark_dirty();
}

static void notif_dismiss(uint32_t id)
{
    panel_close_notification(id);
    nbus_notification_closed(id, 2);
}

static void notif_clear_all(void)
{
    for (int i = 0; i < nnotifs; i++) nbus_notification_closed(notifs[i].id, 2);
    nnotifs = 0;
    toast_hide();
    mark_dirty();
}

void panel_tray_changed(void) { mark_dirty(); }

/* ======================================================================
 *  Actions
 * ====================================================================== */

static void act_switch_desktop(unsigned long n)
{
    if (n >= ndesktops) return;
    send_root_msg(root, ATOM(_NET_CURRENT_DESKTOP), (long)n, CurrentTime, 0, 0, 0);
}
static void act_move_to_desktop(Window w, unsigned long n) { send_root_msg(w, ATOM(_NET_WM_DESKTOP), (long)n, 2, 0, 0, 0); }
static void act_activate(Window w) { send_root_msg(w, ATOM(_NET_ACTIVE_WINDOW), 2, CurrentTime, 0, 0, 0); }
static void act_close(Window w) { send_root_msg(w, ATOM(_NET_CLOSE_WINDOW), CurrentTime, 2, 0, 0, 0); }
static void act_minimize(Window w) { XIconifyWindow(dpy, w, scr); }
static void act_maximize_toggle(Window w)
{
    send_root_msg(w, ATOM(_NET_WM_STATE), 2, (long)ATOM(_NET_WM_STATE_MAXIMIZED_VERT),
                  (long)ATOM(_NET_WM_STATE_MAXIMIZED_HORZ), 2, 0);
}

static void act_start(void)
{
    if (!cmd_exists(cfg.start_cmd)) {
        LOGW("start command not found: %s", cfg.start_cmd);
        toast_message(T("Nema Start was not found", "لم يتم العثور على Nema Start"), cfg.start_cmd);
        return;
    }
    spawn_shell(cfg.start_cmd);
}

static void sanitize_exec(const char *in, char *out, size_t n)
{
    size_t o = 0;
    for (const char *p = in; *p && o + 1 < n; p++) {
        if (*p == '%' && p[1]) { p++; continue; }       /* desktop-entry field codes */
        out[o++] = *p;
    }
    out[o] = 0;
    str_trim(out);
}

static void act_launch_pinned(int idx, bool force_new)
{
    if (idx < 0 || idx >= cfg.npinned) return;
    const Pinned *p = &cfg.pinned[idx];
    if (!force_new)
        for (int i = 0; i < nclients; i++)
            if (!clients[i].skip && pinned_matches(p, &clients[i])) { act_activate(clients[i].w); return; }
    char cmd[256];
    sanitize_exec(p->exec, cmd, sizeof cmd);
    if (!cmd_exists(cmd)) {
        LOGW("pinned command not found: %s", cmd);
        toast_message(T("Application not found", "التطبيق غير موجود"), cmd);
        return;
    }
    spawn_shell(cmd);
}

static void save_pins(void)
{
    static char lines[MAX_PINNED][640];
    const char *v[MAX_PINNED];
    for (int i = 0; i < cfg.npinned; i++) {
        Pinned *p = &cfg.pinned[i];
        for (char *c = p->name; *c; c++) if (*c == '|') *c = '/';
        for (char *c = p->exec; *c; c++) if (*c == '|') *c = '/';
        snprintf(lines[i], sizeof lines[i], "%s | %s | %s | %s", p->name, p->exec, p->icon, p->wmclass);
        v[i] = lines[i];
    }
    if (!config_update("pin", v, cfg.npinned)) toast_message(T("Could not save settings", "تعذر حفظ الإعدادات"), config_file());
}

static bool exe_for_pid(unsigned long pid, char *out, size_t n)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%lu/cmdline", pid);
    char buf[512];
    FILE *f = fopen(path, "r");
    if (!f) return false;
    size_t r = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[r] = 0;
    if (!buf[0]) return false;
    const char *base = strrchr(buf, '/');
    base = base ? base + 1 : buf;
    static const char *interp[] = { "python", "perl", "ruby", "node", "java", "sh", "bash", "electron" };
    for (int i = 0; i < COUNT(interp); i++)
        if (!strncmp(base, interp[i], strlen(interp[i]))) {
            snprintf(path, sizeof path, "/proc/%lu/exe", pid);
            ssize_t l = readlink(path, out, n - 1);
            if (l <= 0) return false;
            out[l] = 0;
            return true;
        }
    str_copy(out, n, buf);
    return true;
}

static void act_pin_client(int ci)
{
    if (ci < 0 || ci >= nclients || cfg.npinned >= MAX_PINNED) return;
    Client *c = &clients[ci];
    for (int i = 0; i < cfg.npinned; i++) if (pinned_matches(&cfg.pinned[i], c)) return;
    Pinned *p = &cfg.pinned[cfg.npinned];
    memset(p, 0, sizeof *p);
    char ex[256];
    if (!c->pid || !exe_for_pid(c->pid, ex, sizeof ex)) {
        toast_message(T("Cannot pin this window", "تعذر تثبيت هذه النافذة"), c->cls);
        return;
    }
    str_copy(p->name, sizeof p->name, c->cls[0] ? c->cls : ex);
    str_copy(p->exec, sizeof p->exec, ex);
    lower_name(c->cls, p->icon, sizeof p->icon);
    str_copy(p->wmclass, sizeof p->wmclass, c->cls);
    cfg.npinned++;
    save_pins();
    mark_dirty();
}

static void act_unpin(int idx)
{
    if (idx < 0 || idx >= cfg.npinned) return;
    memmove(&cfg.pinned[idx], &cfg.pinned[idx + 1], (size_t)(cfg.npinned - idx - 1) * sizeof(Pinned));
    cfg.npinned--;
    save_pins();
    mark_dirty();
}

static void tray_toggle_hide(const char *name)
{
    if (!name || !*name) return;
    char out[256] = "";
    bool found = false;
    const char *p = cfg.tray_hide;
    while (*p) {
        while (*p == ' ' || *p == ',') p++;
        const char *e = p;
        while (*e && *e != ',') e++;
        char tok[64];
        size_t l = (size_t)(e - p);
        if (l >= sizeof tok) l = sizeof tok - 1;
        memcpy(tok, p, l);
        tok[l] = 0;
        str_trim(tok);
        if (tok[0]) {
            if (!strcasecmp(tok, name)) found = true;
            else { if (out[0]) strncat(out, ",", sizeof out - strlen(out) - 1); strncat(out, tok, sizeof out - strlen(out) - 1); }
        }
        p = e;
    }
    if (!found) { if (out[0]) strncat(out, ",", sizeof out - strlen(out) - 1); strncat(out, name, sizeof out - strlen(out) - 1); }
    str_copy(cfg.tray_hide, sizeof cfg.tray_hide, out);
    const char *v[1] = { out };
    config_update("tray_hide", v, out[0] ? 1 : 0);
    for (int i = 0; i < ntray; i++) tray[i].cfg_hidden = in_csv(cfg.tray_hide, tray[i].cls);
    mark_dirty();
}

static void set_position(int pos)
{
    cfg.position = pos;
    const char *v[1] = { pos ? "bottom" : "top" };
    config_update("position", v, 1);
    apply_config();
}

static void set_autohide(bool on)
{
    cfg.autohide = on;
    const char *v[1] = { on ? "true" : "false" };
    config_update("autohide", v, 1);
    apply_config();
}

static void set_dnd(bool on)
{
    stt.dnd = on;
    if (on) toast_hide();
    save_state();
    mark_dirty();
}

/* ---- power: lock, suspend, log out, restart, shut down ---- */

static int pwr_ax, pwr_ay;           /* where the power menu was opened (the confirmation reuses it) */

static const char *power_label(PowerAction a)
{
    switch (a) {
    case PWR_LOCK:     return T("Lock screen", "قفل الشاشة");
    case PWR_SUSPEND:  return T("Suspend", "سكون");
    case PWR_LOGOUT:   return T("Log out", "تسجيل الخروج");
    case PWR_RESTART:  return T("Restart", "إعادة التشغيل");
    case PWR_SHUTDOWN: return T("Shut down", "إيقاف التشغيل");
    default:           return "?";
    }
}

static void power_done_cb(PowerAction a, bool ok, const char *msg)
{
    if (ok) return;
    char title[128];
    snprintf(title, sizeof title, "%s: %s", T("Could not complete", "تعذر تنفيذ"), power_label(a));
    toast_message(title, msg && msg[0] ? msg : T("The command failed", "فشل الأمر"));
}

static void power_suspend_later(void *ud)
{
    (void)ud;
    char err[200];
    if (!power_do(&cfg, PWR_SUSPEND, power_done_cb, err, sizeof err)) toast_message(T("Suspend", "سكون"), err);
}

static void power_run(PowerAction a)
{
    char err[200], tmp[256];
    if (a == PWR_SUSPEND && cfg.lock_on_suspend && power_command(&cfg, PWR_LOCK, tmp, sizeof tmp)) {
        /* lock first, then suspend, so the screen is locked when the computer wakes up */
        if (power_do(&cfg, PWR_LOCK, NULL, err, sizeof err)) { timer_add(700, power_suspend_later, NULL); return; }
    }
    if (!power_do(&cfg, a, power_done_cb, err, sizeof err))
        toast_message(power_label(a), err);
}

static bool power_needs_confirm(PowerAction a)
{
    return cfg.confirm_power && (a == PWR_LOGOUT || a == PWR_RESTART || a == PWR_SHUTDOWN);
}

static void menu_for_power_confirm(PowerAction a)
{
    char q[160], yes[128];
    switch (a) {
    case PWR_LOGOUT:   snprintf(q, sizeof q, "%s", T("Log out of this session?", "تسجيل الخروج من الجلسة؟")); break;
    case PWR_RESTART:  snprintf(q, sizeof q, "%s", T("Restart the computer?", "إعادة تشغيل الجهاز؟")); break;
    default:           snprintf(q, sizeof q, "%s", T("Shut down the computer?", "إيقاف تشغيل الجهاز؟")); break;
    }
    snprintf(yes, sizeof yes, "%s", power_label(a));
    menu_reset();
    menu_add(q, M_NONE, 0, false, true);
    menu_sep();
    menu_add(yes, M_POWER_YES, (int)a, false, false);
    menu_add(T("Cancel", "إلغاء"), M_NONE, 0, false, false);
    menu_show(pwr_ax, pwr_ay);
}

static void menu_for_power(int px, int py)
{
    pwr_ax = px;
    pwr_ay = py;
    menu_reset();
    menu_add(power_label(PWR_LOCK), M_POWER, PWR_LOCK, false, false);
    menu_add(power_label(PWR_SUSPEND), M_POWER, PWR_SUSPEND, false, false);
    menu_sep();
    menu_add(power_label(PWR_LOGOUT), M_POWER, PWR_LOGOUT, false, false);
    menu_add(power_label(PWR_RESTART), M_POWER, PWR_RESTART, false, false);
    menu_add(power_label(PWR_SHUTDOWN), M_POWER, PWR_SHUTDOWN, false, false);
    menu_show(px, py);
}

/* The menu of an application indicator (dbusmenu): `parent` 0 is the top, a submenu replaces the list with a Back entry. */
static int sni_mx, sni_my;

static void sni_menu_show(int parent, int x, int y)
{
    DmNode nodes[64];
    int n = sni_menu_children(parent, nodes, 64);
    if (n <= 0) return;
    sni_mx = x; sni_my = y;
    menu_reset();
    if (parent != 0) {
        int up = 0;
        sni_menu_parent(parent, &up);
        menu_add(T("< Back", "< رجوع"), M_SNI_SUB, up, false, false);
        menu_sep();
    }
    for (int i = 0; i < n; i++) {
        if (nodes[i].sep) { menu_sep(); continue; }
        if (nodes[i].has_sub) {
            char lab[96];
            snprintf(lab, sizeof lab, "%.90s  >", nodes[i].label);
            menu_add(lab, M_SNI_SUB, nodes[i].id, false, !nodes[i].enabled);
        } else {
            menu_add(nodes[i].label, M_SNI_ITEM, nodes[i].id, nodes[i].checked, !nodes[i].enabled);
        }
    }
    menu_show(x, y);
}

void panel_sni_menu(int x, int y) { sni_menu_show(0, x, y); }

static void menu_activate(int id, int arg, Window tw, int ti)
{
    (void)ti;
    switch (id) {
    case M_ACTIVATE: act_activate(tw); break;
    case M_GROUP_ACT: act_activate((Window)(uint32_t)arg); break;
    case M_MINIMIZE: act_minimize(tw); break;
    case M_MAXIMIZE: act_maximize_toggle(tw); break;
    case M_CLOSE: act_close(tw); break;
    case M_MOVE_WS: act_move_to_desktop(tw, (unsigned long)arg); break;
    case M_PIN: { int ci = client_index(tw); if (ci >= 0) act_pin_client(ci); break; }
    case M_UNPIN: act_unpin(arg); break;
    case M_LAUNCH: act_launch_pinned(arg, true); break;
    case M_POS_TOP: set_position(0); break;
    case M_POS_BOTTOM: set_position(1); break;
    case M_AUTOHIDE: set_autohide(!cfg.autohide); break;
    case M_DND: set_dnd(!stt.dnd); break;
    case M_RELOAD: config_reload("menu"); break;
    case M_TRAY_HIDE: if (arg >= 0 && arg < ntray) tray_toggle_hide(tray[arg].cls); break;
    case M_TRAY_SNI_HIDE: {
        const SniItem *it = sni_at(arg);
        if (it) tray_toggle_hide(it->id[0] ? it->id : it->title);
        break;
    }
    case M_TRAY_EXPAND: stt.tray_expanded = !stt.tray_expanded; save_state(); mark_dirty(); break;
    case M_SNI_ITEM: sni_menu_event(arg); break;
    case M_SNI_SUB: sni_menu_show(arg, sni_mx, sni_my); break;
    case M_KBD_SET: kbd_set(arg); break;
    case M_KBD_SETTINGS: kbd_ui_open(1); break;
    case M_KBD_ADDLANG: kbd_ui_open(0); break;
    case M_POWER:
        if (arg >= 0 && arg < PWR__COUNT) {
            if (power_needs_confirm((PowerAction)arg)) menu_for_power_confirm((PowerAction)arg);
            else power_run((PowerAction)arg);
        }
        break;
    case M_POWER_YES:
        if (arg >= 0 && arg < PWR__COUNT) power_run((PowerAction)arg);
        break;
    case M_LOGOUT:
        if (cmd_exists(cfg.session_cmd)) spawn_shell(cfg.session_cmd);
        else toast_message(T("Nema Session was not found", "لم يتم العثور على Nema Session"), cfg.session_cmd);
        break;
    default: break;
    }
}

/* ---- menu builders ---- */

static void menu_for_client(int ci, int rx, int ry)
{
    Client *c = &clients[ci];
    menu_reset();
    pop.target = c->w;
    pop.target_idx = ci;
    menu_add(c->hidden ? T("Restore", "استعادة") : T("Activate", "تنشيط"), M_ACTIVATE, 0, false, false);
    menu_add(T("Minimize", "تصغير"), M_MINIMIZE, 0, false, c->hidden);
    menu_add(c->maximized ? T("Unmaximize", "إلغاء التكبير") : T("Maximize", "تكبير"), M_MAXIMIZE, 0, false, false);
    if (ndesktops > 1) {
        menu_sep();
        for (unsigned long i = 0; i < ndesktops && i < 9; i++) {
            char l[96];
            snprintf(l, sizeof l, "%s %s", T("Move to workspace", "نقل إلى مساحة العمل"), dnames[i]);
            menu_add(l, M_MOVE_WS, (int)i, c->desktop == i, false);
        }
    }
    menu_sep();
    int pin = -1;
    for (int i = 0; i < cfg.npinned; i++) if (pinned_matches(&cfg.pinned[i], c)) pin = i;
    if (pin >= 0) menu_add(T("Unpin from panel", "إلغاء التثبيت"), M_UNPIN, pin, false, false);
    else menu_add(T("Pin to panel", "تثبيت في الشريط"), M_PIN, 0, false, false);
    menu_sep();
    menu_add(T("Close", "إغلاق"), M_CLOSE, 0, false, false);
    menu_show(rx, ry);
}

/* false when the application has only one visible window */
static bool menu_for_group(int ci, int rx, int ry)
{
    int n = 0;
    for (int i = 0; i < nclients; i++)
        if (client_visible(&clients[i]) && (i == ci || same_app(&clients[i], &clients[ci]))) n++;
    if (n < 2) return false;
    menu_reset();
    for (int i = 0; i < nclients; i++)
        if (client_visible(&clients[i]) && same_app(&clients[i], &clients[ci]))
            menu_add(clients[i].title[0] ? clients[i].title : clients[i].cls, M_GROUP_ACT,
                     (int)(uint32_t)clients[i].w, clients[i].w == active_win, false);
    menu_show(rx, ry);
    return true;
}

static void menu_for_launcher(int idx, int rx, int ry)
{
    menu_reset();
    menu_add(T("Open", "فتح"), M_LAUNCH, idx, false, false);
    menu_add(T("Unpin from panel", "إلغاء التثبيت"), M_UNPIN, idx, false, false);
    menu_show(rx, ry);
}

static void menu_for_kbd(int rx, int ry)
{
    menu_reset();
    KbdSet k;
    kbd_current(&k);
    for (int i = 0; i < kbd_ngroups; i++) {
        char lb[200];
        if (kbd_known && i < k.n) kbd_label(k.lay[i], k.var[i], lb, sizeof lb);
        else snprintf(lb, sizeof lb, "%s", kbd_name[i][0] ? kbd_name[i] : kbd_code[i]);
        menu_add(lb, M_KBD_SET, i, i == kbd_group, false);
    }
    if (!kbd_ngroups) menu_add(T("No keyboard layout found", "لا توجد لغة لوحة مفاتيح"), M_NONE, 0, false, true);
    menu_sep();
    menu_add(T("Add or remove languages…", "إضافة أو حذف لغات…"), M_KBD_ADDLANG, 0, false, false);
    menu_add(T("Keyboard settings…", "إعدادات لوحة المفاتيح…"), M_KBD_SETTINGS, 0, false, false);
    menu_show(rx, ry);
}

static void menu_for_panel(int rx, int ry)
{
    menu_reset();
    menu_add(T("Panel at top", "الشريط في الأعلى"), M_POS_TOP, 0, cfg.position == 0, false);
    menu_add(T("Panel at bottom", "الشريط في الأسفل"), M_POS_BOTTOM, 0, cfg.position == 1, false);
    menu_add(T("Auto-hide", "إخفاء تلقائي"), M_AUTOHIDE, 0, cfg.autohide, false);
    menu_sep();
    menu_add(T("Do not disturb", "عدم الإزعاج"), M_DND, 0, stt.dnd, false);
    menu_add(T("Reload settings", "إعادة تحميل الإعدادات"), M_RELOAD, 0, false, false);
    if (cmd_exists(cfg.session_cmd)) {
        menu_sep();
        menu_add(T("Log out…", "تسجيل الخروج…"), M_LOGOUT, 0, false, false);
    }
    menu_show(rx, ry);
}

static void menu_for_tray(int rx, int ry)
{
    menu_reset();
    menu_add(T("Show all icons", "إظهار كل الأيقونات"), M_TRAY_EXPAND, 0, stt.tray_expanded, false);
    if (ntray + sni_count() > 0) menu_sep();
    for (int i = 0; i < ntray; i++) {
        char l[96];
        snprintf(l, sizeof l, "%s %s", T("Hide", "إخفاء"), tray[i].cls[0] ? tray[i].cls : "?");
        menu_add(l, M_TRAY_HIDE, i, tray[i].cfg_hidden, false);
    }
    for (int i = 0; i < sni_count(); i++) {
        const SniItem *it = sni_at(i);
        char l[96];
        snprintf(l, sizeof l, "%s %s", T("Hide", "إخفاء"), it->title[0] ? it->title : it->id);
        menu_add(l, M_TRAY_SNI_HIDE, i, sni_hidden(it), false);
    }
    menu_show(rx, ry);
}

/* ======================================================================
 *  Input handling
 * ====================================================================== */

static void panel_press(Panel *p, XButtonEvent *e)
{
    int ri = region_at(p, e->x, e->y);
    PRegion *r = ri >= 0 ? &p->reg[ri] : NULL;
    RKind kind = r ? r->kind : R_NONE;
    int b = (int)e->button;

    if (popup_is_open()) {
        RKind owner = pop.owner;
        popup_close();
        if (b == 1 && kind != R_NONE && owner == kind) return;       /* second click closes */
    }
    if (p->hidden) return;

    switch (kind) {
    case R_START:
        if (b == 1) act_start();
        break;
    case R_WS:
        if (b == 1) act_switch_desktop((unsigned long)r->arg);
        break;
    case R_TASK: {
        int ci = r->arg;
        if (ci < 0 || ci >= nclients) break;
        Client *c = &clients[ci];
        if ((b == 1 || b == 2) && cfg.group_windows && menu_for_group(ci, e->x_root, e->y_root)) break;
        if (b == 1) {
            if (c->hidden) act_activate(c->w);
            else if (c->w == active_win) act_minimize(c->w);
            else act_activate(c->w);
        } else if (b == 2) act_close(c->w);
        else if (b == 3) menu_for_client(ci, e->x_root, e->y_root);
        break;
    }
    case R_LAUNCH:
        if (b == 1) act_launch_pinned(r->arg, false);
        else if (b == 2) act_launch_pinned(r->arg, true);
        else if (b == 3) menu_for_launcher(r->arg, e->x_root, e->y_root);
        break;
    case R_TRAYTOG:
        if (b == 1) { stt.tray_expanded = !stt.tray_expanded; save_state(); mark_dirty(); }
        else if (b == 3) menu_for_tray(e->x_root, e->y_root);
        break;
    case R_SNI:
        if (b >= 1 && b <= 3) sni_click(r->arg, b, e->x_root, e->y_root);
        break;
    case R_KBD:
        if (b == 1) { if (kbd_ngroups > 1) kbd_next(); else kbd_ui_open(0); }
        else if (b == 3) menu_for_kbd(e->x_root, e->y_root);
        else if (b == 4) kbd_prev();
        else if (b == 5) kbd_next();
        break;
    case R_VOL:
        if (b == 1) volume_open(p, r);
        else if (b == 3) vol_toggle_mute();
        else if (b == 4) vol_adjust(cfg.volume_step);
        else if (b == 5) vol_adjust(-cfg.volume_step);
        break;
    case R_NET: {
        char m[96];
        if (g_net.type == NET_NONE) snprintf(m, sizeof m, "%s", T("Not connected", "غير متصل"));
        else if (g_net.type == NET_WIFI) snprintf(m, sizeof m, "Wi-Fi %d%%", g_net.signal);
        else snprintf(m, sizeof m, "%s", T("Wired connection", "اتصال سلكي"));
        if (b == 1) toast_message(T("Network", "الشبكة"), m);
        break;
    }
    case R_BAT: {
        char m[96];
        snprintf(m, sizeof m, "%d%% %s", g_bat.pct, g_bat.charging ? T("charging", "قيد الشحن") : T("on battery", "على البطارية"));
        if (b == 1) toast_message(T("Battery", "البطارية"), m);
        break;
    }
    case R_NOTIF:
        if (b == 1) notifs_open(p, r);
        else if (b == 3) set_dnd(!stt.dnd);
        break;
    case R_CLOCK:
        if (b == 1) calendar_open(p, r);
        break;
    case R_POWER:
        if (b == 1 || b == 3) menu_for_power(p->wx + r->x, cfg.position == 1 ? p->wy : p->wy + p->h);
        break;
    default:
        if (b == 3) menu_for_panel(e->x_root, e->y_root);
        break;
    }
    if ((b == 4 || b == 5) && (kind == R_WS || kind == R_NONE || kind == R_TASK) && ndesktops > 1) {
        unsigned long n = b == 4 ? (cur_desktop + ndesktops - 1) % ndesktops : (cur_desktop + 1) % ndesktops;
        act_switch_desktop(n);
    }
}

static void popup_press(XButtonEvent *e)
{
    popup_touch();
    int x = e->x, y = e->y;
    if (e->window != pop.win || x < 0 || y < 0 || x >= pop.w || y >= pop.h) { popup_close(); return; }
    switch (pop.kind) {
    case PK_MENU: {
        int i = menu_item_at(y);
        if (i >= 0 && !pop.items[i].disabled && (e->button == 1 || e->button == 3)) {
            MenuItem m = pop.items[i];
            Window tw = pop.target;
            int ti = pop.target_idx;
            popup_close();
            menu_activate(m.id, m.arg, tw, ti);
        }
        break;
    }
    case PK_CALENDAR: {
        int cell, pad, head, dhead;
        calendar_geom(&cell, &pad, &head, &dhead);
        if (y < pad + head) {
            if (x < pad + cell) { if (--pop.cal_m < 0) { pop.cal_m = 11; pop.cal_y--; } }
            else if (x > pop.w - pad - cell) { if (++pop.cal_m > 11) { pop.cal_m = 0; pop.cal_y++; } }
            else cal_today();
            mark_dirty();
        }
        break;
    }
    case PK_VOLUME: {
        VolLayout L = vol_layout();
        bool src;
        int idx;
        if (vol_row_at(&L, y, &src, &idx)) {
            if (e->button == 1) { audio_set_default(src, idx); mark_dirty(); }
        } else if (y < PX(46)) {
            if (x < PX(50)) vol_toggle_mute();
        } else if (y < PX(80)) {
            if (e->button == 1) { pop.dragging = true; pop.drag_mic = false; volume_drag(x); }
        } else if (L.mic_y && y >= L.mic_y && y < L.mic_y + PX(46)) {
            if (x < PX(50)) mic_toggle_mute();
        } else if (L.mic_y && y >= L.mic_y + PX(46) && y < L.mic_y + PX(80)) {
            if (e->button == 1) { pop.dragging = true; pop.drag_mic = true; volume_drag(x); }
        }
        break;
    }
    case PK_KBD: kui_press(x, y, (int)e->button); break;
    case PK_NOTIFS: {
        int bw = PX(86), bh = PX(26), by = (nc_head() - bh) / 2;
        int cx = pop.w - PX(10) - bw, dx = cx - PX(8) - bw;
        if (y < nc_head()) {
            if (y >= by && y < by + bh) {
                if (x >= cx && x < cx + bw) notif_clear_all();
                else if (x >= dx && x < dx + bw) set_dnd(!stt.dnd);
            }
        } else if (nnotifs) {
            int row = (y - nc_head()) / nc_row();
            if (row >= 0 && row < nc_visible() && x > pop.w - PX(44)) notif_dismiss(notifs[nnotifs - 1 - row].id);
        }
        mark_dirty();
        break;
    }
    default: break;
    }
}

static void popup_key(KeySym ks)
{
    popup_touch();
    if (ks == XK_Escape) { popup_close(); return; }
    if (pop.kind != PK_MENU) return;
    int n = pop.nitems;
    if (ks == XK_Down || ks == XK_Up) {
        int d = ks == XK_Down ? 1 : -1, i = pop.hover;
        for (int k = 0; k < n; k++) {
            i = (i + d + n) % n;
            if (!pop.items[i].sep && !pop.items[i].disabled) { pop.hover = i; break; }
        }
        mark_dirty();
    } else if ((ks == XK_Return || ks == XK_KP_Enter) && pop.hover >= 0) {
        MenuItem m = pop.items[pop.hover];
        Window tw = pop.target;
        int ti = pop.target_idx;
        popup_close();
        menu_activate(m.id, m.arg, tw, ti);
    }
}

static void autohide_arm_all(void)
{
    for (int i = 0; i < npanels; i++) {
        Panel *p = &panels[i];
        if (cfg.autohide && !p->hidden && !p->hide_tid) p->hide_tid = timer_add(900, autohide_check, p);
    }
}

static void autohide_check(void *ud)
{
    Panel *p = ud;
    p->hide_tid = 0;
    Window rw, cw;
    int rx, ry, wx, wy;
    unsigned m;
    if (XQueryPointer(dpy, root, &rw, &cw, &rx, &ry, &wx, &wy, &m) &&
        rx >= p->wx && rx < p->wx + p->w && ry >= p->wy && ry < p->wy + p->h) {
        p->hide_tid = timer_add(900, autohide_check, p);
        return;
    }
    if (!popup_is_open()) panel_set_hidden(p, true);
}

static bool is_own_window(Window w)
{
    for (int i = 0; i < npanels; i++) if (panels[i].win == w) return true;
    return w == tray_owner || (pop.win && w == pop.win) || (toast.win && w == toast.win);
}

/* kbd_shortcut = super+space | ctrl+alt+k | none : a chord that switches to the next layout */
static bool kbd_shortcut_parse(const char *spec, unsigned *mods, KeySym *ks)
{
    char b[64];
    str_copy(b, sizeof b, spec);
    *mods = 0;
    *ks = NoSymbol;
    char *sp = NULL;
    for (char *t = strtok_r(b, "+", &sp); t; t = strtok_r(NULL, "+", &sp)) {
        str_trim(t);
        if (!strcasecmp(t, "super") || !strcasecmp(t, "win") || !strcasecmp(t, "mod4")) *mods |= Mod4Mask;
        else if (!strcasecmp(t, "ctrl") || !strcasecmp(t, "control")) *mods |= ControlMask;
        else if (!strcasecmp(t, "alt") || !strcasecmp(t, "mod1")) *mods |= Mod1Mask;
        else if (!strcasecmp(t, "shift")) *mods |= ShiftMask;
        else { *ks = XStringToKeysym(t); if (*ks == NoSymbol) { char lo[32]; str_copy(lo, sizeof lo, t); for (char *c = lo; *c; c++) *c = (char)tolower((unsigned char)*c); *ks = XStringToKeysym(lo); } }
    }
    return *ks != NoSymbol && *mods != 0;
}

static void grab_keys(void)
{
    XUngrabKey(dpy, AnyKey, AnyModifier, root);
    g_keygrab_failed = false;
    unsigned locks[4] = { 0, LockMask, Mod2Mask, LockMask | Mod2Mask };
    for (int l = 0; l < 4 && cfg.shortcuts; l++) {
        for (int i = 0; i < 9; i++) {
            KeyCode kc = XKeysymToKeycode(dpy, (KeySym)(XK_1 + i));
            if (!kc) continue;
            XGrabKey(dpy, kc, Mod4Mask | locks[l], root, False, GrabModeAsync, GrabModeAsync);
            XGrabKey(dpy, kc, Mod4Mask | ShiftMask | locks[l], root, False, GrabModeAsync, GrabModeAsync);
        }
        KeyCode lf = XKeysymToKeycode(dpy, XK_Left), rt = XKeysymToKeycode(dpy, XK_Right);
        if (lf) XGrabKey(dpy, lf, ControlMask | Mod1Mask | locks[l], root, False, GrabModeAsync, GrabModeAsync);
        if (rt) XGrabKey(dpy, rt, ControlMask | Mod1Mask | locks[l], root, False, GrabModeAsync, GrabModeAsync);
    }
    unsigned km;
    KeySym kks;
    if (cfg.kbd_shortcut[0] && strcasecmp(cfg.kbd_shortcut, "none")) {
        if (kbd_shortcut_parse(cfg.kbd_shortcut, &km, &kks)) {
            KeyCode kc = XKeysymToKeycode(dpy, kks);
            for (int l = 0; l < 4 && kc; l++) XGrabKey(dpy, kc, km | locks[l], root, False, GrabModeAsync, GrabModeAsync);
        } else LOGW("kbd_shortcut: cannot understand \"%s\" (example: super+space)", cfg.kbd_shortcut);
    }
    XSync(dpy, False);
    if (g_keygrab_failed) LOGW("some shortcuts are already grabbed by another program");
}

static void global_key(XKeyEvent *e)
{
    unsigned mods = e->state & (ShiftMask | ControlMask | Mod1Mask | Mod4Mask);
    KeySym ks = XLookupKeysym(e, 0);
    unsigned km;
    KeySym kks;
    if (cfg.kbd_shortcut[0] && strcasecmp(cfg.kbd_shortcut, "none") && kbd_shortcut_parse(cfg.kbd_shortcut, &km, &kks) &&
        mods == km && ks == kks) { kbd_next(); return; }
    if (mods == Mod4Mask && ks >= XK_1 && ks <= XK_9) act_switch_desktop((unsigned long)(ks - XK_1));
    else if (mods == (Mod4Mask | ShiftMask) && ks >= XK_1 && ks <= XK_9 && active_win && !is_own_window(active_win)) {
        act_move_to_desktop(active_win, (unsigned long)(ks - XK_1));
    } else if (mods == (ControlMask | Mod1Mask) && ks == XK_Left && ndesktops > 1)
        act_switch_desktop((cur_desktop + ndesktops - 1) % ndesktops);
    else if (mods == (ControlMask | Mod1Mask) && ks == XK_Right && ndesktops > 1)
        act_switch_desktop((cur_desktop + 1) % ndesktops);
}

static void monitors_changed(void *ud) { (void)ud; panels_sync(); }

static void on_client_property(Window w, Atom a)
{
    int i = client_index(w);
    if (i < 0) return;
    Client *c = &clients[i];
    if (a == ATOM(_NET_WM_NAME) || a == XA_WM_NAME) client_load_title(c);
    else if (a == ATOM(_NET_WM_ICON)) client_load_icon(c);
    else if (a == ATOM(_NET_WM_STATE) || a == XA_WM_HINTS) { bool sk = window_type_skipped(w); client_load_state(c); if (sk) c->skip = true; }
    else if (a == ATOM(_NET_WM_DESKTOP)) client_load_desktop(c);
    else if (a == XA_WM_CLASS) client_load_class(c);
    else return;
    mark_dirty();
}

static void handle_event(XEvent *ev)
{
    switch (ev->type) {
    case Expose:
        if (ev->xexpose.count == 0) mark_dirty();
        break;
    case ButtonPress: {
        Window w = ev->xbutton.window;
        if (tray_find(w) >= 0) { tray_forward_button(&ev->xbutton, ButtonPress); break; }
        if (toast.win && w == toast.win) { toast_hide(); break; }
        Panel *p = panel_by_window(w);
        if (popup_is_open() && !p) { popup_press(&ev->xbutton); break; }
        if (p) panel_press(p, &ev->xbutton);
        break;
    }
    case ButtonRelease:
        if (tray_find(ev->xbutton.window) >= 0) {
            tray_forward_button(&ev->xbutton, ButtonRelease);
            break;
        }
        if (pop.kind == PK_VOLUME && pop.dragging) {
            pop.dragging = false;
            if (ev->xbutton.window == pop.win) {
                int pct = slider_pct(ev->xbutton.x);
                if (pop.drag_mic) mic_set(pct); else vol_set(pct);
            }
        }
        break;
    case MotionNotify: {
        Window w = ev->xmotion.window;
        if (popup_is_open() && w == pop.win) {
            if (pop.kind == PK_KBD) kui_motion(ev->xmotion.x, ev->xmotion.y);
            else if (pop.kind == PK_MENU) {
                int i = menu_item_at(ev->xmotion.y);
                if (i != pop.hover) { pop.hover = i; mark_dirty(); }
            } else if (pop.kind == PK_VOLUME && pop.dragging) volume_drag(ev->xmotion.x);
            else if (pop.kind == PK_VOLUME) {
                VolLayout L = vol_layout();
                bool src;
                int idx, hv = -1;
                if (vol_row_at(&L, ev->xmotion.y, &src, &idx)) hv = (src ? 2000 : 1000) + idx;
                if (hv != pop.hover) { pop.hover = hv; mark_dirty(); }
            }
            break;
        }
        Panel *p = panel_by_window(w);
        if (p) {
            int ri = region_at(p, ev->xmotion.x, ev->xmotion.y);
            if (ri != p->hover) { p->hover = ri; mark_dirty(); }
        }
        break;
    }
    case EnterNotify: {
        Panel *p = panel_by_window(ev->xcrossing.window);
        if (p && cfg.autohide) { timer_cancel(p->hide_tid); p->hide_tid = 0; panel_set_hidden(p, false); }
        break;
    }
    case LeaveNotify: {
        Panel *p = panel_by_window(ev->xcrossing.window);
        if (p) {
            if (p->hover != -1) { p->hover = -1; mark_dirty(); }
            if (cfg.autohide && ev->xcrossing.detail != NotifyInferior && !p->hide_tid && !popup_is_open())
                p->hide_tid = timer_add(700, autohide_check, p);
        }
        break;
    }
    case KeyPress:
        if (popup_is_open()) {
            KeySym pks = XLookupKeysym(&ev->xkey, 0);
            if (pop.kind == PK_KBD && kui_key(&ev->xkey, pks)) { popup_touch(); break; }
            popup_key(pks);
        }
        else global_key(&ev->xkey);
        break;
    case PropertyNotify: {
        Window w = ev->xproperty.window;
        Atom a = ev->xproperty.atom;
        if (w == root) {
            if (a == ATOM(_NET_CLIENT_LIST)) clients_update();
            else if (a == ATOM(_NET_ACTIVE_WINDOW)) active_update();
            else if (a == ATOM(_NET_CURRENT_DESKTOP) || a == ATOM(_NET_NUMBER_OF_DESKTOPS) || a == ATOM(_NET_DESKTOP_NAMES))
                desktops_update();
        } else {
            int ti = tray_find(w);
            if (ti >= 0) { if (a == ATOM(_XEMBED_INFO)) { tray_read_info(&tray[ti]); mark_dirty(); } }
            else on_client_property(w, a);
        }
        break;
    }
    case ClientMessage:
        if (ev->xclient.window == tray_owner && ev->xclient.message_type == ATOM(_NET_SYSTEM_TRAY_OPCODE)) {
            if (ev->xclient.data.l[1] == 0) tray_add((Window)ev->xclient.data.l[2]);
        }
        break;
    case DestroyNotify: {
        int ti = tray_find(ev->xdestroywindow.window);
        if (ti >= 0) tray_remove(ti);
        break;
    }
    case ReparentNotify: {
        int ti = tray_find(ev->xreparent.window);
        if (ti >= 0 && npanels && ev->xreparent.parent != panels[0].win) tray_remove(ti);
        break;
    }
    case SelectionClear:
        if (ev->xselectionclear.window == tray_owner) {
            LOGW("lost the system tray selection");
            tray_release_all();
            XDestroyWindow(dpy, tray_owner);
            tray_owner = None;
            mark_dirty();
        }
        break;
    case ConfigureNotify:
        if (ev->xconfigure.window == root) {
            static int tid;
            timer_cancel(tid);
            tid = timer_add(400, monitors_changed, NULL);
        }
        break;
    default:
        if (xkb_event >= 0 && ev->type == xkb_event) {
            XkbEvent *xe = (XkbEvent *)ev;
            if (xe->any.xkb_type == XkbStateNotify) { kbd_group = xe->state.group; mark_dirty(); }
            else { kbd_reload(); kbd_query_async(kbd_refresh_cb); }
        }
        break;
    }
}

static void pre_poll(void)
{
    for (int round = 0; round < 4; round++) {
        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            handle_event(&ev);
        }
        if (!g_dirty) break;
        g_dirty = false;
        for (int i = 0; i < npanels; i++) panel_draw(&panels[i]);
        popup_draw();
        toast_draw();
        XFlush(dpy);
    }
    XFlush(dpy);
}

static void x_fd_cb(int fd, short rev, void *ud) { (void)fd; (void)ud; if (rev & (POLLERR | POLLHUP)) x_io_error(dpy); }

/* ======================================================================
 *  Configuration reload
 * ====================================================================== */

static void apply_config(void)
{
    theme_apply();
    g_scale = detect_scale();
    if (!cfg.autohide) for (int i = 0; i < npanels; i++) { timer_cancel(panels[i].hide_tid); panels[i].hide_tid = 0; panels[i].hidden = false; }
    panels_sync();
    for (int i = 0; i < ntray; i++) tray[i].cfg_hidden = in_csv(cfg.tray_hide, tray[i].cls);
    if (cfg.autohide) autohide_arm_all();
    mark_dirty();
}

static void config_reload(const char *why)
{
    Config nc;
    int w = config_load(&nc);
    if (w < 0) LOGI("reload (%s): no config file, using defaults", why);
    else LOGI("reload (%s): %d warning(s)", why, w);
    cfg = nc;
    apply_config();
    grab_keys();
    kbd_boot();
    if (w > 0) toast_message(T("Settings loaded with warnings", "تم تحميل الإعدادات مع تحذيرات"), T("See ~/.local/state/nema/panel.log", "راجع ~/.local/state/nema/panel.log"));
}

static void reload_timer(void *ud) { (void)ud; config_reload("file changed"); }

static int inotify_fd = -1, reload_tid;

static void inotify_cb(int fd, short rev, void *ud)
{
    (void)rev; (void)ud;
    char buf[4096] __attribute__((aligned(8)));
    ssize_t n = read(fd, buf, sizeof buf);
    bool hit = false;
    for (char *p = buf; n > 0 && p < buf + n;) {
        struct inotify_event *e = (struct inotify_event *)p;
        if (e->len && !strcmp(e->name, "panel.conf")) hit = true;
        p += sizeof *e + e->len;
    }
    if (hit) { timer_cancel(reload_tid); reload_tid = timer_add(250, reload_timer, NULL); }
}

/* ======================================================================
 *  Control socket (nema-panel ctl ...)
 * ====================================================================== */

static const char *ipc_path(void)
{
    static char p[200];
    if (!p[0]) {
        const char *rd = getenv("XDG_RUNTIME_DIR");
        if (rd && *rd) snprintf(p, sizeof p, "%s/nema-panel.sock", rd);
        else {
            /* no runtime directory: stay in the user's own home, never under a guessable name in /tmp */
            const char *home = getenv("HOME");
            snprintf(p, sizeof p, "%s/.cache", home && *home ? home : "");
            mkdir(p, 0700);
            size_t l = strlen(p);
            snprintf(p + l, sizeof p - l, "/nema-panel.sock");
        }
    }
    return p;
}

static void ipc_command(char *line, char *reply, size_t n)
{
    str_trim(line);
    char *arg = strchr(line, ' ');
    if (arg) { *arg++ = 0; str_trim(arg); } else arg = "";
    if (!strcmp(line, "reload")) { config_reload("ipc"); snprintf(reply, n, "ok\n"); }
    else if (!strcmp(line, "toggle-start")) { act_start(); snprintf(reply, n, "ok\n"); }
    else if (!strcmp(line, "dnd")) {
        if (!strcmp(arg, "on")) set_dnd(true);
        else if (!strcmp(arg, "off")) set_dnd(false);
        else set_dnd(!stt.dnd);
        snprintf(reply, n, "ok dnd=%d\n", stt.dnd);
    } else if (!strcmp(line, "notify")) {
        char *body = strchr(arg, '|');
        if (body) { *body++ = 0; str_trim(body); } else body = "";
        str_trim(arg);
        if (!*arg) snprintf(reply, n, "error: usage: notify SUMMARY | BODY\n");
        else { uint32_t id = panel_notify("nema-panel ctl", 0, arg, body, 1, -1); snprintf(reply, n, "ok id=%u\n", id); }
    } else if (!strcmp(line, "clear")) { notif_clear_all(); snprintf(reply, n, "ok\n"); }
    else if (!strcmp(line, "workspace")) {
        int w = atoi(arg);
        if (w >= 1 && (unsigned long)w <= ndesktops) { act_switch_desktop((unsigned long)w - 1); snprintf(reply, n, "ok\n"); }
        else snprintf(reply, n, "error: workspace out of range (1-%lu)\n", ndesktops);
    } else if (!strcmp(line, "status")) {
        snprintf(reply, n, "ok version=%s windows=%d workspaces=%lu current=%lu notifications=%d dnd=%d tray=%d sni=%d dbus_notifications=%d dbus_sni=%d panels=%d scale=%.2f\n",
                 NEMA_VERSION, nclients, ndesktops, cur_desktop + 1, nnotifs, stt.dnd, ntray, sni_count(),
                 nbus_has_notifications(), nbus_has_sni(), npanels, g_scale);
        size_t used = strlen(reply);
        if (used < n)
            snprintf(reply + used - 1, n - used + 1, " kbd=%s kbd_groups=%d kbd_index=%d layouts=%s variants=%s options=%s volume=%d muted=%d\n",
                     kbd_ngroups > 0 ? kbd_code[kbd_group & 3] : "-", kbd_ngroups, kbd_group, kbd_layout, kbd_variant, kbd_opts, vol_get()->pct, vol_get()->muted);
    } else if (!strcmp(line, "kbd-next")) { kbd_next(); snprintf(reply, n, "ok\n"); }
    else if (!strcmp(line, "kbd-prev")) { kbd_prev(); snprintf(reply, n, "ok\n"); }
    else if (!strcmp(line, "kbd-set")) { kbd_set(atoi(arg)); snprintf(reply, n, "ok\n"); }
    else if (!strcmp(line, "kbd-add")) {
        KbdSet one;
        kbd_split(arg, "", &one);
        kbddb_load();
        if (one.n != 1 || !kbddb_name(one.lay[0], one.var[0])) snprintf(reply, n, "error: unknown layout (examples: fr, ara, ara(azerty), jp, in(hin-wx))\n");
        else if (!kbd_known) snprintf(reply, n, "error: the current layouts are not known yet, try again\n");
        else { kbd_add_entry(one.lay[0], one.var[0]); snprintf(reply, n, "ok\n"); }
    }
    else if (!strcmp(line, "kbd-remove")) { kbd_remove(atoi(arg)); snprintf(reply, n, "ok\n"); }
    else if (!strcmp(line, "kbd-search")) {
        kbddb_load();
        int res[8];
        static int all[1024];
        int total = kbddb_search(arg, all, 1024);
        int cnt = total < 8 ? total : 8;
        memcpy(res, all, (size_t)cnt * sizeof *res);
        size_t o = (size_t)snprintf(reply, n, "ok total=%d", total);
        for (int i = 0; i < cnt && o < n; i++) {
            const KbdEntry *e = kbddb_at(res[i]);
            o += (size_t)snprintf(reply + o, n - o, " %s%s%s%s", e->code, e->variant[0] ? "(" : "", e->variant, e->variant[0] ? ")" : "");
        }
        if (o < n) snprintf(reply + o, n - o, "\n");
    }
    else if (!strcmp(line, "kbd-option")) {
        char *val = strchr(arg, ' ');
        if (val) { *val++ = 0; str_trim(val); }
        if (val && !strcmp(arg, "switch")) { kbd_set_option("kbd_switch", val); snprintf(reply, n, "ok\n"); }
        else if (val && !strcmp(arg, "caps")) { kbd_set_option("kbd_caps", val); snprintf(reply, n, "ok\n"); }
        else snprintf(reply, n, "error: usage: kbd-option switch grp:alt_shift_toggle|none  /  kbd-option caps caps:escape|ctrl:nocaps|default\n");
    }
    else if (!strcmp(line, "kbd-repeat")) {
        int d = 0, r = 0;
        if (sscanf(arg, "%d %d", &d, &r) == 2 && d >= 100 && d <= 2000 && r >= 1 && r <= 100) { kbd_set_repeat(d, r); snprintf(reply, n, "ok\n"); }
        else snprintf(reply, n, "error: usage: kbd-repeat DELAY_MS RATE_PER_SEC\n");
    }
    else if (!strcmp(line, "kbd-ui")) { kbd_ui_open(!strcmp(arg, "settings") ? 1 : 0); snprintf(reply, n, "ok\n"); }
    else if (!strcmp(line, "kbd-layouts")) {
        KbdSet k;
        kbd_split(arg, "", &k);
        if (k.n < 1) snprintf(reply, n, "error: usage: kbd-layouts us,ara\n");
        else { kbd_apply_set(&k, true); snprintf(reply, n, "ok\n"); }
    }
    else if (!strcmp(line, "power")) {
        PowerAction a;
        if (!power_parse(arg, &a)) snprintf(reply, n, "error: usage: power lock|suspend|logout|restart|shutdown\n");
        else { power_run(a); snprintf(reply, n, "ok\n"); }
    }
    else if (!strcmp(line, "info")) {
        size_t o = (size_t)snprintf(reply, n, "ok layouts=%s variants=%s options=%s", kbd_layout, kbd_variant, kbd_opts);
        if (npanels > 0 && o < n) {
            static const struct { RKind k; const char *name; } names[] = {
                { R_START, "start" }, { R_KBD, "kbd" }, { R_VOL, "vol" }, { R_POWER, "power" }, { R_CLOCK, "clock" }, { R_NOTIF, "notif" } };
            for (int i = 0; i < panels[0].nreg; i++)
                for (int j = 0; j < COUNT(names); j++)
                    if (panels[0].reg[i].kind == names[j].k && o < n)
                        o += (size_t)snprintf(reply + o, n - o, " %s=%d,%d,%d,%d", names[j].name,
                                              panels[0].wx + panels[0].reg[i].x, panels[0].wy + panels[0].reg[i].y,
                                              panels[0].reg[i].w, panels[0].reg[i].h);
        }
        if (pop.kind == PK_KBD && o < n)
            o += (size_t)snprintf(reply + o, n - o, " popup=kbd,%d,%d,%d,%d tab=%d results=%d", pop.x, pop.y, pop.w, pop.h, kui.tab, kui.nres);
        if (pop.kind == PK_MENU && o < n)
            o += (size_t)snprintf(reply + o, n - o, " menu=%d,%d,%d,%d items=%d", pop.x, pop.y, pop.w, pop.h, pop.nitems);
        else if (o < n) o += (size_t)snprintf(reply + o, n - o, " menu=none");
        if (pop.kind == PK_MENU && o < n) {
            o += (size_t)snprintf(reply + o, n - o, " labels=");
            for (int i = 0; i < pop.nitems && o < n; i++)
                o += (size_t)snprintf(reply + o, n - o, "%s%s%s", i ? "|" : "", pop.items[i].sep ? "-" : pop.items[i].label,
                                      pop.items[i].check ? "*" : "");
        }
        if (o < n) snprintf(reply + o, n - o, "\n");
    }
    else if (!strcmp(line, "sni-click")) {
        int idx = 0, btn = 3;
        if (sscanf(arg, "%d %d", &idx, &btn) >= 1 && sni_at(idx)) { sni_click(idx, btn, 200, 200); snprintf(reply, n, "ok\n"); }
        else snprintf(reply, n, "error: usage: sni-click INDEX [BUTTON]\n");
    }
    else if (!strcmp(line, "menu-pick")) {
        int i = atoi(arg);
        if (pop.kind == PK_MENU && i >= 0 && i < pop.nitems && !pop.items[i].sep && !pop.items[i].disabled) {
            MenuItem m = pop.items[i];
            popup_close();
            menu_activate(m.id, m.arg, None, -1);
            snprintf(reply, n, "ok\n");
        } else snprintf(reply, n, "error: no such menu entry\n");
    }
    else if (!strcmp(line, "quit")) { ev_quit = true; snprintf(reply, n, "ok\n"); }
    else snprintf(reply, n, "error: unknown command (reload, toggle-start, dnd [on|off], sni-click I [B], menu-pick N, notify S | B, clear, workspace N, status, info, power ACTION, kbd-add CODE, kbd-remove N, kbd-search Q, kbd-option switch|caps V, kbd-repeat D R, kbd-ui [settings], kbd-layouts LIST, quit)\n");
}

typedef struct { bool used; int fd; char buf[512]; size_t len; int tid; } IpcClient;
static IpcClient ipcc[4];
static int ipc_fd = -1;

static void ipc_close(IpcClient *c)
{
    ev_del(c->fd);
    close(c->fd);
    timer_cancel(c->tid);
    c->used = false;
}

static void ipc_timeout(void *ud) { IpcClient *c = ud; c->tid = 0; ipc_close(c); }

static void ipc_client_cb(int fd, short rev, void *ud)
{
    (void)rev;
    IpcClient *c = ud;
    ssize_t n = read(fd, c->buf + c->len, sizeof c->buf - 1 - c->len);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n <= 0) { ipc_close(c); return; }
    c->len += (size_t)n;
    char *nl = memchr(c->buf, '\n', c->len);
    if (!nl && c->len < sizeof c->buf - 1) return;
    if (nl) *nl = 0; else c->buf[c->len] = 0;
    char reply[1024];
    ipc_command(c->buf, reply, sizeof reply);
    ssize_t w = write(fd, reply, strlen(reply));
    (void)w;
    ipc_close(c);
}

static void ipc_accept_cb(int fd, short rev, void *ud)
{
    (void)rev; (void)ud;
    int cfd = accept4(fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (cfd < 0) return;
    for (int i = 0; i < 4; i++) {
        if (!ipcc[i].used) {
            ipcc[i] = (IpcClient){ .used = true, .fd = cfd };
            ipcc[i].tid = timer_add(2000, ipc_timeout, &ipcc[i]);
            ev_add(cfd, POLLIN, ipc_client_cb, &ipcc[i]);
            return;
        }
    }
    close(cfd);
}

/* returns false if another instance is already running */
static bool ipc_init(void)
{
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    str_copy(sa.sun_path, sizeof sa.sun_path, ipc_path());
    int t = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (t >= 0) {
        if (connect(t, (struct sockaddr *)&sa, sizeof sa) == 0) { close(t); return false; }
        close(t);
    }
    unlink(sa.sun_path);
    ipc_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (ipc_fd < 0) return true;
    if (bind(ipc_fd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(ipc_fd, 4) < 0) {
        LOGW("control socket unavailable: %s", strerror(errno));
        close(ipc_fd);
        ipc_fd = -1;
        return true;
    }
    chmod(sa.sun_path, 0600);
    str_copy(g_sock_path, sizeof g_sock_path, sa.sun_path);
    ev_add(ipc_fd, POLLIN, ipc_accept_cb, NULL);
    return true;
}

static int ctl_main(int argc, char **argv)
{
    if (argc < 1) { fprintf(stderr, "usage: nema-panel ctl <reload|toggle-start|dnd [on|off]|notify S | B|clear|workspace N|status|info|power ACTION|kbd-next|kbd-prev|kbd-set N|kbd-add CODE|kbd-layouts LIST|quit>\n"); return 2; }
    char line[512] = "";
    for (int i = 0; i < argc; i++) {
        if (i) strncat(line, " ", sizeof line - strlen(line) - 1);
        strncat(line, argv[i], sizeof line - strlen(line) - 1);
    }
    strncat(line, "\n", sizeof line - strlen(line) - 1);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    str_copy(sa.sun_path, sizeof sa.sun_path, ipc_path());
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) { fprintf(stderr, "nema-panel is not running\n"); return 1; }
    struct timeval tv = { 3, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (write(fd, line, strlen(line)) < 0) return 1;
    char buf[1024];
    ssize_t n;
    int ok = 1;
    bool first = true;
    while ((n = read(fd, buf, sizeof buf - 1)) > 0) {
        buf[n] = 0;
        if (first && !strncmp(buf, "ok", 2)) ok = 0;
        first = false;
        fputs(buf, stdout);
    }
    close(fd);
    return ok;
}

/* ======================================================================
 *  Start-up, supervisor, main loop
 * ====================================================================== */

static void signal_cb(int fd, short rev, void *ud)
{
    (void)rev; (void)ud;
    struct signalfd_siginfo si;
    while (read(fd, &si, sizeof si) == (ssize_t)sizeof si) {
        switch (si.ssi_signo) {
        case SIGHUP: config_reload("SIGHUP"); break;
        case SIGTERM:
        case SIGINT: LOGI("terminating on signal %u", si.ssi_signo); ev_quit = true; break;
        case SIGCHLD: reap_children(); break;
        case SIGUSR1:
            LOGI("status: windows=%d desktops=%lu notifications=%d tray=%d sni=%d", nclients, ndesktops, nnotifs, ntray, sni_count());
            break;
        default: break;
        }
    }
}

static void vol_changed_cb(void) { mark_dirty(); }

static volatile pid_t g_child;
static void sup_sig(int s) { if (g_child > 0) kill(g_child, s); }

/* The first process only watches the real panel. If the panel ever crashes
 * (signal), it is restarted, so a bug can never leave the desktop without a panel. */
static void supervise(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = sup_sig;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGUSR1, &sa, NULL);
    time_t win_start = time(NULL);
    int crashes = 0;
    for (;;) {
        pid_t p = fork();
        if (p < 0) { sleep(1); continue; }
        if (p == 0) {
            signal(SIGTERM, SIG_DFL); signal(SIGINT, SIG_DFL); signal(SIGHUP, SIG_DFL); signal(SIGUSR1, SIG_DFL);
            return;
        }
        g_child = p;
        int st;
        while (waitpid(p, &st, 0) < 0 && errno == EINTR) {}
        g_child = 0;
        if (WIFEXITED(st)) exit(WEXITSTATUS(st));
        if (WIFSIGNALED(st)) {
            LOGE("panel process died with signal %d; restarting", WTERMSIG(st));
            time_t now = time(NULL);
            if (now - win_start > 60) { win_start = now; crashes = 0; }
            if (++crashes > 5) { LOGE("too many crashes, giving up"); exit(1); }
            sleep(1);
        }
    }
}

static void usage(void)
{
    puts("Nema Panel " NEMA_VERSION "\n"
         "usage: nema-panel [options]\n"
         "       nema-panel ctl <command>      (reload, toggle-start, dnd [on|off], sni-click I [B], menu-pick N, notify S | B, clear, workspace N, status, info,\n"
         "                                     power lock|suspend|logout|restart|shutdown, kbd-next, kbd-prev, kbd-set N,\n"
         "                                     kbd-add CODE, kbd-layouts us,ara, quit)\n"
         "options:\n"
         "  -v, --verbose       log debug output to stderr too\n"
         "      --no-supervisor run without the crash-restart supervisor\n"
         "  -V, --version\n"
         "  -h, --help\n"
         "Settings: ~/.config/nema/panel.conf   Log: ~/.local/state/nema/panel.log");
}

int main(int argc, char **argv)
{
    bool verbose = false, supervised = true;
    if (argc >= 2 && !strcmp(argv[1], "ctl")) return ctl_main(argc - 2, argv + 2);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose")) verbose = true;
        else if (!strcmp(argv[i], "--no-supervisor")) supervised = false;
        else if (!strcmp(argv[i], "-V") || !strcmp(argv[i], "--version")) { puts("nema-panel " NEMA_VERSION); return 0; }
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { usage(); return 0; }
        else { fprintf(stderr, "nema-panel: unknown option %s\n", argv[i]); usage(); return 2; }
    }

    setlocale(LC_ALL, "");
    log_init(verbose);
    if (supervised) supervise();
    log_init(verbose);
    LOGI("Nema Panel %s starting", NEMA_VERSION);

    const char *lang = getenv("LC_ALL");
    if (!lang || !*lang) lang = getenv("LC_MESSAGES");
    if (!lang || !*lang) lang = getenv("LANG");
    g_ar = lang && !strncmp(lang, "ar", 2);

    signal(SIGPIPE, SIG_IGN);
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGHUP); sigaddset(&mask, SIGTERM); sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGCHLD); sigaddset(&mask, SIGUSR1);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    int sfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);

    for (int tries = 0; tries < 40 && !dpy; tries++) {
        dpy = XOpenDisplay(NULL);
        if (!dpy) usleep(500000);
    }
    if (!dpy) { LOGE("cannot open the X display"); return 1; }
    XSetErrorHandler(x_error);
    XSetIOErrorHandler(x_io_error);
    scr = DefaultScreen(dpy);
    root = RootWindow(dpy, scr);
    XInternAtoms(dpy, (char **)atom_names, A__COUNT, False, at);

    if (!ipc_init()) { fprintf(stderr, "nema-panel is already running\n"); LOGI("another instance is running; exiting"); return 0; }

    if (config_load(&cfg) < 0) LOGI("no %s yet, using defaults", config_file());
    state_load(&stt);
    theme_apply();
    g_scale = detect_scale();
    visual_init();
    XSelectInput(dpy, root, PropertyChangeMask | StructureNotifyMask);

    panels_sync();
    tray_init();
    kbddb_load();
    kbd_init();
    kbd_boot();
    vol_init(vol_changed_cb);
    nbus_init(cfg.enable_notifications, cfg.enable_sni);
    desktops_update();
    clients_update();
    active_update();
    sys_poll(NULL);
    clock_tick(NULL);
    grab_keys();
    if (cfg.autohide) autohide_arm_all();

    mkdir_p(config_dir(), 0755);
    inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (inotify_fd >= 0) {
        if (inotify_add_watch(inotify_fd, config_dir(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE) >= 0)
            ev_add(inotify_fd, POLLIN, inotify_cb, NULL);
    }
    if (sfd >= 0) ev_add(sfd, POLLIN, signal_cb, NULL);
    ev_add(ConnectionNumber(dpy), POLLIN, x_fd_cb, NULL);
    ev_set_pre_poll(pre_poll);

    LOGI("running: %d panel(s), scale %.2f, theme %s, argb=%d", npanels, g_scale, cfg.theme, g_argb);
    while (!ev_quit) ev_step();

    LOGI("shutting down");
    popup_close();
    toast_hide();
    tray_release_all();
    XUngrabKey(dpy, AnyKey, AnyModifier, root);
    nbus_shutdown();
    for (int i = 0; i < npanels; i++) panel_destroy(&panels[i]);
    XSync(dpy, False);
    XCloseDisplay(dpy);
    if (g_sock_path[0]) unlink(g_sock_path);
    return 0;
}
