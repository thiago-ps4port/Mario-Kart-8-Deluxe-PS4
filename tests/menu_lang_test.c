// Every word of the quick menu (runtime/quickmenu.c) in each language (runtime/menu_lang.c). menu_lang_test: prints "ok ..."
// for each check, or what is wrong.
#include <stdlib.h>
#include <string.h>

#include "quickmenu.c"
#include "menu_lang.c"

static const char *g_lang = "en";
static uint32_t g_gen = 1;
const char *settings_get(const char *k, const char *d) { return !strcmp(k, "menu_language") ? g_lang : d; }
uint32_t settings_generation(void) { return g_gen; }
int host_language(void) { return 2; }
// (what else quickmenu.c calls: nothing here runs it)
int buttons_there(void) { return 1; }
int hid_player_allowed(int p) { return (void)p, 1; }
int host_input_confirm_is_circle(void) { return 0; }
void pad_shortcut_set(int w, uint64_t b) { (void)w, (void)b; }
void plat_mutex_lock(PlatMutex *m) { (void)m; }
void plat_mutex_unlock(PlatMutex *m) { (void)m; }
uint64_t plat_now_ns(void) { return 1; }
uint32_t players_generation(void) { return 0; }
void players_line(int p, char *o, size_t n) { (void)p, (void)n, *o = 0; }
int players_moving(void) { return 0; }
void rt_log(const char *f, ...) { (void)f; }
int settings_changed_since_boot(const char *k, const char *d) { return (void)k, (void)d, 0; }
const char *settings_default(const char *k, const char *d) { return (void)k, d; }
int settings_get_int(const char *k, int d) { return (void)k, d; }
const char *settings_path(void) { return ""; }
void settings_save(void) {}
int settings_saved_ok(void) { return 1; }
void settings_set(const char *k, const char *v) { (void)k, (void)v; }

static int g_bad;
static void need(const char *en) {   // (names of things and numbers stay as they are)
    if (!en) return;
    for (int i = 0; i < N; i++) if (!strcmp(WORDS[i].en, en)) return;
    int letters = 0;
    for (const char *p = en; *p; p++) letters += *p >= 'a' && *p <= 'z';
    if (letters > 1 && strcmp(en, "English") && strncmp(en, "Portugu", 7) && strncmp(en, "Espa", 4) && !strstr(en, "PlayStation") &&
        strcmp(en, "Nintendo Switch") && strcmp(en, "Touchpad + R3") && strcmp(en, "PS4 Pro")) printf("no words for: %s\n", en), g_bad = 1;
}
static void formats(const char *s, char *out) {   // the conversions of a format, in order
    for (; *s; s++)
        if (*s == '%') { do *out++ = *s++; while (*s && !strchr("dsfu", *s)); if (!*s) break; *out++ = *s; }
    *out = 0;
}
#define CHECK(name) (printf("%s " name "\n", g_bad ? "FAILED" : "ok"), g_bad = 0)
int main(void) {
    for (int i = 0; i < NITEMS; i++) {
        need(ITEMS[i].label), need(ITEMS[i].help);
        if (ITEMS[i].type == T_ACTION) need(ITEMS[i].def);
        for (int k = 0; ITEMS[i].names && ITEMS[i].names[k]; k++) need(ITEMS[i].names[k]);
    }
    for (int t = 0; t < QM_TABS; t++) need(TAB_NAMES[t]);
    CHECK("rows");
    for (int i = 0; i < N; i++) {
        char a[64], b[64], c[64];
        formats(WORDS[i].en, a), formats(WORDS[i].pt, b), formats(WORDS[i].es, c);
        const int text = strchr(WORDS[i].en, '%') != NULL;
        if (text && (strcmp(a, b) || strcmp(a, c))) printf("another format: %s\n", WORDS[i].en), g_bad = 1;
    }
    CHECK("formats");
    QmView v;
    for (int i = 0; i < N; i++) for (int l = 0; l < 2; l++) {
        const char *s = l ? WORDS[i].es : WORDS[i].pt;
        if (strlen(s) >= sizeof v.help) printf("too long: %s\n", s), g_bad = 1;
    }
    for (int i = 0; i < NITEMS; i++) for (int l = 1; l < 3; l++) {
        g_lang = l == 1 ? "pt" : "es", g_gen++;
        if (strlen(menu_tr(ITEMS[i].label)) >= sizeof v.row[0].label) printf("too long: %s\n", menu_tr(ITEMS[i].label)), g_bad = 1;
    }
    CHECK("lengths");
    g_lang = "pt", g_gen++; if (strcmp(menu_tr("Close"), "Fechar")) g_bad = 1;
    g_lang = "auto", g_gen++; if (strcmp(menu_tr("Close"), "Cerrar")) g_bad = 1;
    g_lang = "en", g_gen++; if (strcmp(menu_tr("Close"), "Close")) g_bad = 1;
    if (strcmp(menu_tr("not a word of it"), "not a word of it")) g_bad = 1;
    CHECK("choice");
    return 0;
}
