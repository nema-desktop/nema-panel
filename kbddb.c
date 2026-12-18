/* Nema Panel - keyboard layout database.
 *
 * Reads the XKB rules list that ships with xkeyboard-config (evdev.lst / base.lst), so every
 * layout and variant the system knows (about 100 languages and 500 variants) can be chosen
 * without a hand written table. */
#include "nema.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static KbdEntry *g_ent;
static int       g_n, g_cap;
static bool      g_loaded;
static KbdOption *g_opt;
static int       g_nopt, g_optcap;

static bool ent_push(const char *code, const char *var, const char *name)
{
    if (g_n == g_cap) {
        int nc = g_cap ? g_cap * 2 : 256;
        KbdEntry *p = realloc(g_ent, (size_t)nc * sizeof *p);
        if (!p) return false;
        g_ent = p;
        g_cap = nc;
    }
    KbdEntry *e = &g_ent[g_n++];
    str_copy(e->code, sizeof e->code, code);
    str_copy(e->variant, sizeof e->variant, var);
    str_copy(e->name, sizeof e->name, name);
    return true;
}

static bool opt_push(const char *id, const char *desc)
{
    if (g_nopt == g_optcap) {
        int nc = g_optcap ? g_optcap * 2 : 128;
        KbdOption *p = realloc(g_opt, (size_t)nc * sizeof *p);
        if (!p) return false;
        g_opt = p;
        g_optcap = nc;
    }
    KbdOption *o = &g_opt[g_nopt++];
    str_copy(o->id, sizeof o->id, id);
    str_copy(o->desc, sizeof o->desc, desc);
    return true;
}

static int ent_cmp(const void *a, const void *b)
{
    const KbdEntry *x = a, *y = b;
    int c = strcasecmp(x->name, y->name);
    if (c) return c;
    c = strcmp(x->code, y->code);
    return c ? c : strcmp(x->variant, y->variant);
}

/* Parse the text of a rules .lst file. Exposed for tests (kbddb_parse). */
void kbddb_parse(const char *text)
{
    enum { S_NONE, S_LAYOUT, S_VARIANT, S_OPTION } sec = S_NONE;
    char *copy = strdup(text);
    if (!copy) return;
    char *sp = NULL;
    for (char *line = strtok_r(copy, "\n", &sp); line; line = strtok_r(NULL, "\n", &sp)) {
        if (line[0] == '!') {
            sec = !strncmp(line, "! layout", 8) ? S_LAYOUT : !strncmp(line, "! variant", 9) ? S_VARIANT
                : !strncmp(line, "! option", 8) ? S_OPTION : S_NONE;
            continue;
        }
        if (sec == S_NONE || !isspace((unsigned char)line[0])) continue;
        char *key = line;
        while (isspace((unsigned char)*key)) key++;
        char *end = key;
        while (*end && !isspace((unsigned char)*end)) end++;
        if (!*end) continue;
        *end++ = 0;
        while (isspace((unsigned char)*end)) end++;
        if (!*key || !*end) continue;
        if (sec == S_LAYOUT) {
            ent_push(key, "", end);
        } else if (sec == S_VARIANT) {
            char *colon = strchr(end, ':');
            if (!colon) continue;
            *colon++ = 0;
            while (isspace((unsigned char)*colon)) colon++;
            /* "al: Albanian (Plisi)": layout code before the colon, description after it.
             * The layout code may be listed as "us" or, for a few, "us" with extra words. */
            char *lc = end;
            str_trim(lc);
            if (*lc && *colon) ent_push(lc, key, colon);
        } else if (sec == S_OPTION) {
            opt_push(key, end);
        }
    }
    free(copy);
    g_loaded = true;
}

bool kbddb_load(void)
{
    if (g_loaded) return g_n > 0;
    static const char *paths[] = {
        "/usr/share/X11/xkb/rules/evdev.lst", "/usr/share/X11/xkb/rules/base.lst",
        "/usr/local/share/X11/xkb/rules/evdev.lst", "/usr/share/X11/xkb/rules/xorg.lst",
    };
    for (size_t i = 0; i < sizeof paths / sizeof *paths; i++) {
        size_t len = 0;
        char *txt = file_read_all(paths[i], &len);
        if (!txt) continue;
        kbddb_parse(txt);
        free(txt);
        if (g_n > 0) break;
    }
    if (g_n > 1) qsort(g_ent, (size_t)g_n, sizeof *g_ent, ent_cmp);
    if (g_n == 0) LOGW("keyboard: no XKB rules list found, layout search is empty");
    else LOGI("keyboard: %d layouts and variants, %d options", g_n, g_nopt);
    g_loaded = true;
    return g_n > 0;
}

