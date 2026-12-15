/* Nema Panel - icon loading (PNG from hicolor/pixmaps, ARGB buffers) */
#include "nema.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

cairo_surface_t *icon_from_argb32(const uint32_t *argb, int w, int h)
{
    if (!argb || w <= 0 || h <= 0 || w > 1024 || h > 1024) return NULL;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) { cairo_surface_destroy(s); return NULL; }
    cairo_surface_flush(s);
    uint32_t *dst = (uint32_t *)cairo_image_surface_get_data(s);
    int stride = cairo_image_surface_get_stride(s) / 4;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t p = argb[y * w + x];
            uint32_t a = p >> 24, r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
            r = r * a / 255;
            g = g * a / 255;
            b = b * a / 255;
            dst[y * stride + x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    cairo_surface_mark_dirty(s);
    return s;
}

static cairo_surface_t *try_png(const char *path)
{
    if (access(path, R_OK) != 0) return NULL;
    cairo_surface_t *s = cairo_image_surface_create_from_png(path);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) { cairo_surface_destroy(s); return NULL; }
    return s;
}

static cairo_surface_t *search_name(const char *name, const char *extra_dir)
{
    char p[700];
    cairo_surface_t *s;
    if (name[0] == '/') {
        s = try_png(name);
        return s;
    }
    if (extra_dir && *extra_dir) {
        snprintf(p, sizeof p, "%s/%s.png", extra_dir, name);
        if ((s = try_png(p))) return s;
    }
    static const char *sizes[] = { "48x48", "64x64", "32x32", "128x128", "256x256", "24x24", "22x22", "16x16", NULL };
    const char *home = getenv("HOME");
    for (int i = 0; sizes[i]; i++) {
        if (home) {
            snprintf(p, sizeof p, "%s/.local/share/icons/hicolor/%s/apps/%s.png", home, sizes[i], name);
            if ((s = try_png(p))) return s;
        }
        snprintf(p, sizeof p, "/usr/share/icons/hicolor/%s/apps/%s.png", sizes[i], name);
        if ((s = try_png(p))) return s;
    }
    snprintf(p, sizeof p, "/usr/share/pixmaps/%s.png", name);
    if ((s = try_png(p))) return s;
    snprintf(p, sizeof p, "/usr/share/pixmaps/%s", name);
    return try_png(p);
}

#define CACHE_N 128
static struct {
    char key[256];
    cairo_surface_t *surf;     /* NULL = lookup failed (negative cache) */
    bool used;
} cache[CACHE_N];
static int cache_next;

cairo_surface_t *icon_by_name(const char *name, const char *extra_dir)
{
    if (!name || !*name || strlen(name) > 120) return NULL;
    char key[256];
    snprintf(key, sizeof key, "%s|%s", name, extra_dir ? extra_dir : "");
    for (int i = 0; i < CACHE_N; i++)
        if (cache[i].used && !strcmp(cache[i].key, key))
            return cache[i].surf ? cairo_surface_reference(cache[i].surf) : NULL;

    cairo_surface_t *s = search_name(name, extra_dir);
    int slot = cache_next;
    cache_next = (cache_next + 1) % CACHE_N;
    if (cache[slot].used && cache[slot].surf) cairo_surface_destroy(cache[slot].surf);
    cache[slot].used = true;
    str_copy(cache[slot].key, sizeof cache[slot].key, key);
    cache[slot].surf = s;
    return s ? cairo_surface_reference(s) : NULL;
}
