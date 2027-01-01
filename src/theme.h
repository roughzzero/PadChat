/*
 * PADCHAT THEMES
 * ==============
 * A theme is just 10 colors (plus a name). There are three ways to make one.
 * Only the third needs any programming. THEMES.md is the guide for users.
 *
 * 1) ON THE CONSOLE (easiest)
 *    Options > Appearance > New theme. Pick the colors with the controller,
 *    press Save. PadChat writes the file to /data/padchat/themes/.
 *
 * 2) WITH A TEXT FILE
 *    Make "something.theme" with one "key = #RRGGBB" per line:
 *
 *        name      = Ocean
 *        rail      = #0b1f2a    <- server icon column, top bar
 *        sidebar   = #102b39    <- channel list, settings menu, cards
 *        chat      = #143444    <- message area (the main background)
 *        input     = #1c4457    <- message box, your name box
 *        highlight = #24556c    <- selected channel / message / setting
 *        border    = #24556c    <- thin divider lines
 *        text      = #eef7fb    <- names and messages
 *        muted     = #8fb0c0    <- times, channel names, help text
 *        accent    = #2bb3c0    <- links, selection bar, switches, buttons
 *        danger    = #ff7070    <- errors, Log out, Delete
 *
 *    Put it in /data/padchat/themes/ (FTP) or in the themes/ folder of this
 *    repository (it then ships with every build). No C code changes needed.
 *
 *    Rules the loader follows (see theme_file() below):
 *      - the file name must end in ".theme"
 *      - colors are exactly 6 hex digits after '#'
 *      - a missing or broken line uses the built-in Dark color
 *      - without "name =", the file name is used
 *      - built-in names (Dark, Black, Midnight) can't be replaced
 *      - two files with the same name: the one in /data/padchat/themes wins
 *      - at most MAX_THEMES themes in total
 *
 * 3) AS A BUILT-IN THEME (ships inside the app)
 *    a. Add a row to g_themes below. The colors go in this exact order:
 *       rail, sidebar, chat, input, highlight, border, text, muted, accent, danger
 *         {"Ocean", {C(11,31,42), C(16,43,57), ... }},
 *       C(r,g,b) takes decimal values 0-255.
 *    b. Raise BUILTIN_THEMES by one.
 *    c. Rebuild.
 *
 * ADDING A NEW COLOR SLOT (for example a separate "link" color)
 *    a. add a field to Theme,
 *    b. add its file key to THEME_KEYS (same position as the field) and a
 *       short label to THEME_LABELS,
 *    c. raise THEME_SLOTS,
 *    d. give it a value in every row of g_themes,
 *    e. add a #define below and use it in the drawing code.
 *    The loader, the saver and the on-console editor pick it up by themselves.
 *    Old theme files keep working: the new key falls back to the Dark value.
 */
#include <dirent.h>
#include <sys/stat.h>
typedef struct { SDL_Color rail, sidebar, chat, input, highlight, border, text, muted, accent, danger; } Theme;
#define THEME_SLOTS 10
_Static_assert(sizeof(Theme) == THEME_SLOTS * sizeof(SDL_Color), "Theme must only hold colors");
static const char *THEME_KEYS[THEME_SLOTS] =
    {"rail", "sidebar", "chat", "input", "highlight", "border", "text", "muted", "accent", "danger"};
static const char *THEME_LABELS[THEME_SLOTS] = /* names shown in the editor */
    {"Server column", "Sidebar", "Chat background", "Message box", "Selection",
     "Divider lines", "Main text", "Muted text", "Accent", "Danger"};

#define C(r,g,b) {r, g, b, 255}
#define MAX_THEMES 40
#define USER_THEMES g_themes_dir /* /data/padchat/themes, see native.h */
/* path is the .theme file a custom theme came from ("" for built-ins) */
typedef struct { char name[40]; Theme c; char path[512]; } NamedTheme;
#define BUILTIN_THEMES 3
static NamedTheme g_themes[MAX_THEMES] = {
    {"Dark",     {C(44,45,50), C(44,45,50), C(50,51,57), C(56,58,64), C(66,68,75), C(62,63,69),
                  C(242,243,245), C(150,155,165), C(88,101,242), C(242,63,66)}, ""},
    {"Black",    {C(0,0,0), C(0,0,0), C(0,0,0), C(17,17,20), C(32,32,36), C(34,34,38),
                  C(232,235,242), C(146,153,171), C(0,140,245), C(242,63,66)}, ""},
    {"Midnight", {C(14,17,30), C(21,26,44), C(27,33,55), C(37,45,73), C(46,55,88), C(48,56,86),
                  C(232,235,242), C(140,150,185), C(96,140,255), C(240,100,100)}, ""},
};
static int g_theme_count = BUILTIN_THEMES;
static Theme TH;
#define BG_RAIL  (TH.rail)
#define BG_SIDE  (TH.sidebar)
#define BG_CHAT  (TH.chat)
#define BG_INPUT (TH.input)
#define BG_RAISE (TH.highlight)
#define LINE     (TH.border)
#define TEXT     (TH.text)
#define DIM      (TH.muted)
#define ACCENT   (TH.accent)
#define ERR      (TH.danger)