/* Arabic names of the common languages: shown in the Arabic UI and matched by the search box. */
static const struct { const char *code, *ar; } ar_names[] = {
    { "us", "الإنجليزية" }, { "gb", "الإنجليزية (بريطانيا)" }, { "ara", "العربية" }, { "eg", "العربية (مصر)" },
    { "fr", "الفرنسية" }, { "de", "الألمانية" }, { "es", "الإسبانية" }, { "ru", "الروسية" },
    { "tr", "التركية" }, { "ir", "الفارسية" }, { "it", "الإيطالية" }, { "pt", "البرتغالية" },
    { "il", "العبرية" }, { "gr", "اليونانية" }, { "ua", "الأوكرانية" }, { "pl", "البولندية" },
    { "pk", "الأردية" }, { "in", "الهندية" }, { "cn", "الصينية" }, { "jp", "اليابانية" },
    { "kr", "الكورية" }, { "nl", "الهولندية" }, { "se", "السويدية" }, { "no", "النرويجية" },
    { "dk", "الدنماركية" }, { "fi", "الفنلندية" }, { "cz", "التشيكية" }, { "ro", "الرومانية" },
    { "hu", "المجرية" }, { "bg", "البلغارية" }, { "rs", "الصربية" }, { "hr", "الكرواتية" },
    { "th", "التايلاندية" }, { "vn", "الفيتنامية" }, { "id", "الإندونيسية" }, { "my", "الماليزية" },
    { "bd", "البنغالية" }, { "af", "الأفغانية" }, { "am", "الأرمنية" }, { "ge", "الجورجية" },
    { "et", "الأمهرية" }, { "ma", "العربية (المغرب)" }, { "dz", "العربية (الجزائر)" }, { "tn", "العربية (تونس)" },
    { "sy", "العربية (سوريا)" }, { "iq", "العربية (العراق)" }, { "sa", "العربية (السعودية)" },
};

const char *kbddb_name_ar(const char *code)
{
    for (size_t i = 0; i < sizeof ar_names / sizeof *ar_names; i++) if (!strcmp(ar_names[i].code, code)) return ar_names[i].ar;
    return NULL;
}

int kbddb_count(void) { return g_n; }
const KbdEntry *kbddb_at(int i) { return i >= 0 && i < g_n ? &g_ent[i] : NULL; }

const char *kbddb_name(const char *code, const char *variant)
{
    for (int i = 0; i < g_n; i++)
        if (!strcmp(g_ent[i].code, code) && !strcmp(g_ent[i].variant, variant ? variant : "")) return g_ent[i].name;
    return NULL;
}

const char *kbddb_option(const char *id)
{
    for (int i = 0; i < g_nopt; i++) if (!strcmp(g_opt[i].id, id)) return g_opt[i].desc;
    return NULL;
}

/* Case-insensitive search: every word of the query must occur in the name, the code or code(variant).
 * Layouts come before variants. Returns the number of indexes written to out[]. */
int kbddb_search(const char *query, int *out, int max)
{
    char q[96];
    str_copy(q, sizeof q, query ? query : "");
    str_trim(q);
    char *words[8];
    int nw = 0;
    char *sp = NULL;
    for (char *t = strtok_r(q, " \t", &sp); t && nw < 8; t = strtok_r(NULL, " \t", &sp)) words[nw++] = t;
    int n = 0;
    for (int pass = 0; pass < 2; pass++) {                  /* pass 0: base layouts, pass 1: variants */
        for (int i = 0; i < g_n && n < max; i++) {
            const KbdEntry *e = &g_ent[i];
            if ((pass == 0) != (e->variant[0] == 0)) continue;
            char hay[400];
            const char *ar = e->variant[0] ? NULL : kbddb_name_ar(e->code);
            snprintf(hay, sizeof hay, "%s %s(%s) %s", e->name, e->code, e->variant, ar ? ar : "");
            bool all = true;
            for (int w = 0; w < nw && all; w++) if (!strcasestr(hay, words[w])) all = false;
            if (all) out[n++] = i;
        }
    }
    return n;
}