/* One "key = #RRGGBB" per line. Missing or invalid keys keep the Dark value. */
static void theme_file(const char *path, const char *file) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    NamedTheme t = g_themes[0];
    snprintf(t.name, sizeof t.name, "%.*s", (int)(strlen(file) - 6), file);
    char line[128], key[24], val[40];
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, " %23[a-z] = %39[^\r\n]", key, val) != 2) continue;
        if (!strcmp(key, "name")) { snprintf(t.name, sizeof t.name, "%s", val); continue; }
        unsigned rgb;
        if (val[0] != '#' || strspn(val + 1, "0123456789abcdefABCDEF") != 6 || sscanf(val + 1, "%6x", &rgb) != 1) continue;
        for (int i = 0; i < THEME_SLOTS; i++)
            if (!strcmp(key, THEME_KEYS[i]))
                ((SDL_Color *)&t.c)[i] = (SDL_Color){(Uint8)(rgb >> 16), (Uint8)(rgb >> 8), (Uint8)rgb, 255};
    }
    fclose(f);
    snprintf(t.path, sizeof t.path, "%s", path);
    for (int i = 0; i < g_theme_count; i++)
        if (!strcmp(g_themes[i].name, t.name)) { if (i >= BUILTIN_THEMES) g_themes[i] = t; return; }
    if (g_theme_count < MAX_THEMES) g_themes[g_theme_count++] = t;
}
static void theme_entry(const char *dir, const char *name) {
    size_t n = strlen(name);
    if (n <= 6 || strcmp(name + n - 6, ".theme")) return;
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    theme_file(path, name);
}
/* opendir is refused inside a PS5 title, so the kernel's own listing is used there. */
static void theme_dir(const char *dir) {
#ifdef __PROSPERO__
    static char part[1 << 16] __attribute__((aligned(8)));
    int fd = open(dir, O_RDONLY | O_DIRECTORY), n;
    if (fd < 0) return;
    while ((n = sceKernelGetdents(fd, part, sizeof part)) > 0)
        for (int at = 0; at < n;) {
            const struct dirent *e = (const struct dirent *)(part + at);
            if (!e->d_reclen) break;
            theme_entry(dir, e->d_name);
            at += e->d_reclen;
        }
    close(fd);
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) theme_entry(dir, e->d_name);
    closedir(d);
#endif
}
static void themes_load(void) {
    g_theme_count = BUILTIN_THEMES;
    theme_dir("themes");
    theme_dir(USER_THEMES);
    plog("themes: %d custom", g_theme_count - BUILTIN_THEMES);
}

/* Writes t as a .theme file, the same format people can write by hand, to
 * USER_THEMES: the app's own folder is replaced by updates.
 * Returns 1 on success and stores the file's location in t->path. */
static int theme_save(NamedTheme *t) {
    mkdir(USER_THEMES, 0777);
    char path[512];
    snprintf(path, sizeof path, "%s/%s.theme", USER_THEMES, t->name);
    FILE *f = fopen(path, "w");
    if (!f) return 0;
    fprintf(f, "# Made with PadChat. Share this file: see THEMES.md\nname = %s\n", t->name);
    const SDL_Color *c = (const SDL_Color *)&t->c;
    for (int i = 0; i < THEME_SLOTS; i++)
        fprintf(f, "%-9s = #%02x%02x%02x\n", THEME_KEYS[i], c[i].r, c[i].g, c[i].b);
    if (fclose(f)) return 0;
    snprintf(t->path, sizeof t->path, "%s", path);
    return 1;
}

/* ---- saved settings ---- */
static struct { int size, h24, tz, updates, swap, stick, speed, rumble, pics; char theme[40]; }
    S = {1, 0, 0, 1, 0, 1, 1, 1, 1, "Dark"};
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int theme_index(void) {
    for (int i = 0; i < g_theme_count; i++) if (!strcmp(g_themes[i].name, S.theme)) return i;
    return 0;
}
static void theme_apply(int i) { TH = g_themes[i].c; snprintf(S.theme, sizeof S.theme, "%s", g_themes[i].name); }
static void settings_load(void) {
    themes_load();
    FILE *f = fopen(SETTINGS_FILE, "r");
    if (f) {
        char line[160], name[40] = "";
        int v[9] = {0}, ok = 0;
        if (fgets(line, sizeof line, f)) {
            if (sscanf(line, "v3 %d %d %d %d %d %d %d %d %d %39[^\n]", v, v+1, v+2, v+3, v+4, v+5, v+6, v+7, v+8, name) == 10) ok = 1;
            else if (sscanf(line, "v2 %d %d %d %d %d %d %d %d %39[^\n]", v, v+1, v+2, v+3, v+4, v+5, v+6, v+7, name) == 9) ok = 1, v[8] = 1; /* 1.1.0 file */
        }
        if (ok) {
            S.size = clampi(v[0], 0, 2); S.h24 = !!v[1]; S.tz = clampi(v[2], -12, 14); S.updates = !!v[3];
            S.swap = !!v[4]; S.stick = clampi(v[5], 0, 2); S.speed = clampi(v[6], 0, 2); S.rumble = !!v[7]; S.pics = !!v[8];
            memcpy(S.theme, name, sizeof name);
        }
        fclose(f);
    }
    theme_apply(theme_index());
}
static void settings_save(void) {
    FILE *f = fopen(SETTINGS_FILE, "w");
    if (!f) return;
    fprintf(f, "v3 %d %d %d %d %d %d %d %d %d %s\n", S.size, S.h24, S.tz, S.updates, S.swap, S.stick, S.speed, S.rumble, S.pics, S.theme);
    fclose(f);
}
