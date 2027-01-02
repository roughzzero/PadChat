/*
 * PadChat - unofficial homebrew Discord client for jailbroken PS5.
 * Uses a user token, which breaks Discord's Terms and can get the account
 * disabled. SDL2 + SDL2_ttf + SDL2_image + libcurl.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_image.h>
#include <SDL2/SDL_ttf.h>
#include <curl/curl.h>
#include <ctype.h>
#include <stdarg.h>
#include <qrcodegen.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "json.h"
#ifdef __PROSPERO__
#include "ime.h"
#endif

#define CA_FILE    "assets/cacert.pem"
#ifndef API_BASE /* the tests point these at a local stand-in */
#define API_BASE   "https://discord.com/api/v10"
#define CDN        "https://cdn.discordapp.com"
#endif
#define W 1920
#define H 1080

#define RGB(r,g,b) ((SDL_Color){r, g, b, 255})
#ifdef UPDATE_PRERELEASE
#define BUILD_LABEL " test"
#else
#define BUILD_LABEL ""
#endif
#include "native.h"
#include "theme.h"

typedef struct { char id[24], name[128], icon[48]; } Guild;
typedef struct { char id[24], name[128], avatar[48], user[24], username[64]; int category /* 1 heading, 2 Friends */, pos, group, voice; unsigned long long last; } Channel;
#define MAX_PICS 4
#define MAX_FILES 10 /* Discord allows ten attachments */
typedef struct { char name[128], url[600]; } Att;
typedef struct { char url[600]; int w, h; } Pic; /* w, h: size on screen */
typedef struct { char id[24], author[128], uid[24], avatar[48], reply[200], eprov[64], etitle[200], edesc[320], text[4096]; long long when;
                 Pic pic[MAX_PICS]; char username[64]; Att file[MAX_FILES]; int nfile; int npics, pings /* mentions you */, height /* cached layout, 0 = not measured */; } Msg;

#define MAX_GUILDS 200
#define MAX_CHANNELS 500
#define PAGE_MSGS 50   /* per request */
#define MAX_MSGS 500   /* kept while reading back */
static Guild g_guilds[MAX_GUILDS];         static int g_guild_count;
static Channel g_channels[MAX_CHANNELS];   static int g_channel_count;
static Msg g_msgs[MAX_MSGS];               static int g_msg_count;
static char g_token[256], g_me_name[128] = "Me", g_me_username[64], g_me_id[24], g_me_avatar[48];
static char g_error[160], g_draft[8192], g_open_id[24], g_open_name[128];

typedef enum { ST_LOGIN, ST_APP } AppState;
static AppState g_state = ST_LOGIN;
enum { F_RAIL, F_LIST, F_CHAT, F_PEOPLE };
enum { V_CHAT, V_FRIENDS };
static int g_focus = F_RAIL, g_view = V_CHAT, g_rail = 0 /* 0 = DMs */, g_shown = 0, g_sel = 0, g_scroll = 0, g_typing = 0;
static int g_msg_sel = -1; /* -1: the message box */
static char g_reply_id[24], g_reply_name[128], g_open_guild[24];
static int g_open_group, g_open_voice, g_rejected;
static atomic_int g_quit, g_dirty;
#define REFRESH_MS 5000
#define COPY(dst, src) snprintf(dst, sizeof(dst), "%s", src)
static const char *display_name(const J *u) {
    const char *n = j_s(u, "global_name");
    return *n ? n : j_s(u, "username");
}

#include "net.h"
#include "mention.h"
#include "data.h"
#include "gateway.h"
#include "voice.h"
#include <openssl/rand.h>

/* ------------------- images: downloaded on a worker thread ---------------- */
#define MAX_IMG 384
#define IMG_WORKERS 3
/* state: 0 free, 1 wanted, 2 downloading, 3 finished */
typedef struct { char url[600]; SDL_Surface *surf; SDL_Texture *tex; int state, pic, fails; Uint32 used, retry_at; } Img;
static Img g_img[MAX_IMG];
static pthread_mutex_t g_img_lock = PTHREAD_MUTEX_INITIALIZER;

static SDL_Surface *circle_mask(SDL_Surface *in, float round) {
    SDL_Surface *s = SDL_ConvertSurfaceFormat(in, SDL_PIXELFORMAT_ARGB8888, 0);
    SDL_FreeSurface(in);
    if (!s) return NULL;
    float cx = s->w / 2.0f, cy = s->h / 2.0f, r = (cx < cy ? cx : cy) * round;
    for (int y = 0; y < s->h; y++) {
        Uint32 *row = (Uint32 *)((Uint8 *)s->pixels + y * s->pitch);
        for (int x = 0; x < s->w; x++) {
            float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
            dx = SDL_fabsf(dx) - (cx - r); dy = SDL_fabsf(dy) - (cy - r);
            if (dx > 0 && dy > 0) {
                float a = r - SDL_sqrtf(dx * dx + dy * dy) + 0.5f; /* soft edge */
                if (a < 1) row[x] = (row[x] & 0x00FFFFFF) | ((Uint32)((row[x] >> 24) * (a > 0 ? a : 0)) << 24);
            }
        }
    }
    return s;
}
static void *image_thread(void *arg) {
    (void)arg;
    CURL *c = curl_easy_init(); /* reused: one connection for many pictures */
    while (c && !atomic_load(&g_quit)) {
        int k = -1, pic = 0; char url[600];
        pthread_mutex_lock(&g_img_lock);
        for (int i = 0; i < MAX_IMG; i++) /* what was on screen last goes first */
            if (g_img[i].state == 1 && (k < 0 || g_img[i].used > g_img[k].used)) k = i;
        if (k >= 0) { g_img[k].state = 2; pic = g_img[k].pic; COPY(url, g_img[k].url); }
        pthread_mutex_unlock(&g_img_lock);
        if (k < 0) { SDL_Delay(30); continue; }
        struct Buf b = {0};
        SDL_Surface *s = NULL;
        long st = http_on(c, NULL, url, NULL, NULL, &b); /* the CDN never gets the token */
        if (st == 200 && b.len) {
            s = IMG_Load_RW(SDL_RWFromConstMem(b.data, (int)b.len), 1);
            if (s && !pic) s = circle_mask(s, strstr(url, "/icons/") ? 0.55f : 1.0f);
        }
        free(b.data);
        pthread_mutex_lock(&g_img_lock);
        g_img[k].surf = s; g_img[k].state = 3;
        if (!s) { /* try again later, waiting longer each time */
            if (g_img[k].fails < 5) g_img[k].fails++;
            g_img[k].retry_at = SDL_GetTicks() + (st >= 400 && st < 500 ? 600000u : 2000u << g_img[k].fails);
        }
        pthread_mutex_unlock(&g_img_lock);
        atomic_store(&g_dirty, 1);
    }
    if (c) curl_easy_cleanup(c);
    return NULL;
}
#include "update.h"

/* NULL while loading or if the download failed. */
#define MAX_PIC_CACHE 48
static SDL_Texture *cached(SDL_Renderer *r, const char *url, int pic) {
    SDL_Texture *t = NULL; int k = -1, pics = 0, oldest = -1;
    /* signed links change their query between fetches, so match pictures without it */
    size_t key = pic ? strcspn(url, "?") : strlen(url) + 1;
    pthread_mutex_lock(&g_img_lock);
    for (int i = 0; i < MAX_IMG; i++) {
        Img *m = &g_img[i];
        if (m->state && !strncmp(m->url, url, key)) {
            m->used = SDL_GetTicks();
            if (m->state == 3 && !m->surf && !m->tex && SDL_TICKS_PASSED(SDL_GetTicks(), m->retry_at)) m->state = 1;
            if (m->state == 3 && m->surf) { m->tex = SDL_CreateTextureFromSurface(r, m->surf); SDL_FreeSurface(m->surf); m->surf = NULL; }
            t = m->tex; k = -2; break;
        }
        if (m->state && m->pic) { pics++; if (m->state == 3 && (oldest < 0 || m->used < g_img[oldest].used)) oldest = i; }
        if (m->state == 0) { if (k < 0 || g_img[k].state) k = i; }
        else if (m->state == 3 && (k < 0 || (g_img[k].state && m->used < g_img[k].used))) k = i;
    }
    if (k >= 0 && pic && pics >= MAX_PIC_CACHE && oldest >= 0) k = oldest; /* cap picture memory */
    if (k >= 0) {
        Img *m = &g_img[k];
        if (m->tex) SDL_DestroyTexture(m->tex);
        if (m->surf) SDL_FreeSurface(m->surf);
        memset(m, 0, sizeof *m); COPY(m->url, url); m->pic = pic; m->state = 1; m->used = SDL_GetTicks();
    }
    pthread_mutex_unlock(&g_img_lock);
    return t;
}
/* ------------------- local HTTP server for QR login -------------------- */
static atomic_int g_got_token = 0;

static void url_decode(char *s) {
    char *o = s;
    while (*s) {
        if (*s == '+') { *o++ = ' '; s++; }
        else if (*s == '%' && s[1] && s[2]) {
            char hex[3] = {s[1], s[2], 0};
            *o++ = (char)strtol(hex, NULL, 16);
            s += 3;
        } else *o++ = *s++;
    }
    *o = '\0';
}

static const char *LOGIN_PAGE =
    "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n\r\n"
    "<html><body style='background:#0c0e14;color:#eee;font-family:sans-serif;"
    "padding:24px'><h2>PadChat login</h2>"
    "<p>Paste your Discord token below (from your browser's dev tools while "
    "logged in on discord.com). It goes straight to your PS5 over this "
    "Wi-Fi - nowhere else.</p>"
    "<form method='POST' action='/token'>"
    "<textarea name='t' rows='3' style='width:100%'></textarea><br><br>"
    "<button style='padding:10px 20px'>Send to console</button>"
    "</form></body></html>";

static char g_login_url[96];
#include "captcha.h"

static void *http_server_thread(void *arg) {
    int port = *(int *)arg;
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0) return NULL;
    listen(srv, 4);

    while (!atomic_load(&g_got_token)) {
        struct sockaddr_in cli; socklen_t cl = sizeof(cli);
        int fd = accept(srv, (struct sockaddr *)&cli, &cl);
        if (fd < 0) continue;
        char req[16384] = {0};
        ssize_t n = 0, got;
        while ((got = read(fd, req + n, sizeof(req) - 1 - n)) > 0) {
            n += got;
            char *h = strstr(req, "\r\n\r\n");
            char *cl_hdr = strcasestr(req, "Content-Length:");
            if (h && (!cl_hdr || (long)strlen(h + 4) >= atol(cl_hdr + 15))) break;
        }
        char *form = strstr(req, "\r\n\r\n");
        if (n > 0 && strncmp(req, "POST /captcha", 13) == 0 && form) {
            captcha_submit(fd, form + 4);
        } else if (n > 0 && strncmp(req, "GET /captcha", 12) == 0) {
            captcha_page(fd);
        } else if (n > 0 && strncmp(req, "POST /token", 11) == 0) {
            char *body = strstr(req, "\r\n\r\n");
            if (body) {
                body += 4;
                char *t = strstr(body, "t=");
                if (t) {
                    t += 2;
                    char *end = strchr(t, '&');
                    if (end) *end = '\0';
                    url_decode(t);
                    strncpy(g_token, t, sizeof(g_token) - 1);
                    FILE *f = fopen(TOKEN_FILE, "w");
                    if (f) { fputs(g_token, f); fclose(f); }
                    atomic_store(&g_got_token, 1);
                }
            }
            const char *ok = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n\r\n"
                              "<body style='background:#0c0e14;color:#5be382;"
                              "font-family:sans-serif;padding:24px'>"
                              "Got it - check your PS5.</body>";
            write(fd, ok, strlen(ok));
        } else {
            write(fd, LOGIN_PAGE, strlen(LOGIN_PAGE));
        }
        close(fd);
    }
    close(srv);
    return NULL;
}

#include "qrauth.h"

/* Finds this console's LAN IPv4 without needing getifaddrs: connect() a
 * UDP socket to any public address (no packet is actually sent for UDP
 * connect) and read back the local address the kernel picked. */
static int local_ip(char *out, size_t outsz) {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return 0;
    struct sockaddr_in remote = {0};
    remote.sin_family = AF_INET;
    remote.sin_port = htons(80);
    inet_pton(AF_INET, "8.8.8.8", &remote.sin_addr);
    if (connect(s, (struct sockaddr *)&remote, sizeof(remote)) != 0) { close(s); return 0; }
    struct sockaddr_in local; socklen_t len = sizeof(local);
    getsockname(s, (struct sockaddr *)&local, &len);
    close(s);
    inet_ntop(AF_INET, &local.sin_addr, out, outsz);
    return 1;
}

/* --------------------------------- layout -------------------------------- */
/* All sizes are pixels on a 1920x1080 screen. */
#define TOP     34            /* title bar */
#define RAIL    72            /* server icons */
#define CHAT_X  372           /* channel list ends here */
#define BOXH    56
#define BOXY    (H - BOXH - 8) /* message box and name box share this line */
static TTF_Font *F, *FS, *FB, *FM, *FH; /* body, small, semibold, title, heading */
static int g_menu, g_cat, g_row, g_in_page, g_popup_sel, g_hint_x, g_maxscroll, g_lh = 27, running = 1;
static int g_line_h(void) { return g_lh; }

/* The font files are read into memory once: opening them by relative path through
 * SDL failed on the console ("Invalid argument"). The bytes stay allocated,
 * because SDL_ttf reads from them for as long as a font is open. */
static void *read_asset(const char *name, int *len) {
    void plog(const char *fmt, ...);
    char path[64];
    snprintf(path, sizeof path, "/app0/%s", name);
    FILE *in = fopen(path, "rb");
    if (!in) { plog("open %s failed: %s", path, strerror(errno)); return NULL; }
    size_t cap = 4u << 20, n = 0, got;
    char *data = malloc(cap);
    while (data && (got = fread(data + n, 1, cap - n, in)) > 0) {
        n += got;
        if (n == cap) {
            char *more = realloc(data, cap *= 2);
            if (!more) free(data);
            data = more;
        }
    }
    if (data && (ferror(in) || !n)) { plog("read %s failed after %d bytes: %s", path, (int)n, strerror(errno)); free(data); data = NULL; }
    fclose(in);
    *len = (int)n;
    return data;
}

static void load_fonts(void) {
    void plog(const char *fmt, ...);
    static const int pct[] = {90, 100, 118};
    static const char *const files[] = {"assets/regular.otf", "assets/semibold.otf"};
    static const struct { int file, size; } f[] = {{0, 19}, {0, 15}, {1, 19}, {1, 23}, {1, 32}};
    static void *data[2];
    static int len[2];
    TTF_Font **slot[] = {&F, &FS, &FB, &FM, &FH};
    for (int i = 0; i < 2; i++)
        if (!data[i]) data[i] = read_asset(files[i], &len[i]);
    for (int i = 0; i < 5; i++) {
        int k = f[i].file;
        if (*slot[i]) TTF_CloseFont(*slot[i]);
        *slot[i] = data[k] ? TTF_OpenFontRW(SDL_RWFromConstMem(data[k], len[k]), 1, f[i].size * pct[S.size] / 100) : NULL;
        if (data[k] && !*slot[i]) plog("font %s failed: %s", files[k], TTF_GetError());
    }
    g_lh = 27 * pct[S.size] / 100;
}
static void fill(SDL_Renderer *r, int x, int y, int w, int h, SDL_Color c) {
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, 255);
    SDL_Rect q = {x, y, w, h};
    SDL_RenderFillRect(r, &q);
}
static float cover(float d) { return d < -0.5f ? 1 : d > 0.5f ? 0 : 0.5f - d; }
static void round_rect(SDL_Renderer *r, int x, int y, int w, int h, int rad, SDL_Color c) {
    if (rad * 2 > h) rad = h / 2;
    if (rad * 2 > w) rad = w / 2;
    fill(r, x, y + rad, w, h - 2 * rad, c);
    fill(r, x + rad, y, w - 2 * rad, rad, c);
    fill(r, x + rad, y + h - rad, w - 2 * rad, rad, c);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    for (int j = 0; j < rad; j++) for (int i = 0; i < rad; i++) {
        float dx = rad - i - 0.5f, dy = rad - j - 0.5f, a = cover(SDL_sqrtf(dx * dx + dy * dy) - rad);
        if (a <= 0) continue;
        SDL_SetRenderDrawColor(r, c.r, c.g, c.b, (Uint8)(a * 255));
        SDL_RenderDrawPoint(r, x + i, y + j);
        SDL_RenderDrawPoint(r, x + w - 1 - i, y + j);
        SDL_RenderDrawPoint(r, x + i, y + h - 1 - j);
        SDL_RenderDrawPoint(r, x + w - 1 - i, y + h - 1 - j);
    }
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}
static int text_w(TTF_Font *f, const char *s) { int w = 0, h = 0; TTF_SizeUTF8(f, s, &w, &h); return w; }
/* Channel names are full of emoji and wide bars that would show as empty boxes. */
static void tidy_name(char *s) {
    char *o = s;
    for (const unsigned char *p = (const unsigned char *)s; *p; ) {
        int len = *p >= 0xF0 ? 4 : *p >= 0xE0 ? 3 : *p >= 0xC0 ? 2 : 1, have = 1;
        Uint32 c = len == 1 ? *p : *p & (0x3F >> (len - 1));
        while (have < len && (p[have] & 0xC0) == 0x80) c = c << 6 | (p[have++] & 63);
        if (c == 0xFF5C || c == 0x2502 || c == 0x2503) *o++ = '|';
        else if (c < 0x80 || (F && TTF_GlyphIsProvided32(F, c))) { memmove(o, p, have); o += have; }
        p += have;
    }
    *o = 0;
}
static void text(SDL_Renderer *r, TTF_Font *f, const char *s, int x, int y, int maxw, SDL_Color c) {
    if (!*s) return;
    char cut[600];
    if (maxw > 0 && text_w(f, s) > maxw) { /* shorten and add "..." */
        size_t n = strlen(s);
        if (n > sizeof cut - 4) n = sizeof cut - 4;
        do {
            while (n && (s[--n] & 0xC0) == 0x80) {}
            memcpy(cut, s, n); strcpy(cut + n, "...");
        } while (n && text_w(f, cut) > maxw);
        s = cut;
    }
    SDL_Surface *su = TTF_RenderUTF8_Blended(f, s, c);
    if (!su) return;
    SDL_Texture *t = SDL_CreateTextureFromSurface(r, su);
    int w = maxw && su->w > maxw ? maxw : su->w;
    SDL_Rect src = {0, 0, w, su->h}, dst = {x, y, w, su->h};
    SDL_RenderCopy(r, t, &src, &dst);
    SDL_DestroyTexture(t);
    SDL_FreeSurface(su);
}
static int g_line_h(void);
static SDL_Color mix(SDL_Color a, SDL_Color b, float t) {
    return RGB((Uint8)(a.r + (b.r - a.r) * t), (Uint8)(a.g + (b.g - a.g) * t), (Uint8)(a.b + (b.b - a.b) * t));
}
/* One line of message text. *pill carries over when a long mention wraps. */
static void draw_line(SDL_Renderer *r, const char *s, int x, int y, int *pill) {
    SDL_Color plain = strncmp(s, "http", 4) ? TEXT : ACCENT;
    while (*s) {
        if (*s == MARK_ON) { *pill = 1; s++; continue; }
        if (*s == MARK_OFF) { *pill = 0; s++; continue; }
        char part[600]; size_t n = 0;
        while (*s && *s != MARK_ON && *s != MARK_OFF && n < sizeof part - 1) part[n++] = *s++;
        part[n] = 0;
        int w = text_w(F, part);
        if (*pill) round_rect(r, x - 2, y, w + 4, g_line_h() - 2, 5, mix(BG_CHAT, ACCENT, .32f));
        text(r, F, part, x, y, 0, *pill ? mix(ACCENT, TEXT, .55f) : plain);
        x += w;
    }
}
/* Word wraps s; returns line count. Draws only when r is set. */
static int wrap(SDL_Renderer *r, const char *s, int x, int y, int maxw, int max) {
    int lines = 0, pill = 0;
    while (*s && lines < max) {
        char line[600], seen[600]; size_t n = 0, brk = 0;
        while (s[n] && s[n] != '\n' && n < sizeof line - 5) {
            size_t m = n + 1;
            while ((s[m] & 0xC0) == 0x80) m++;
            memcpy(line, s, m); line[m] = 0;
            strip_marks(line, seen, sizeof seen); /* marks take no room */
            if (text_w(F, seen) > maxw) { if (brk) n = brk; break; }
            if (s[n] == ' ') brk = n;
            n = m;
        }
        if (!n && s[n] != '\n') n = 1;
        memcpy(line, s, n); line[n] = 0;
        if (r) draw_line(r, line, x, y + lines * g_line_h(), &pill);
        lines++; s += n;
        if (*s == '\n' || *s == ' ') s++;
    }
    return lines ? lines : 1;
}
/* Picture if we have one, otherwise a colored circle with the initial. */
static SDL_Texture *image(SDL_Renderer *r, const char *kind, const char *id, const char *hash) {
    if (!*id || !*hash ) return NULL;
    char url[200];
    snprintf(url, sizeof url, CDN "/%s/%s/%s.png?size=64", kind, id, hash);
    return cached(r, url, 0);
}
static void box(SDL_Renderer *r, int x, int y, int w, int h, int rad, SDL_Color in);
static void picture(SDL_Renderer *r, const Pic *p, int x, int y) {
    SDL_Texture *t = cached(r, p->url, 1);
    if (t) { SDL_Rect q = {x, y, p->w, p->h}; SDL_RenderCopy(r, t, NULL, &q); }
    else box(r, x, y, p->w, p->h, 6, BG_SIDE);
}
static void avatar(SDL_Renderer *r, const char *kind, const char *id, const char *hash, const char *name, int x, int y, int d) {
    SDL_Texture *t = !S.pics && !strcmp(kind, "avatars") ? NULL : image(r, kind, id, hash);
    if (t) { SDL_Rect q = {x, y, d, d}; SDL_RenderCopy(r, t, NULL, &q); return; }
    static const SDL_Color pal[] = {{0,112,209,255},{0,150,136,255},{158,87,200,255},{200,110,40,255},{190,60,100,255}};
    unsigned h = 0; for (const char *p = id; *p; p++) h = h * 31 + (unsigned char)*p;
    round_rect(r, x, y, d, d, d / 2, pal[h % 5]);
    char ini[5] = {0}; int n = name[0] ? 1 : 0;
    while (n && n < 4 && (name[n] & 0xC0) == 0x80) n++;
    memcpy(ini, name, n);
    TTF_Font *font = d >= 72 ? FH : FB;
    int tw_ = 0, th_ = 0; TTF_SizeUTF8(font, ini, &tw_, &th_);
    text(r, font, ini, x + (d - tw_) / 2, y + (d - th_) / 2, 0, RGB(255,255,255));
}
static void box(SDL_Renderer *r, int x, int y, int w, int h, int rad, SDL_Color in) {
    round_rect(r, x, y, w, h, rad, LINE);
    round_rect(r, x + 1, y + 1, w - 2, h - 2, rad, in);
}
/* ---- controller button icons, drawn with anti-aliasing so no image files ---- */
enum { I_CROSS, I_CIRCLE, I_SQUARE, I_TRIANGLE, I_UPDOWN, I_LEFTRIGHT, I_OPTIONS, I_R2, I_L2, I_L1R1, I_R1, I_L1 };
static float seg(float px, float py, float ax, float ay, float bx, float by) {
    float vx = bx - ax, vy = by - ay, t = ((px - ax) * vx + (py - ay) * vy) / (vx * vx + vy * vy);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return SDL_sqrtf((px - ax - t * vx) * (px - ax - t * vx) + (py - ay - t * vy) * (py - ay - t * vy));
}
/* distance to a bar (|x| <= hw, |y| <= hh), negative inside */
static float bar(float x, float y, float hw, float hh) {
    float dx = SDL_fabsf(x) - hw, dy = SDL_fabsf(y) - hh;
    return dx > dy ? dx : dy;
}
static void icon(SDL_Renderer *r, int kind, int x0, int y0) {
    const SDL_Color under = BG_CHAT; /* icons are only used on the chat color */
    static const SDL_Color col[] = {{124,178,232,255},{255,110,110,255},{232,140,220,255},{70,220,170,255}};
    if (kind >= I_R2) {
        const char *t = kind == I_R2 ? "R2" : kind == I_L2 ? "L2" : kind == I_R1 ? "R1" : kind == I_L1 ? "L1" : "L1 R1";
        int w = text_w(FS, t) + 14;
        round_rect(r, x0, y0 + 3, w, 30, 9, BG_RAISE);
        text(r, FS, t, x0 + 7, y0 + 6, 0, TEXT);
        return;
    }
    if (S.swap && kind <= I_CIRCLE) kind = !kind;
    for (int py = 0; py < 36; py++) for (int px = 0; px < 36; px++) {
        float x = px + 0.5f - 18, y = py + 0.5f - 18;
        SDL_Color c = under;
        if (kind == I_OPTIONS) {
            c = mix(c, BG_RAISE, cover(SDL_sqrtf(x * x + y * y) - 17.5f));
            for (int k = -6; k <= 6; k += 6) c = mix(c, TEXT, cover(bar(x, y - k, 8, 1.5f)));
        } else if (kind >= I_UPDOWN) {
            c = mix(c, BG_RAISE, cover(SDL_sqrtf(x * x + y * y) - 17.5f));
            float along = SDL_fabsf(kind == I_UPDOWN ? y : x), across = SDL_fabsf(kind == I_UPDOWN ? x : y);
            float a = 4 - along, b = (across - (12 - along) * 0.9f) * 0.75f, e = along - 12; /* two arrows */
            c = mix(c, TEXT, cover(a > b ? (a > e ? a : e) : (b > e ? b : e)));
        } else {
            float len = SDL_sqrtf(x * x + y * y), d;
            c = mix(c, BG_RAISE, cover(len - 17.5f));
            if (kind == I_CROSS) {
                float a = seg(x, y, -6.5f, -6.5f, 6.5f, 6.5f), b = seg(x, y, -6.5f, 6.5f, 6.5f, -6.5f);
                d = a < b ? a : b;
            } else if (kind == I_CIRCLE) d = SDL_fabsf(len - 8.5f);
            else if (kind == I_SQUARE) d = SDL_fabsf(bar(x, y, 7.5f, 7.5f));
            else {
                d = seg(x, y, 0, -10, 9.5f, 6.5f);
                float b = seg(x, y, 9.5f, 6.5f, -9.5f, 6.5f), e = seg(x, y, -9.5f, 6.5f, 0, -10);
                if (b < d) d = b;
                if (e < d) d = e;
            }
            c = mix(c, col[kind], cover(d - 1.6f));
        }
        if (c.r != under.r || c.g != under.g || c.b != under.b) fill(r, x0 + px, y0 + py, 1, 1, c);
    }
}
/* Controller hints, right-aligned in the chat header. g_hint_x is where they start. */
static int hint_width(int k) { return k >= I_R2 ? text_w(FS, k == I_R2 ? "R2" : k == I_R1 ? "R1" : "L2") + 14 : 36; }
static void hints(SDL_Renderer *r) {
    struct { int icon; const char *label; } h[6]; int n = 0;
    #define H_(i, l) (h[n].icon = (i), h[n].label = (l), n++)
    if (g_focus == F_CHAT && g_view == V_FRIENDS) { H_(I_CROSS, "Open"); H_(I_LEFTRIGHT, "Tabs"); H_(I_SQUARE, "Refresh"); }
    else if (g_focus == F_CHAT && g_msg_sel >= 0) { H_(I_CROSS, "Actions"); H_(I_R2, "Reply"); H_(I_CIRCLE, "Back"); H_(I_L2, "Newest"); }
    else if (g_focus == F_CHAT) { H_(I_CROSS, "Type"); H_(I_UPDOWN, "Messages"); H_(I_R2, "Reply"); H_(I_SQUARE, "Refresh"); if (g_open_id[0]) H_(I_R1, "File"); }
    else if (g_focus == F_PEOPLE) { H_(I_CROSS, "Profile"); H_(I_CIRCLE, "Back"); }
    else { H_(I_CROSS, "Open"); H_(I_UPDOWN, "Move"); H_(I_LEFTRIGHT, "Column"); }
    H_(I_OPTIONS, "Settings");
    int x = W - 8;
    for (int i = n - 1; i >= 0; i--) {
        int iw = hint_width(h[i].icon);
        x -= iw + 6 + text_w(FS, h[i].label) + 14;
        icon(r, h[i].icon, x, TOP + 6);
        text(r, FS, h[i].label, x + iw + 6, TOP + 16, 0, DIM);
    }
    g_hint_x = x;
    #undef H_
}
/* minutes since 1970 (UTC) <-> calendar, without relying on the console's locale */
static long long to_min(int y, int m, int d, int hh, int mm) {
    y -= m <= 2;
    long long era = y / 400, yoe = y - era * 400;
    long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return ((era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468) * 24 + hh) * 60 + mm;
}
static void date_text(long long days, char *out, size_t n) {
    static const char *mon[] = {"January","February","March","April","May","June","July","August","September","October","November","December"};
    long long z = days + 719468, era = z / 146097, doe = z - era * 146097;
    long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1), m = (int)(mp < 10 ? mp + 3 : mp - 9);
    snprintf(out, n, "%d %s %lld", d, mon[(m - 1) % 12], yoe + era * 400 + (m <= 2));
}
static long long local_min(const Msg *m) { return m->when + S.tz * 60; }
static void clock_text(long long t, char *out, size_t n) {
    int h = (int)(t / 60 % 24), m = (int)(t % 60);
    if (S.h24) snprintf(out, n, "%02d:%02d", h, m);
    else snprintf(out, n, "%02d:%02d %s", h % 12 ? h % 12 : 12, m, h < 12 ? "am" : "pm");
}
static void draw_top(SDL_Renderer *r) {
    const char *t = g_shown ? g_guilds[g_shown - 1].name : "Direct Messages";
    fill(r, 0, 0, W, TOP, BG_RAIL);
    text(r, FS, t, (W - (text_w(FS, t) < 800 ? text_w(FS, t) : 800)) / 2, 8, 800, TEXT);
}
#include "social.h"
#include "files.h"
static const Channel *open_dm(void);
#include "call.h"
#include "menu.h"
static void draw_rail(SDL_Renderer *r) {
    fill(r, 0, TOP, RAIL, H - TOP, BG_RAIL);
    int vis = (BOXY - 8 - TOP - 22) / 52, first = g_rail > vis - 2 ? g_rail - (vis - 2) : 0;
    for (int i = first; i <= g_guild_count && i < first + vis; i++) {
        int y = TOP + 8 + (i - first) * 52 + (i && !first ? 10 : 0), cur = g_focus == F_RAIL && i == g_rail, open = i == g_shown;
        if (cur) focus_ring(r, 13, y - 1, 46, 46, 15, BG_RAIL);
        if (cur || open) round_rect(r, -4, y + (open ? 4 : 12), 8, open ? 36 : 20, 4, TEXT);
        if (!i) {
            SDL_Color ink = open ? RGB(255,255,255) : TEXT;
            round_rect(r, 14, y, 44, 44, 14, open ? ACCENT : BG_CHAT);
            text(r, FB, "DM", 36 - text_w(FB, "DM") / 2, y + 10, 0, ink);
            badge(r, incoming_count(), 54, y + 36);
            if (!first) fill(r, 20, y + 52, 32, 2, LINE);
        } else { Guild *g = &g_guilds[i - 1]; avatar(r, "icons", g->id, g->icon, g->name, 14, y, 44); }
    }
}
/* The name of the highlighted server, since icons alone are hard to tell apart. */
static void draw_rail_tip(SDL_Renderer *r) {
    if (g_focus != F_RAIL) return;
    int vis = (BOXY - 8 - TOP - 22) / 52, first = g_rail > vis - 2 ? g_rail - (vis - 2) : 0;
    int y = TOP + 8 + (g_rail - first) * 52 + (g_rail && !first ? 10 : 0);
    const char *name = g_rail ? g_guilds[g_rail - 1].name : "Direct Messages";
    int w = text_w(FB, name) + 28; if (w > 400) w = 400;
    box(r, RAIL + 10, y + 3, w, 38, 8, BG_INPUT);
    text(r, FB, name, RAIL + 24, y + 11, w - 28, TEXT);
}
static void draw_list(SDL_Renderer *r) {
    fill(r, RAIL, TOP, CHAT_X - RAIL, H - TOP, BG_SIDE);
    text(r, FB, g_shown ? g_guilds[g_shown - 1].name : "Direct Messages", RAIL + 16, TOP + 13, 268, TEXT);
    fill(r, RAIL, TOP + 48, CHAT_X - RAIL, 1, LINE);
    int rowh = g_shown ? 36 : 46, top = TOP + 58, end = BOXY - 8 - (CALL.on ? 124 : 0);
    static int tall[MAX_CHANNELS];
    Voice in_[12];
    for (int i = 0; i < g_channel_count; i++)
        tall[i] = rowh + (g_channels[i].voice ? 32 * voice_list(g_channels[i].id, in_, 12) : 0);
    int first = g_sel, used = 0; /* keep the selection about half way down */
    while (first > 0 && used + tall[first - 1] <= (end - top) / 2) used += tall[--first];
    for (int i = first, y = top; i < g_channel_count && y + rowh <= end; y += tall[i], i++) {
        Channel *c = &g_channels[i];
        if (c->category == 1) { text(r, FS, c->name, RAIL + 16, y + 13, 270, DIM); continue; }
        int open = c->category == 2 ? g_view == V_FRIENDS : g_view == V_CHAT && !strcmp(c->id, g_open_id);
        int cur = g_focus == F_LIST && i == g_sel;
        if (cur) focus_ring(r, RAIL + 11, y + 3, 278, rowh - 6, 8, BG_RAISE);
        else if (open) round_rect(r, RAIL + 8, y + 1, 284, rowh - 2, 8, BG_RAISE);
        SDL_Color col = cur || open ? TEXT : DIM;
        if (g_shown && c->voice) {
            int in = voice_in(c->id, NULL, 0);
            for (int k = 0; k < 3; k++) round_rect(r, RAIL + 18 + k * 7, y + 14 - (k == 1) * 5, 4, 8 + (k == 1) * 10, 2, in ? ACCENT : DIM); /* sound bars */
            text(r, FB, c->name, RAIL + 46, y + 6, 200, col);
            int n = voice_list(c->id, in_, 12);
            for (int k = 0, yy = y + rowh; k < n && yy + 32 <= end; k++, yy += 32) {
                const Person *p = person_by_id(in_[k].user);
                const char *who = in_[k].name[0] ? in_[k].name : p ? p->name : "Someone";
                avatar(r, "avatars", in_[k].user, in_[k].avatar, who, RAIL + 46, yy + 4, 24);
                text(r, FS, who, RAIL + 78, yy + 8, 170, DIM);
                if (in_[k].deaf) glyph(r, G_HEADSET, CHAT_X - 32, yy + 16, DIM, 1);
                else if (in_[k].muted) glyph(r, G_MIC, CHAT_X - 32, yy + 16, DIM, 1);
            }
        }
        else if (g_shown) { text(r, FM, "#", RAIL + 18, y + 3, 0, DIM); text(r, FB, c->name, RAIL + 46, y + 6, 236, col); }
        else if (c->category == 2) {
            round_rect(r, RAIL + 27, y + 10, 14, 14, 7, col); /* a little person */
            round_rect(r, RAIL + 22, y + 25, 24, 13, 6, col);
            text(r, FB, c->name, RAIL + 62, y + 11, 180, col);
            badge(r, incoming_count(), CHAT_X - 34, y + rowh / 2);
        }
        else { avatar(r, "avatars", c->user, c->avatar, c->name, RAIL + 18, y + 7, 32); text(r, FB, c->name, RAIL + 62, y + 11, 220, col); }
    }
    const Load *l = &g_lists[g_shown].load;
    if (!g_lists[g_shown].n) {
        int y = top + (g_shown ? 8 : 56);
        if (l->state == L_FAILED) wrap(r, l->why, RAIL + 16, y, CHAT_X - RAIL - 32, 4);
        else text(r, F, l->state == L_OK ? "No channels." : "Loading...", RAIL + 16, y, 260, DIM);
    }
    if (CALL.on) draw_call_panel(r);
}
/* Your name box spans the server column and the channel list, like Discord. */
static void draw_user(SDL_Renderer *r) {
    fill(r, 0, BOXY - 8, CHAT_X, 1, LINE);
    fill(r, 0, BOXY - 7, RAIL, H - BOXY + 7, BG_RAIL);
    fill(r, RAIL, BOXY - 7, CHAT_X - RAIL, H - BOXY + 7, BG_SIDE);
    box(r, 8, BOXY, CHAT_X - 16, BOXH, 10, BG_INPUT);
    avatar(r, "avatars", g_me_id, g_me_avatar, g_me_name, 18, BOXY + 8, 40);
    text(r, FB, g_me_name, 68, BOXY + 7, 240, TEXT);
    text(r, FS, g_me_username, 68, BOXY + 31, 240, DIM);
    for (int k = -6; k <= 6; k += 6) round_rect(r, CHAT_X - 44, BOXY + 27 + k, 18, 3, 1, DIM); /* Options = settings */
}
/* Draws (r set) or measures one message; returns its height. */
static int message(SDL_Renderer *r, int i, int y, int right) {
    Msg *m = &g_msgs[i], *p = i ? &g_msgs[i - 1] : NULL;
    if (!r && m->height) return m->height;
    const int x = CHAT_X + 16, tx = CHAT_X + 72, tw = right - tx - 40;
    int newday = !p || local_min(p) / 1440 != local_min(m) / 1440;
    int head = newday || m->reply[0] || strcmp(p->uid, m->uid) || m->when - p->when > 7;
    int h = 0;
    if (newday) {
        if (r) {
            char d[48]; date_text(local_min(m) / 1440, d, sizeof d);
            int w = text_w(FS, d), mid = (CHAT_X + right) / 2;
            fill(r, x, y + 22, mid - w / 2 - 12 - x, 1, LINE);
            fill(r, mid + w / 2 + 12, y + 22, right - 16 - mid - w / 2 - 12, 1, LINE);
            text(r, FS, d, mid - w / 2, y + 13, 0, DIM);
        }
        h += 40;
    }
    if (head) h += 16;
    if (m->reply[0]) {
        if (r) { fill(r, x + 20, y + h + 11, 30, 2, LINE); fill(r, x + 20, y + h + 11, 2, 12, LINE); text(r, FS, m->reply, tx, y + h + 2, tw, DIM); }
        h += 24;
    }
    if (head) {
        if (r) {
            char when[16]; clock_text(local_min(m), when, sizeof when);
            avatar(r, "avatars", m->uid, m->avatar, m->author, x, y + h + 4, 40);
            text(r, FB, m->author, tx, y + h, tw - 140, TEXT);
            int aw = text_w(FB, m->author); if (aw > tw - 140) aw = tw - 140;
            text(r, FS, when, tx + aw + 10, y + h + 4, 0, DIM);
        }
        h += g_lh;
    }
    if (m->text[0] || !m->npics) h += wrap(r, m->text, tx, y + h, tw, 200) * g_lh + 2;
    for (int k = 0, col = 0, row = 0; k < m->npics; k++) {
        Pic *q = &m->pic[k];
        if (r) picture(r, q, tx + col * 268, y + h + 4);
        if (q->h > row) row = q->h;
        if (++col == 2 || k == m->npics - 1) { h += row + 8; col = row = 0; }
    }
    if (m->etitle[0]) {
        int ew = tw < 520 ? tw : 520;
        int lines = m->edesc[0] ? wrap(NULL, m->edesc, 0, 0, ew - 32, 3) : 0;
        int eh = 36 + g_lh + lines * g_lh + 14;
        if (r) {
            box(r, tx, y + h + 4, ew, eh, 6, BG_SIDE);
            fill(r, tx + 1, y + h + 8, 3, eh - 8, BG_RAISE);
            text(r, FS, m->eprov, tx + 16, y + h + 14, ew - 32, DIM);
            text(r, FB, m->etitle, tx + 16, y + h + 38, ew - 32, ACCENT);
            if (lines) wrap(r, m->edesc, tx + 16, y + h + 40 + g_lh, ew - 32, 3);
        }
        h += eh + 8;
    }
    m->height = h;
    return h;
}
static const Channel *open_dm(void) {
    if (g_open_guild[0]) return NULL;
    const List *l = &g_lists[0];
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->ch[i].id, g_open_id)) return l->ch[i].user[0] ? &l->ch[i] : NULL;
    return NULL;
}
/* Server channels and group chats have the people panel. */
#define PEOPLE_W 250
static int has_people(void) { return g_view == V_CHAT && g_open_id[0] && (g_open_guild[0] || g_open_group); }
static void draw_chat(SDL_Renderer *r) {
    const Channel *dm = open_dm();
    const int right = has_people() ? W - PEOPLE_W : W, top = TOP + 49 + CALL_H;
    int waiting = 0;
    for (int k = 0; k < MAX_PENDING; k++) waiting += g_pending[k].used && !strcmp(g_pending[k].channel, g_open_id);
    const int bottom = BOXY - 8 - waiting * (g_lh + 4);
    fill(r, CHAT_X, TOP, W - CHAT_X, H - TOP, BG_CHAT);
    int total = 0, welcome = g_open_id[0] && !g_has_older && g_chat.state == L_OK ? (dm ? 240 : 180) : 0;
    int more = g_has_older ? 40 : 0; /* note above the oldest loaded message */
    for (int i = 0; i < g_msg_count; i++) total += message(NULL, i, 0, right);
    g_maxscroll = total + welcome + more - (bottom - top);
    if (g_maxscroll < 0) g_maxscroll = 0;
    g_scroll = clampi(g_scroll, 0, g_maxscroll);
    if (g_msg_sel >= g_msg_count) g_msg_sel = g_msg_count - 1;
    if (g_msg_sel >= 0) { /* keep the selection on screen */
        int below = 0, view = bottom - top;
        for (int i = g_msg_count - 1; i > g_msg_sel; i--) below += message(NULL, i, 0, right);
        int lo = below + message(NULL, g_msg_sel, 0, right) - view;
        if (g_scroll > below) g_scroll = below;
        if (g_scroll < lo) g_scroll = lo;
        if (g_msg_sel == 0) g_scroll = g_maxscroll;
    }
    int y = bottom + g_scroll;
    for (int i = g_msg_count - 1; i >= 0 && y > top; i--) {
        int h = message(NULL, i, 0, right);
        y -= h;
        if (y >= bottom) continue;
        if (g_msgs[i].pings) { /* mentions you: Discord's yellow stripe */
            SDL_Color gold = RGB(240,178,50);
            fill(r, CHAT_X, y + 4, right - CHAT_X, h - 2, mix(BG_CHAT, gold, .10f));
            fill(r, CHAT_X, y + 4, 3, h - 2, gold);
        }
        if (i == g_msg_sel && g_focus == F_CHAT) focus_ring(r, CHAT_X + 8, y + 5, right - CHAT_X - 16, h - 4, 8,
                                                            g_msgs[i].pings ? mix(BG_RAISE, RGB(240,178,50), .10f) : BG_RAISE);
        message(r, i, y, right);
    }
    if (more && y > top) {
        const char *note = g_older_busy ? "Loading older messages..." : g_msg_count < MAX_MSGS ? "Press Up for older messages"
                         : "That's as far back as it goes. Square returns to the latest.";
        text(r, FS, note, (CHAT_X + right) / 2 - text_w(FS, note) / 2, y - 28, 0, DIM);
    }
    if (welcome && y > top) {
        char line[240];
        const int x = CHAT_X + 16, w = right - CHAT_X - 40;
        if (dm) {
            avatar(r, "avatars", dm->user, dm->avatar, dm->name, x, y - 224, 80);
            text(r, FH, dm->name, x, y - 134, w, TEXT);
            text(r, FM, dm->username, x, y - 88, w, TEXT);
            snprintf(line, sizeof line, "This is the beginning of your direct message history with %s.", dm->name);
            text(r, F, line, x, y - 44, w, DIM);
        } else {
            const char *mark = g_open_guild[0] ? "#" : "@";
            round_rect(r, x, y - 168, 68, 68, 34, BG_RAISE);
            text(r, FH, mark, x + 34 - text_w(FH, mark) / 2, y - 154, 0, TEXT);
            snprintf(line, sizeof line, g_open_guild[0] ? "Welcome to %s!" : "%s", g_open_name);
            text(r, FH, line, x, y - 88, w, TEXT);
            snprintf(line, sizeof line, "This is the start of %s%s.", g_open_guild[0] ? "the " : "your conversation with ", g_open_name);
            text(r, F, line, x, y - 40, w, DIM);
        }
    }
    if (g_open_id[0] && !g_msg_count && g_chat.state != L_OK) {
        const char *s = g_chat.state == L_FAILED ? g_chat.why : "Loading messages...";
        text(r, F, s, (CHAT_X + right) / 2 - text_w(F, s) / 2, (top + bottom) / 2, right - CHAT_X - 40, DIM);
    }
    /* messages on their way out */
    fill(r, CHAT_X, bottom, right - CHAT_X, H - bottom, BG_CHAT);
    for (int k = 0, row = 0; k < MAX_PENDING; k++) {
        if (!g_pending[k].used || strcmp(g_pending[k].channel, g_open_id)) continue;
        char plain[400]; strip_marks(g_pending[k].shown, plain, sizeof plain);
        for (char *q = plain; *q; q++) if (*q == '\n') *q = ' ';
        int py = bottom + row++ * (g_lh + 4);
        text(r, FS, "Sending...", CHAT_X + 16, py + 5, 0, DIM);
        text(r, F, plain, CHAT_X + 100, py + 2, right - CHAT_X - 120, DIM);
    }
    /* header */
    fill(r, CHAT_X, TOP, W - CHAT_X, 48, BG_CHAT);
    fill(r, CHAT_X, TOP + 48, W - CHAT_X, 1, LINE);
    hints(r);
    if (can_call()) { /* call icons, left of the button hints */
        g_hint_x -= 128;
        icon(r, I_L1, g_hint_x, TOP + 6);
        glyph(r, G_PHONE, g_hint_x + 60, TOP + 24, TEXT, 0);
        if (!g_open_guild[0]) glyph(r, G_VIDEO, g_hint_x + 100, TOP + 24, DIM, 1); /* no video */
    }
    if (CALL_H) draw_call(r, CHAT_X, right);
    int room = g_hint_x - CHAT_X - 72;
    if (dm) { avatar(r, "avatars", dm->user, dm->avatar, dm->name, CHAT_X + 16, TOP + 11, 26); text(r, FB, dm->name, CHAT_X + 52, TOP + 13, room, TEXT); }
    else if (g_open_id[0]) { text(r, FM, g_open_guild[0] ? "#" : "@", CHAT_X + 18, TOP + 10, 0, DIM); text(r, FB, g_open_name + 1, CHAT_X + 46, TOP + 13, room, TEXT); }
    else text(r, FB, "Pick a channel", CHAT_X + 16, TOP + 13, room, TEXT);
    /* message box */
    if (g_focus == F_CHAT && g_msg_sel < 0 && !CALL.focus) focus_ring(r, CHAT_X + 11, BOXY + 1, right - CHAT_X - 22, BOXH - 2, 10, BG_INPUT);
    else box(r, CHAT_X + 8, BOXY, right - CHAT_X - 16, BOXH, 10, BG_INPUT);
    round_rect(r, CHAT_X + 24, BOXY + 16, 24, 24, 12, DIM); /* the + circle */
    fill(r, CHAT_X + 30, BOXY + 27, 12, 2, BG_INPUT);
    fill(r, CHAT_X + 35, BOXY + 22, 2, 12, BG_INPUT);
    char hint_[220] = "Choose a channel to start chatting";
    if (g_open_id[0]) snprintf(hint_, sizeof hint_, "Message %s", g_open_name);
    if (g_reply_id[0]) snprintf(hint_, sizeof hint_, "Replying to %s  (Back cancels)", g_reply_name);
    text(r, F, g_draft[0] ? g_draft : hint_, CHAT_X + 64, BOXY + 16, right - CHAT_X - 92, g_draft[0] ? TEXT : DIM);
    char who[600], in_voice[640] = "";
    if (voice_in(g_open_id, who, sizeof who)) snprintf(in_voice, sizeof in_voice, "In voice: %s", who);
    if (in_voice[0]) text(r, FS, in_voice, CHAT_X + 20, TOP + 54, right - CHAT_X - 40, ACCENT);
    const char *banner = g_error[0] ? g_error : g_chat.state == L_FAILED && g_msg_count ? "Connection trouble. Showing what was loaded, retrying..." : "";
    if (banner[0]) {
        int w = text_w(FS, banner) + 24; if (w > right - CHAT_X - 32) w = right - CHAT_X - 32;
        box(r, CHAT_X + 16, BOXY - 36, w, 30, 8, BG_SIDE);
        text(r, FS, banner, CHAT_X + 28, BOXY - 30, w - 24, ERR);
    }
    if (has_people()) { here_build(); draw_people(r, right); }
}

/* ------------------------- on-screen keyboard ---------------------------- */
/* One keyboard, three uses: a message, a theme name, or a hex color. */
enum { T_MESSAGE, T_THEME_NAME, T_HEX, T_FRIEND };
static int g_type_for = T_MESSAGE;
static char g_field[64];
static void ask(int what, const char *title, const char *initial) {
    g_type_for = what;
    if (what != T_MESSAGE) snprintf(g_field, sizeof g_field, "%s", initial);
#ifdef __PROSPERO__
    int rc = ime_open(title, what == T_MESSAGE ? g_draft : g_field);
    if (rc) snprintf(g_error, sizeof g_error, "PS5 keyboard failed to open (0x%08x).", (unsigned)rc);
    else g_typing = 1;
#else
    (void)title; g_typing = 1; SDL_StartTextInput(); /* desktop testing */
#endif
}

/* ------------------------------ theme editor ----------------------------- */
/* Rows: 0 = name, 1..THEME_SLOTS = colors, then Save and Delete. */
#define ROW_SAVE (THEME_SLOTS + 1)
#define ROW_DEL  (THEME_SLOTS + 2)
static struct {
    int open, row, picking, slider, is_new, confirm_del;
    float h, s, v;              /* color being picked */
    NamedTheme t;               /* theme being edited */
    char old_path[512], msg[120];
} ED;

static SDL_Color hsv_rgb(float h, float s, float v) {
    float c = v * s, hp = h / 60.0f, x = c * (1 - SDL_fabsf(SDL_fmodf(hp, 2) - 1)), m = v - c, r = 0, g = 0, b = 0;
    switch ((int)hp % 6) {
    case 0: r = c; g = x; break;  case 1: r = x; g = c; break;  case 2: g = c; b = x; break;
    case 3: g = x; b = c; break;  case 4: r = x; b = c; break;  default: r = c; b = x; break;
    }
    return RGB((Uint8)((r + m) * 255 + .5f), (Uint8)((g + m) * 255 + .5f), (Uint8)((b + m) * 255 + .5f));
}
static void rgb_hsv(SDL_Color c, float *h, float *s, float *v) {
    float r = c.r / 255.0f, g = c.g / 255.0f, b = c.b / 255.0f;
    float mx = SDL_max(r, SDL_max(g, b)), mn = SDL_min(r, SDL_min(g, b)), d = mx - mn;
    *v = mx; *s = mx > 0 ? d / mx : 0;
    if (d <= 0) *h = 0;
    else if (mx == r) *h = 60 * SDL_fmodf((g - b) / d + 6, 6);
    else if (mx == g) *h = 60 * ((b - r) / d + 2);
    else *h = 60 * ((r - g) / d + 4);
}
static SDL_Color *ed_color(void) { return (SDL_Color *)&ED.t.c + ED.row - 1; }

/* Keeps names safe to use as file names, and unique. */
static int name_taken(const char *name) {
    for (int i = 0; i < g_theme_count; i++)
        if (!strcasecmp(g_themes[i].name, name) && (ED.is_new || strcmp(g_themes[i].path, ED.old_path))) return 1;
    return 0;
}
static void clean_name(const char *in, char *out, size_t n) {
    size_t o = 0;
    for (; *in && o + 1 < n && o < 24; in++)
        if (SDL_isalnum((unsigned char)*in) || *in == '-' || *in == '_' || (*in == ' ' && o)) out[o++] = *in;
    while (o && out[o - 1] == ' ') o--;
    out[o] = 0;
}
static void ed_start(int is_new) {
    int i = theme_index();
    if (is_new && g_theme_count >= MAX_THEMES) { snprintf(g_error, sizeof g_error, "Theme list is full."); return; }
    if (!is_new && i < BUILTIN_THEMES) return;
    memset(&ED, 0, sizeof ED);
    ED.open = 1; ED.is_new = is_new; ED.t = g_themes[i];
    if (is_new) {
        ED.t.path[0] = 0;
        for (int k = 1; ; k++) { snprintf(ED.t.name, sizeof ED.t.name, "My theme %d", k); if (!name_taken(ED.t.name)) break; }
    } else snprintf(ED.old_path, sizeof ED.old_path, "%s", ED.t.path);
}
static void ed_close(const char *select) {
    ED.open = 0;
    themes_load();
    if (select) snprintf(S.theme, sizeof S.theme, "%s", select);
    theme_apply(theme_index());
}
static void ed_save(void) {
    if (name_taken(ED.t.name)) { snprintf(ED.msg, sizeof ED.msg, "That name is already used. Pick another."); return; }
    if (!theme_save(&ED.t)) { snprintf(ED.msg, sizeof ED.msg, "Couldn't save the theme file."); return; }
    if (ED.old_path[0] && strcmp(ED.old_path, ED.t.path)) unlink(ED.old_path); /* renamed */
    ed_close(ED.t.name);
    settings_save();
}
static void ed_typed(int what, const char *s) {
    if (what == T_THEME_NAME) {
        char n[40]; clean_name(s, n, sizeof n);
        if (n[0]) { snprintf(ED.t.name, sizeof ED.t.name, "%s", n); ED.msg[0] = 0; }
    } else if (what == T_HEX) {
        if (*s == '#') s++;
        unsigned v;
        if (strlen(s) != 6 || strspn(s, "0123456789abcdefABCDEF") != 6 || sscanf(s, "%x", &v) != 1) {
            snprintf(ED.msg, sizeof ED.msg, "A hex color looks like #1a2b3c."); return;
        }
        *ed_color() = RGB((Uint8)(v >> 16), (Uint8)(v >> 8), (Uint8)v);
        rgb_hsv(*ed_color(), &ED.h, &ED.s, &ED.v);
        ED.msg[0] = 0;
    }
}
/* dir is -1 or +1; big uses larger steps (L1 / R1). */
static void ed_adjust(int dir, int big) {
    if (ED.slider == 0) ED.h = SDL_fmodf(ED.h + dir * (big ? 30 : 4) + 360, 360);
    else {
        float *p = ED.slider == 1 ? &ED.s : &ED.v;
        *p += dir * (big ? .10f : .02f);
        *p = *p < 0 ? 0 : *p > 1 ? 1 : *p;
    }
    *ed_color() = hsv_rgb(ED.h, ED.s, ED.v);
}
static void ed_move(int dx, int dy) {
    if (ED.picking) {
        ED.slider = clampi(ED.slider + dy, 0, 2);
        if (dx) ed_adjust(dx, 0);
        return;
    }
    int last = ED.is_new ? ROW_SAVE : ROW_DEL;
    ED.row = clampi(ED.row + dy, 0, last);
    ED.confirm_del = 0; ED.msg[0] = 0;
}
static void ed_press(int b) {
    if (ED.picking) {
        if (b == SDL_CONTROLLER_BUTTON_A || b == SDL_CONTROLLER_BUTTON_B) ED.picking = 0;
        else if (b == SDL_CONTROLLER_BUTTON_X) {
            char hex[8]; SDL_Color c = *ed_color();
            snprintf(hex, sizeof hex, "#%02x%02x%02x", c.r, c.g, c.b);
            ask(T_HEX, "Hex color", hex);
        }
        else if (b == SDL_CONTROLLER_BUTTON_LEFTSHOULDER) ed_adjust(-1, 1);
        else if (b == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) ed_adjust(1, 1);
        return;
    }
    if (b == SDL_CONTROLLER_BUTTON_B) ed_close(NULL);
    else if (b == SDL_CONTROLLER_BUTTON_START) ed_save();
    else if (b == SDL_CONTROLLER_BUTTON_A) {
        if (ED.row == 0) ask(T_THEME_NAME, "Theme name", ED.t.name);
        else if (ED.row <= THEME_SLOTS) { ED.picking = 1; ED.slider = 0; rgb_hsv(*ed_color(), &ED.h, &ED.s, &ED.v); }
        else if (ED.row == ROW_SAVE) ed_save();
        else if (!ED.confirm_del) ED.confirm_del = 1;
        else { unlink(ED.old_path); ed_close("Dark"); settings_save(); }
    }
}

/* -------------------------------- settings ------------------------------- */
/* To add a setting: add an id, list it in PAGES, then give it a label and help
 * text in ITEM, a value in item_value() and an action in change(). */
enum { O_THEME, O_NEWTHEME, O_EDITTHEME, O_SIZE, O_PICS, O_CLOCK, O_TZ, O_CONFIRM, O_STICK, O_SPEED, O_RUMBLE, O_AUTOUP, O_CHECK, O_LOGOUT };
static const struct { const char *label, *help; } ITEM[] = {
    {"Theme", "Press left or right to switch."},
    {"New theme", "Make your own colors, starting from the current theme."},
    {"Edit theme", "Change or delete one of your own themes."},
    {"Text size", "Size of names and messages."},
    {"Profile pictures", "Off shows colored initials instead."},
    {"Clock", "How message times are shown."}, {"Time zone", "Hours ahead of or behind UTC."},
    {"Confirm button", "Which button opens and selects."}, {"Stick sensitivity", "How far the stick must move."},
    {"Scroll speed", "Speed when a direction is held."}, {"Vibration", "Short buzz on button presses."},
    {"Check on start", "Look for a new release when PadChat opens."}, {"Check for updates", "Ask GitHub right now."},
    {"Log out", "Removes the saved token and closes PadChat."}};
#define PAGE_COUNT 5
static const struct { const char *name; int n, item[5]; } PAGES[PAGE_COUNT] = {
    {"My Account", 1, {O_LOGOUT}},
    {"Appearance", 5, {O_THEME, O_NEWTHEME, O_EDITTHEME, O_SIZE, O_PICS}},
    {"Date & Time", 2, {O_CLOCK, O_TZ}},
    {"Controller", 4, {O_CONFIRM, O_STICK, O_SPEED, O_RUMBLE}},
    {"Updates", 2, {O_AUTOUP, O_CHECK}}};
static void item_value(int id, char *v, size_t n) {
    static const char *size[] = {"Small", "Normal", "Large"}, *lv[] = {"Low", "Normal", "High"}, *sp[] = {"Slow", "Normal", "Fast"};
    static const char *up[] = {"Check now", "Checking...", "Update found", "Up to date", "Check failed", "Downloading...", "Downloaded", "Download failed"};
    const char *s = "";
    switch (id) {
    case O_NEWTHEME: s = "Create"; break;
    case O_EDITTHEME: s = theme_index() < BUILTIN_THEMES ? "Built-in" : "Edit"; break;
    case O_SIZE: s = size[S.size]; break;
    case O_CLOCK: s = S.h24 ? "24 hour" : "12 hour"; break;
    case O_TZ: snprintf(v, n, "UTC%+d", S.tz); return;
    case O_CONFIRM: s = S.swap ? "Circle" : "Cross"; break;
    case O_STICK: s = lv[S.stick]; break;
    case O_SPEED: s = sp[S.speed]; break;
    case O_CHECK: s = up[atomic_load(&g_up)]; break;
    case O_LOGOUT: s = "Log out"; break;
    }
    snprintf(v, n, "%s", s);
}
/* -1 if the setting isn't an on/off switch. */
static int switch_value(int id) {
    return id == O_PICS ? S.pics : id == O_RUMBLE ? S.rumble : id == O_AUTOUP ? S.updates : -1;
}

/* A small mock of the app drawn with the colors in TH, using all ten slots. */
static void draw_preview(SDL_Renderer *r, int x, int y, int w, int h) {
    round_rect(r, x - 2, y - 2, w + 4, h + 4, 14, LINE);
    round_rect(r, x, y, w, h, 12, BG_CHAT);
    round_rect(r, x, y, 250, h, 12, BG_SIDE);
    fill(r, x + 60, y, 190, h, BG_SIDE);
    round_rect(r, x, y, 62, h, 12, BG_RAIL);
    fill(r, x + 30, y, 32, h, BG_RAIL);
    fill(r, x + 62, y, 1, h, LINE);
    fill(r, x + 250, y, 1, h, LINE);
    for (int i = 0; i < 3; i++) round_rect(r, x + 11, y + 14 + i * 50, 40, 40, i ? 20 : 13, i ? BG_RAISE : ACCENT);
    text(r, FS, "# welcome", x + 78, y + 18, 160, DIM);
    round_rect(r, x + 70, y + 46, 172, 32, 8, BG_RAISE);
    round_rect(r, x + 70, y + 52, 4, 20, 2, ACCENT);
    text(r, FS, "# general", x + 82, y + 52, 150, TEXT);
    text(r, FS, "# off-topic", x + 78, y + 90, 160, DIM);
    round_rect(r, x + 270, y + 18, 36, 36, 18, ACCENT);
    text(r, FB, g_me_name, x + 320, y + 16, 200, TEXT);
    int nw_ = text_w(FB, g_me_name); text(r, FS, "01:40 pm", x + 328 + (nw_ < 200 ? nw_ : 200), y + 20, 0, DIM);
    text(r, F, "This is how messages look.", x + 320, y + 44, w - 340, TEXT);
    text(r, F, "https://github.com", x + 320, y + 72, w - 340, mix(ACCENT, TEXT, .35f));
    text(r, FS, "Error messages look like this.", x + 270, y + h - 80, w - 290, ERR);
    round_rect(r, x + 262, y + h - 54, w - 274, 42, 10, BG_INPUT);
    text(r, F, "Message #general", x + 278, y + h - 45, w - 310, DIM);
}
/* Buttons and their meaning along the bottom of a full-screen page. */
static int hint(SDL_Renderer *r, int k, const char *label, int x, int y) {
    int iw = k == I_L1R1 ? text_w(FS, "L1 R1") + 14 : 36;
    icon(r, k, x, y);
    text(r, FS, label, x + iw + 6, y + 8, 0, DIM);
    return x + iw + 6 + text_w(FS, label) + 22;
}
static void slider(SDL_Renderer *r, int i, int x, int y, int w) {
    static const char *name[] = {"Hue", "Saturation", "Brightness"};
    float val = i == 0 ? ED.h / 360 : i == 1 ? ED.s : ED.v;
    int cur = ED.picking && ED.slider == i;
    text(r, FS, name[i], x, y, 0, cur ? TEXT : DIM);
    for (int k = 0; k < w; k += 4) {
        float t = (float)k / w;
        fill(r, x + k, y + 28, 4, 18, hsv_rgb(i == 0 ? t * 360 : ED.h, i == 0 ? 1 : i == 1 ? t : ED.s, i == 2 ? t : i == 0 ? 1 : ED.v));
    }
    int kx = x + (int)(val * w);
    round_rect(r, kx - (cur ? 9 : 6), y + (cur ? 19 : 23), cur ? 18 : 12, cur ? 36 : 28, 6, RGB(255,255,255));
}
static void draw_editor(SDL_Renderer *r) {
    Theme live = TH;
    TH = g_themes[0].c; /* the editor itself stays readable whatever you pick */
    fill(r, 0, 0, W, H, BG_CHAT);
    fill(r, 0, 0, 620, H, BG_SIDE);
    fill(r, 620, 0, 1, H, LINE);
    text(r, FH, ED.is_new ? "New theme" : "Edit theme", 60, 40, 0, TEXT);
    for (int i = 0; i <= (ED.is_new ? ROW_SAVE : ROW_DEL); i++) {
        int y = 104 + i * 66 + (i > THEME_SLOTS ? 14 : 0), cur = i == ED.row;
        if (i == ROW_SAVE) round_rect(r, 48, y, 524, 56, 10, cur ? ACCENT : BG_RAISE);
        else if (cur) round_rect(r, 48, y, 524, 58, 10, BG_RAISE);
        if (i == 0) {
            text(r, FS, "Name", 68, y + 6, 0, DIM);
            text(r, FB, ED.t.name, 68, y + 28, 480, TEXT);
        } else if (i <= THEME_SLOTS) {
            SDL_Color c = ((SDL_Color *)&ED.t.c)[i - 1];
            char hex[8]; snprintf(hex, sizeof hex, "#%02x%02x%02x", c.r, c.g, c.b);
            round_rect(r, 68, y + 9, 40, 40, 20, RGB(120,124,134));
            round_rect(r, 70, y + 11, 36, 36, 18, c);
            text(r, FB, THEME_LABELS[i - 1], 128, y + 16, 300, TEXT);
            text(r, FS, hex, 550 - text_w(FS, hex), y + 19, 0, DIM);
        } else {
            const char *t = i == ROW_SAVE ? "Save theme" : ED.confirm_del ? "Press again to delete" : "Delete theme";
            text(r, FB, t, 310 - text_w(FB, t) / 2, y + 15, 0, i == ROW_SAVE ? TEXT : ERR);
        }
    }
    text(r, FB, "Preview", 690, 56, 0, TEXT);
    Theme chrome = TH;
    TH = ED.t.c; draw_preview(r, 690, 104, 1160, 420); TH = chrome;
    if (ED.row >= 1 && ED.row <= THEME_SLOTS) {
        float h = ED.h, s = ED.s, v = ED.v;
        if (!ED.picking) rgb_hsv(*ed_color(), &ED.h, &ED.s, &ED.v);
        text(r, FM, THEME_LABELS[ED.row - 1], 690, 560, 0, TEXT);
        text(r, FS, ED.picking ? "Up/Down picks a slider, Left/Right changes it." : "Press the confirm button to change this color.", 690, 596, 0, DIM);
        round_rect(r, 1690, 640, 160, 214, 16, *ed_color());
        for (int i = 0; i < 3; i++) slider(r, i, 690, 640 + i * 76, 960);
        if (!ED.picking) { ED.h = h; ED.s = s; ED.v = v; }
    }
    if (ED.msg[0]) text(r, FS, ED.msg, 690, 910, 1160, ERR);
    int x = 690;
    if (ED.picking) {
        x = hint(r, I_LEFTRIGHT, "Adjust", x, H - 60);
        x = hint(r, I_L1R1, "Big steps", x, H - 60);
        x = hint(r, I_SQUARE, "Type hex code", x, H - 60);
        hint(r, I_CIRCLE, "Done", x, H - 60);
    } else {
        x = hint(r, I_CROSS, "Select", x, H - 60);
        x = hint(r, I_CIRCLE, "Cancel", x, H - 60);
        hint(r, I_OPTIONS, "Save", x, H - 60);
    }
    TH = live;
}
/* Row of theme circles, scrolled so the chosen one stays visible. */
static void theme_picker(SDL_Renderer *r, int x, int y) {
    const int vis = 12;
    int sel = theme_index(), first = clampi(sel - vis / 2, 0, g_theme_count > vis ? g_theme_count - vis : 0);
    for (int i = first; i < g_theme_count && i < first + vis; i++) {
        int cx = x + (i - first) * 84;
        Theme *t = &g_themes[i].c;
        if (i == sel) { round_rect(r, cx - 4, y - 4, 72, 72, 36, ACCENT); round_rect(r, cx - 1, y - 1, 66, 66, 33, BG_CHAT); }
        round_rect(r, cx + 1, y + 1, 62, 62, 31, DIM);
        round_rect(r, cx + 2, y + 2, 60, 60, 30, t->chat);
        round_rect(r, cx + 20, y + 20, 24, 24, 12, t->accent);
    }
    if (first) text(r, FB, "<", x - 30, y + 20, 0, DIM);
    if (first + vis < g_theme_count) text(r, FB, ">", x + vis * 84, y + 20, 0, DIM);
    text(r, FS, g_themes[sel].name, x, y + 78, 600, TEXT);
}
static void draw_settings(SDL_Renderer *r) {
    if (ED.open) { draw_editor(r); return; }
    const int side = 560, cx = 660, cw = 1040;
    fill(r, 0, 0, W, H, BG_CHAT);
    fill(r, 0, 0, side, H, BG_SIDE);
    fill(r, side, 0, 1, H, LINE);

    const int nx = 232, nw = 300;
    avatar(r, "avatars", g_me_id, g_me_avatar, g_me_name, nx + 8, 56, 56);
    text(r, FB, g_me_name, nx + 78, 60, nw - 82, TEXT);
    text(r, FS, g_me_username, nx + 78, 88, nw - 82, DIM);
    int y = 144;
    for (int i = 0; i < PAGE_COUNT; i++) {
        if (i < 2) {
            fill(r, nx + 8, y + 6, nw - 16, 1, LINE);
            text(r, FS, i ? "App Settings" : "User Settings", nx + 12, y + 22, 0, DIM);
            y += 52;
        }
        if (i == g_cat) round_rect(r, nx, y, nw, 46, 8, BG_RAISE);
        if (i == g_cat && !g_in_page) round_rect(r, nx, y + 11, 4, 24, 2, ACCENT);
        text(r, FB, PAGES[i].name, nx + 16, y + 11, 0, i == g_cat ? TEXT : DIM);
        y += 50;
    }
    fill(r, nx + 8, y + 10, nw - 16, 1, LINE);
    text(r, FS, "PadChat " APP_VERSION BUILD_LABEL, nx + 12, y + 28, 0, DIM);

    text(r, FH, PAGES[g_cat].name, cx, 56, 0, TEXT);
    fill(r, cx, 112, cw, 1, LINE);
    /* close button, top right */
    round_rect(r, 1782, 52, 48, 48, 24, DIM);
    round_rect(r, 1784, 54, 44, 44, 22, BG_CHAT);
    text(r, FM, "X", 1806 - text_w(FM, "X") / 2, 63, 0, DIM);
    text(r, FS, "Options", 1806 - text_w(FS, "Options") / 2, 108, 0, DIM);

    y = 130;
    if (PAGES[g_cat].item[0] == O_LOGOUT) { /* account card */
        round_rect(r, cx, y, cw, 180, 14, BG_SIDE);
        round_rect(r, cx, y, cw, 70, 14, ACCENT);
        fill(r, cx, y + 50, cw, 30, BG_SIDE);
        round_rect(r, cx + 24, y + 34, 108, 108, 54, BG_SIDE);
        avatar(r, "avatars", g_me_id, g_me_avatar, g_me_name, cx + 30, y + 40, 96);
        text(r, FM, g_me_name, cx + 152, y + 98, cw - 180, TEXT);
        text(r, F, g_me_username, cx + 152, y + 134, cw - 180, DIM);
        y += 204;
    }
    for (int i = 0; i < PAGES[g_cat].n; i++) {
        int id = PAGES[g_cat].item[i], cur = g_in_page && i == g_row, rowh = id == O_THEME ? 192 : 84;
        int off = id == O_EDITTHEME && theme_index() < BUILTIN_THEMES;
        if (cur) round_rect(r, cx - 16, y + 2, cw + 32, rowh - 4, 10, BG_RAISE);
        else fill(r, cx, y + rowh - 1, cw, 1, LINE);
        text(r, FB, ITEM[id].label, cx, y + 16, 0, id == O_LOGOUT ? ERR : off ? DIM : TEXT);
        text(r, FS, ITEM[id].help, cx, y + 48, 760, DIM);
        int right = cx + cw;
        if (id == O_THEME) theme_picker(r, cx + 6, y + 82);
        else if (switch_value(id) >= 0) {
            int on = switch_value(id);
            round_rect(r, right - 62, y + 26, 62, 34, 17, on ? ACCENT : RGB(114,118,128));
            round_rect(r, on ? right - 31 : right - 59, y + 29, 28, 28, 14, RGB(255,255,255));
        } else {
            char v[48]; item_value(id, v, sizeof v);
            int button = id == O_NEWTHEME || id == O_EDITTHEME || id == O_CHECK || id == O_LOGOUT;
            round_rect(r, right - 230, y + 19, 230, 46, 8, id == O_NEWTHEME ? ACCENT : id == O_LOGOUT ? ERR : BG_INPUT);
            text(r, FB, v, right - 115 - text_w(FB, v) / 2, y + 30, 200, id == O_NEWTHEME || id == O_LOGOUT ? RGB(255,255,255) : off ? DIM : TEXT);
            if (!button) {
                text(r, FB, "<", right - 214, y + 30, 0, DIM);
                text(r, FB, ">", right - 16 - text_w(FB, ">"), y + 30, 0, DIM);
            }
        }
        y += rowh;
    }
    if (g_cat == 1) {
        text(r, FS, "Preview", cx, y + 22, 0, DIM);
        draw_preview(r, cx, y + 52, cw, 236);
    }
    if (g_error[0]) text(r, FS, g_error, cx, H - 92, cw, ERR);
    int x = cx;
    x = hint(r, I_CROSS, "Select", x, H - 56);
    x = hint(r, I_LEFTRIGHT, "Change", x, H - 56);
    x = hint(r, I_CIRCLE, "Back", x, H - 56);
    hint(r, I_OPTIONS, "Save and close", x, H - 56);
}
static int popup_open(void) { int s = atomic_load(&g_up); return s == UP_AVAILABLE || s >= UP_DOWNLOADING; }
static void draw_popup(SDL_Renderer *r) {
    int s = atomic_load(&g_up);
    char line[220];
    box(r, 660, 410, 600, 250, 14, BG_SIDE);
    if (s == UP_AVAILABLE) {
        text(r, FM, "New update available. Install it now?", 688, 438, 550, TEXT);
        snprintf(line, sizeof line, "You have %s. The new release is %s.", APP_VERSION, up_tag);
        text(r, F, line, 688, 488, 550, DIM);
        for (int i = 0; i < 2; i++) {
            round_rect(r, 688 + i * 278, 574, 266, 56, 8, g_popup_sel == i ? ACCENT : BG_RAISE);
            const char *t = i ? "Later" : "Yes";
            text(r, FB, t, 821 + i * 278 - text_w(FB, t) / 2, 590, 0, TEXT);
        }
        return;
    }
    text(r, FM, s == UP_DOWNLOADING ? "Downloading update..." : s == UP_DONE ? "Update ready" : "Update failed", 688, 438, 550, TEXT);
    if (s == UP_DOWNLOADING) {
        snprintf(line, sizeof line, "%llu%%  Do not close PadChat.", up_size ? atomic_load(&up_got) * 100 / up_size : 0);
        text(r, F, line, 688, 490, 550, DIM);
    }
    if (s == UP_DL_FAILED) wrap(r, up_err, 688, 484, 550, 3);
    if (s == UP_DONE) {
        text(r, F, up_result == PC_UPDATE_RESTART ? "PadChat restarts in a moment." : "PadChat closes, then the helper installs it.", 688, 490, 550, DIM);
    }
    if (s == UP_DL_FAILED) { icon(r, I_CROSS, 688, 592); text(r, FS, "OK", 734, 600, 0, DIM); }
}
static void draw_qr(SDL_Renderer *r, const char *s, int x, int y, int px) {
    static uint8_t tmp[qrcodegen_BUFFER_LEN_MAX], qr[qrcodegen_BUFFER_LEN_MAX];
    if (!qrcodegen_encodeText(s, tmp, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN,
                              qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true)) return;
    int n = qrcodegen_getSize(qr);
    round_rect(r, x - 32, y - 32, n * px + 64, n * px + 64, 16, RGB(255,255,255));
    for (int j = 0; j < n; j++) for (int i = 0; i < n; i++)
        if (qrcodegen_getModule(qr, i, j)) fill(r, x + i * px, y + j * px, px, px, RGB(0,0,0));
}
static void render(SDL_Renderer *r) {
    fill(r, 0, 0, W, H, BG_CHAT);
    if (g_state == ST_LOGIN) {
        round_rect(r, 360, 160, 1200, 760, 24, BG_SIDE);
        text(r, FH, "Log in to PadChat", 440, 250, 0, TEXT);
        char url[128], status[160];
        pthread_mutex_lock(&g_qr_lock);
        COPY(url, g_qr_url); COPY(status, g_qr_status);
        pthread_mutex_unlock(&g_qr_lock);
        text(r, F, "In the Discord mobile app, open", 440, 340, 0, DIM);
        text(r, F, "Settings > Scan QR Code.", 440, 378, 0, DIM);
        wrap(r, status, 440, 450, 560, 4);
        text(r, F, "Or paste a token at (same Wi-Fi):", 440, 640, 0, DIM);
        text(r, F, g_login_url, 440, 680, 0, ACCENT);
        if (url[0] || atomic_load(&g_qr_dead)) {
            /* if Discord gave no code, the QR opens the token page instead */
            draw_qr(r, url[0] ? url : g_login_url, 1100, 330, 10);
            text(r, F, strstr(url, "/captcha") ? "CAPTCHA page" : url[0] ? "Discord login" : "Token page", 1100, 800, 0, DIM);
        } else { /* a spinner, so nobody scans the wrong code while waiting */
            int step = (int)(SDL_GetTicks() / 100 % 12);
            for (int i = 0; i < 12; i++) {
                float a = i * 6.2831853f / 12;
                int age = (step - i + 12) % 12;
                round_rect(r, 1270 + (int)(SDL_cosf(a) * 56), 500 + (int)(SDL_sinf(a) * 56), 18, 18, 9,
                           mix(ACCENT, BG_SIDE, age / 13.0f));
            }
        }
    } else {
        draw_top(r); draw_rail(r); draw_list(r); draw_user(r);
        if (g_view == V_FRIENDS) { draw_friends(r, CHAT_X, W); g_hint_x = W; }
        else draw_chat(r);
        fill(r, 0, TOP, W, 1, LINE); fill(r, RAIL, TOP, 1, BOXY - 8 - TOP, LINE); fill(r, CHAT_X, TOP, 1, H - TOP, LINE);
        if (g_view == V_FRIENDS) { hints(r); if (g_error[0]) text(r, FS, g_error, CHAT_X + 32, H - 40, 900, ERR); }
        draw_rail_tip(r);
        if (P.open) draw_card(r);
        if (g_menu) draw_settings(r);
        if (FP.open) draw_files(r);
        draw_transfer(r);
        if (popup_open()) draw_popup(r);
    }
    SDL_RenderPresent(r);
    static int shown;
    if (!shown) shown = sceSystemServiceHideSplashScreen() == 0;
}

/* ---------------------------------- input -------------------------------- */
static void start_typing(void) {
    if (g_open_id[0] && g_view == V_CHAT) ask(T_MESSAGE, g_open_name, "");
}
/* The keyboard was confirmed (desktop: Enter). */
static void typed_done(void) {
    if (g_type_for == T_MESSAGE) { if (g_draft[0] && g_open_id[0] && send_message(g_draft)) g_draft[0] = 0; }
    else if (g_type_for == T_FRIEND) { snprintf(g_friend_name, sizeof g_friend_name, "%s", g_field); g_friend_note[0] = 0; if (g_friend_name[0]) g_fsel = 1; }
    else ed_typed(g_type_for, g_field);
}
static void change(int id, int dir) {
    if (id == O_SIZE || id == O_TZ) for (int i = 0; i < g_msg_count; i++) g_msgs[i].height = 0;
    switch (id) {
    case O_THEME: theme_apply((theme_index() + g_theme_count + dir) % g_theme_count); break;
    case O_SIZE: S.size = (S.size + 3 + dir) % 3; load_fonts(); break;
    case O_PICS: S.pics = !S.pics; break;
    case O_CLOCK: S.h24 = !S.h24; break;
    case O_TZ: S.tz = clampi(S.tz + dir, -12, 14); break;
    case O_CONFIRM: S.swap = !S.swap; break;
    case O_STICK: S.stick = (S.stick + 3 + dir) % 3; break;
    case O_SPEED: S.speed = (S.speed + 3 + dir) % 3; break;
    case O_RUMBLE: S.rumble = !S.rumble; break;
    case O_AUTOUP: S.updates = !S.updates; break;
    }
}
static void close_chat(void) {
    cache_store();
    g_msg_gen++; g_refreshing = g_older_busy = 0;
    g_msg_count = 0; g_has_older = 0; g_scroll = 0; g_msg_sel = -1;
    memset(&g_chat, 0, sizeof g_chat);
}
static void open_chat(const Channel *c, const char *guild) {
    if (strcmp(g_open_id, c->id)) {
        close_chat();
        g_draft[0] = 0; g_reply_id[0] = 0; g_error[0] = 0; g_psel = 0;
        COPY(g_open_id, c->id);
        cache_restore(c->id);
        if (g_unsent.text[0] && !strcmp(g_unsent.channel, c->id)) {
            COPY(g_draft, g_unsent.text); COPY(g_reply_id, g_unsent.reply); g_unsent.text[0] = 0;
        }
    }
    COPY(g_open_guild, guild); g_open_group = c->group; g_open_voice = c->voice; CALL.focus = 0;
    snprintf(g_open_name, sizeof g_open_name, "%s%.120s", *guild ? "#" : "@", c->name);
    if (*guild) roles_fetch(guild);
    g_view = V_CHAT; g_focus = F_CHAT;
    fetch_latest();
}
static void open_server(int slot) {
    g_rail = slot;
    if (g_shown != slot) list_show(slot);
    if (g_lists[slot].load.state != L_LOADING) { if (g_lists[slot].load.state == L_FAILED) g_lists[slot].load.fails = 0; list_fetch(slot); }
    g_focus = F_LIST;
}
static void open_entry(void) {
    if (g_sel >= g_channel_count || g_channels[g_sel].category == 1) return;
    Channel c = g_channels[g_sel];
    if (c.category == 2) {
        g_view = V_FRIENDS; g_focus = F_CHAT; g_fsel = -1; g_ftab = incoming_count() ? FT_PENDING : FT_ALL;
        g_friend_note[0] = 0; g_error[0] = 0;
        rel_fetch();
    } else open_chat(&c, g_shown ? g_guilds[g_shown - 1].id : "");
}
/* Opens (or makes) the DM with someone. */
static void dm_done(Job *j) {
    if (!job_ok(j) || !j->json) { job_error(j, g_error, sizeof g_error); return; }
    Channel c;
    parse_channel(&c, j->json);
    List *l = &g_lists[0];
    int found = 0;
    for (int i = 0; i < l->n; i++) found |= !strcmp(l->ch[i].id, c.id);
    if (!found && l->n && l->n < MAX_CHANNELS) { /* newest first, under Friends */
        Channel *more = realloc(l->ch, (l->n + 1) * sizeof *more);
        if (more) { l->ch = more; memmove(more + 2, more + 1, (l->n - 1) * sizeof *more); more[1] = c; l->n++; }
    }
    g_error[0] = 0;
    g_rail = 0; list_show(0);
    for (int i = 0; i < g_channel_count; i++) if (!strcmp(g_channels[i].id, c.id)) g_sel = i;
    open_chat(&c, "");
}
static void message_user(const char *id) {
    Job *j = job_new("POST", dm_done, "/users/@me/channels");
    if (!j) return;
    char body[64]; snprintf(body, sizeof body, "{\"recipients\":[\"%s\"]}", id);
    j->body = strdup(body); j->resend = 1; /* asking twice gives the same DM */
    snprintf(g_error, sizeof g_error, "Opening conversation...");
    job_submit(j);
}
static void mention(const char *username) {
    if (!*username || !g_open_id[0]) return;
    size_t n = strlen(g_draft);
    snprintf(g_draft + n, sizeof g_draft - n, "%s@%s ", n && g_draft[n - 1] != ' ' ? " " : "", username);
    g_view = V_CHAT; g_focus = F_CHAT; g_msg_sel = -1; g_scroll = 0;
    start_typing();
}
static void reply(void) {
    if (!g_open_id[0] || !g_msg_count || g_view != V_CHAT) return;
    if (g_msg_sel < 0) g_msg_sel = g_msg_count - 1;
    COPY(g_reply_id, g_msgs[g_msg_sel].id); COPY(g_reply_name, g_msgs[g_msg_sel].author);
    g_focus = F_CHAT;
    start_typing();
}
static void card_press(int b) {
    if (b == SDL_CONTROLLER_BUTTON_B) { P.open = 0; return; }
    if (b != SDL_CONTROLLER_BUTTON_A) return;
    int a = P.act[P.sel];
    if (P.menu) {
        P.open = 0;
        if (g_msg_sel < 0 || g_msg_sel >= g_msg_count) return;
        Msg *m = &g_msgs[g_msg_sel];
        if (a == A_REPLY) reply();
        else if (a == A_PROFILE) profile_open(m->uid, m->author, m->username, m->avatar);
        else if (a == A_MENTION) mention(m->username);
        else if (a == A_NEWEST) { g_msg_sel = -1; g_scroll = 0; }
        else if (a == A_SAVE) save_files(m);
        return;
    }
    switch (a) {
    case A_MESSAGE: P.open = 0; message_user(P.id); break;
    case A_ADD: friend_request(P.username); break;
    case A_ACCEPT: friend_accept(P.id); break;
    case A_IGNORE: friend_remove(P.id, "Request ignored."); break;
    case A_CANCEL: friend_remove(P.id, "Request cancelled."); break;
    case A_REMOVE: if (!P.confirm) P.confirm = 1; else { P.confirm = 0; friend_remove(P.id, "Friend removed."); } break;
    case A_MENTION: P.open = 0; mention(P.username); break;
    default: P.open = 0; break;
    }
}
static void friends_move(int dx, int dy) {
    static int rows[MAX_RELATIONS];
    int n = g_ftab == FT_ADD ? 2 : friend_rows(rows);
    if (dx) {
        if (g_fsel >= 0) { if (dx < 0) g_focus = F_LIST; return; }
        if (dx < 0 && g_ftab == 0) g_focus = F_LIST;
        else { g_ftab = clampi(g_ftab + dx, 0, FT_COUNT - 1); g_friend_note[0] = 0; }
    } else g_fsel = clampi(g_fsel + dy, -1, n - 1);
}
static void friends_press(int b) {
    static int rows[MAX_RELATIONS];
    int n = friend_rows(rows);
    if (b == SDL_CONTROLLER_BUTTON_B) { if (g_fsel >= 0) g_fsel = -1; else g_focus = F_LIST; }
    else if (b == SDL_CONTROLLER_BUTTON_X) { g_rel_load.fails = 0; rel_fetch(); }
    else if (b != SDL_CONTROLLER_BUTTON_A) return;
    else if (g_fsel < 0) { if (g_ftab == FT_ADD || n) g_fsel = 0; }
    else if (g_ftab == FT_ADD) {
        if (g_fsel == 0 || !g_friend_name[0]) ask(T_FRIEND, "Username", g_friend_name);
        else friend_request(g_friend_name);
    } else if (g_fsel < n) {
        Relation *q = &g_rel[rows[g_fsel]];
        profile_open(q->id, q->name, q->username, q->avatar);
    }
}
static void move(int dx, int dy) {
    if (popup_open()) { if (dx) g_popup_sel = dx > 0; return; }
    if (g_menu) {
        if (ED.open) { ed_move(dx, dy); return; }
        g_error[0] = 0;
        if (!g_in_page) {
            g_cat = clampi(g_cat + dy, 0, PAGE_COUNT - 1);
            if (dx > 0) { g_in_page = 1; g_row = 0; }
        } else {
            g_row = clampi(g_row + dy, 0, PAGES[g_cat].n - 1);
            int id = PAGES[g_cat].item[g_row];
            if (dx && id != O_NEWTHEME && id != O_EDITTHEME) change(id, dx);
        }
        return;
    }
    if (FP.open) { if (dy) fp_move(dy); return; }
    if (P.open) { if (dy) { P.sel = clampi(P.sel + dy, 0, P.n - 1); P.confirm = 0; } return; }
    if (CALL.on && CALL.focus) { if (dx) CALL.sel = clampi(CALL.sel + dx, 0, CB_COUNT - 1); return; }
    if (g_focus == F_CHAT && g_view == V_FRIENDS) { friends_move(dx, dy); return; }
    if (dx) { /* left and right walk across the columns */
        if (g_focus == F_RAIL && dx > 0) { if (g_rail != g_shown) open_server(g_rail); else g_focus = F_LIST; }
        else if (g_focus == F_LIST) {
            if (dx < 0) { g_focus = F_RAIL; g_rail = g_shown; }
            else if (g_view == V_FRIENDS || g_open_id[0]) g_focus = F_CHAT;
        }
        else if (g_focus == F_CHAT) { if (dx < 0) g_focus = F_LIST; else if (has_people() && g_here_count) g_focus = F_PEOPLE; }
        else if (g_focus == F_PEOPLE && dx < 0) g_focus = F_CHAT;
        return;
    }
    if (g_focus == F_RAIL && g_rail + dy >= 0 && g_rail + dy <= g_guild_count) g_rail += dy;
    if (g_focus == F_PEOPLE) g_psel = clampi(g_psel + dy, 0, g_here_count - 1);
    if (g_focus == F_LIST) {
        int i = g_sel + dy;
        while (i >= 0 && i < g_channel_count && g_channels[i].category == 1) i += dy;
        if (i >= 0 && i < g_channel_count) g_sel = i;
    }
    if (g_focus == F_CHAT && g_msg_count) {
        if (g_msg_sel < 0) { if (dy < 0) g_msg_sel = g_msg_count - 1; }
        else if (g_msg_sel + dy >= g_msg_count) { g_msg_sel = -1; g_scroll = 0; }
        else if (g_msg_sel + dy >= 0) g_msg_sel += dy;
        else if (g_has_older) fetch_older();
    }
}
static void press(int b) {
    if (g_state == ST_LOGIN && b == SDL_CONTROLLER_BUTTON_A && atomic_exchange(&g_qr_dead, 0)) {
        qr_show("", "Getting a new QR code...");
        qr_start();
    }
    if (g_state != ST_APP) return;
    if (S.swap && (b == SDL_CONTROLLER_BUTTON_A || b == SDL_CONTROLLER_BUTTON_B))
        b = b == SDL_CONTROLLER_BUTTON_A ? SDL_CONTROLLER_BUTTON_B : SDL_CONTROLLER_BUTTON_A;
    if (popup_open()) {
        int s = atomic_load(&g_up);
        if (s == UP_AVAILABLE && b == SDL_CONTROLLER_BUTTON_A && !g_popup_sel) start_job(download_thread, UP_DOWNLOADING);
        else if (s != UP_DOWNLOADING && s != UP_DONE && (b == SDL_CONTROLLER_BUTTON_A || b == SDL_CONTROLLER_BUTTON_B)) atomic_store(&g_up, UP_IDLE);
        return;
    }
    if (g_menu) {
        if (ED.open) { ed_press(b); return; }
        if (b == SDL_CONTROLLER_BUTTON_START) { g_menu = 0; settings_save(); }
        else if (b == SDL_CONTROLLER_BUTTON_B) {
            if (g_in_page) g_in_page = 0;
            else { g_menu = 0; settings_save(); }
        } else if (b == SDL_CONTROLLER_BUTTON_A) {
            if (!g_in_page) { g_in_page = 1; g_row = 0; return; }
            int id = PAGES[g_cat].item[g_row];
            if (id == O_CHECK) { int u = atomic_load(&g_up); if (u != UP_CHECKING && u != UP_DOWNLOADING) { g_popup_sel = 0; start_job(check_thread, UP_CHECKING); } }
            else if (id == O_LOGOUT) { unlink(TOKEN_FILE); settings_save(); running = 0; }
            else if (id == O_NEWTHEME) ed_start(1);
            else if (id == O_EDITTHEME) ed_start(0);
            else change(id, 1);
        }
        return;
    }
    if (b == SDL_CONTROLLER_BUTTON_START) { P.open = 0; FP.open = 0; g_menu = 1; g_cat = 1; g_row = g_in_page = 0; g_error[0] = 0; themes_load(); theme_apply(theme_index()); return; }
    if (FP.open) { fp_press(b); return; }
    if (P.open) { card_press(b); return; }
    if (CALL.on && CALL.focus) { call_press(b); return; }
    if (b == SDL_CONTROLLER_BUTTON_LEFTSHOULDER) { call_l1(); return; }
    if (b == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER && g_view == V_CHAT && g_open_id[0]) { fp_open(); return; }
    if (g_focus == F_CHAT && g_view == V_FRIENDS) { friends_press(b); return; }
    if (b == SDL_CONTROLLER_BUTTON_A) {
        if (g_focus == F_RAIL) open_server(g_rail);
        else if (g_focus == F_LIST) open_entry();
        else if (g_focus == F_PEOPLE) { if (g_psel < g_here_count) { Here *h = &g_here[g_psel]; profile_open(h->id, h->name, h->username, h->avatar); } }
        else if (g_msg_sel >= 0) menu_open();
        else start_typing();
    } else if (b == SDL_CONTROLLER_BUTTON_B) {
        if (g_focus == F_CHAT && (g_msg_sel >= 0 || g_reply_id[0])) { g_msg_sel = -1; g_reply_id[0] = 0; g_scroll = 0; }
        else if (g_focus == F_PEOPLE) g_focus = F_CHAT;
        else if (g_focus > F_RAIL) g_focus--;
    }
    else if (b == SDL_CONTROLLER_BUTTON_Y) { g_reply_id[0] = 0; start_typing(); }
    else if (b == SDL_CONTROLLER_BUTTON_X) { /* retry or refresh whatever is there */
        g_error[0] = 0;
        g_me_load.state = g_me_load.state == L_FAILED ? L_NONE : g_me_load.state;
        g_guild_load.state = g_guild_load.state == L_FAILED ? L_NONE : g_guild_load.state;
        list_fetch(g_shown);
        if (g_open_id[0]) { g_msg_sel = -1; g_scroll = 0; g_chat.fails = 0; fetch_latest(); }
    }
}
/* Starts whatever is missing or due. Nothing here waits for the network. */
static void sync_tick(void) {
    if (g_state != ST_APP || g_rejected) return;
    if (load_due(&g_me_load)) {
        Job *j = job_new("GET", me_done, "/users/@me");
        if (j) { g_me_load.state = L_LOADING; job_submit(j); }
    }
    if (load_due(&g_guild_load)) {
        Job *j = job_new("GET", guilds_done, "/users/@me/guilds");
        if (j) { g_guild_load.state = L_LOADING; job_submit(j); }
    }
    if (load_due(&g_lists[g_shown].load)) list_fetch(g_shown);
    if (g_rel_load.state != L_LOADING && SDL_TICKS_PASSED(SDL_GetTicks(), g_rel_at)) rel_fetch();
    if (g_open_id[0] && g_view == V_CHAT && !g_refreshing && SDL_TICKS_PASSED(SDL_GetTicks(), g_refresh_at)) fetch_latest();
}
/* ---------------------------------- main --------------------------------- */
int main(void) {
    native_setup();
    SDL_SetHint(SDL_HINT_ENABLE_SCREEN_KEYBOARD, "0"); /* we open the PS5 one ourselves */
    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER);
    SDL_StopTextInput();
    TTF_Init();
    IMG_Init(IMG_INIT_PNG);
    curl_global_init(CURL_GLOBAL_DEFAULT);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1"); /* smooth scaled pictures */
    SDL_Window *win = SDL_CreateWindow("PadChat", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, W, H, SDL_WINDOW_SHOWN);
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, 0);
    settings_load();
    load_fonts();
    if (!ren || !F || !FS || !FB || !FM || !FH) { plog("init failed: window %d renderer %d fonts %d: %s", !!win, !!ren, F && FS && FB && FM && FH, SDL_GetError()); return 1; }
    plog("window, renderer and fonts ready");

    pthread_t img_thread[IMG_WORKERS], http_thread;
    for (int i = 0; i < IMG_WORKERS; i++) pthread_create(&img_thread[i], NULL, image_thread, NULL);
    net_start();

    FILE *tf = fopen(TOKEN_FILE, "r");
    if (tf) {
        if (fgets(g_token, sizeof g_token, tf)) g_token[strcspn(g_token, "\r\n")] = 0;
        fclose(tf);
    }
    static int port = 8090; /* 8080 is taken by the homebrew launcher (websrv) */
    if (!g_token[0]) {
        char ip[64] = "0.0.0.0";
        local_ip(ip, sizeof ip);
        snprintf(g_login_url, sizeof g_login_url, "http://%s:%d/", ip, port);
        pthread_create(&http_thread, NULL, http_server_thread, &port);
        qr_start();
    }

    SDL_GameController *pad = NULL;
    int need_home = g_token[0] != 0, saw_return = 0, held = 0;
    Uint32 repeat_at = 0;
    atomic_store(&g_dirty, 1);
    if (S.updates) start_job(check_thread, UP_CHECKING);
    while (running) {
        if (need_home || (g_state == ST_LOGIN && atomic_load(&g_got_token))) {
            need_home = 0; g_state = ST_APP; list_show(0); gw_start(); atomic_store(&g_dirty, 1);
        }
#ifdef __PROSPERO__
        /* poll before SDL_PollEvent, which also watches the dialog */
        if (g_typing) {
            static char typed[8192];
            int res = ime_poll(typed, sizeof typed, saw_return);
            if (res >= 0) {
                g_typing = 0; atomic_store(&g_dirty, 1);
                if (res == 1) {
                    if (g_type_for == T_MESSAGE) COPY(g_draft, typed); else COPY(g_field, typed);
                    typed_done();
                }
            }
        }
#endif
        saw_return = 0;
        (void)saw_return;
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            atomic_store(&g_dirty, 1);
            if (e.type == SDL_QUIT) running = 0;
            if (e.type == SDL_CONTROLLERDEVICEADDED) pad = SDL_GameControllerOpen(e.cdevice.which);
            if (e.type == SDL_CONTROLLERDEVICEREMOVED) {
                SDL_GameController *gone = SDL_GameControllerFromInstanceID(e.cdevice.which);
                if (gone == pad) pad = NULL;
                if (gone) SDL_GameControllerClose(gone);
            }
            if (g_typing) {
                if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_RETURN) {
#ifdef __PROSPERO__
                    saw_return = 1;
#else
                    g_typing = 0; SDL_StopTextInput(); typed_done();
                } else if (e.type == SDL_TEXTINPUT) {
                    char *to = g_type_for == T_MESSAGE ? g_draft : g_field;
                    size_t cap = g_type_for == T_MESSAGE ? sizeof g_draft : sizeof g_field;
                    if (strlen(to) + strlen(e.text.text) < cap) strcat(to, e.text.text);
#endif
                }
            } else if (e.type == SDL_CONTROLLERBUTTONDOWN) {
                if (S.rumble && pad) SDL_GameControllerRumble(pad, 0x2000, 0x2000, 30);
                press(e.cbutton.button);
            } else if (e.type == SDL_CONTROLLERAXISMOTION) {
                static int l2, r2;
                int on = e.caxis.value > 16000;
                if (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) {
                    if (on && !r2 && g_state == ST_APP && !g_menu && !popup_open() && !P.open && !FP.open) reply();
                    r2 = on;
                } else if (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) {
                    if (on && !l2 && !g_menu) { g_msg_sel = -1; g_scroll = 0; }
                    l2 = on;
                }
            }
        }
        if (pad && !g_typing && g_state == ST_APP) {
            #define BTN(b) SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_##b)
            int dz = S.stick == 0 ? 24000 : S.stick == 1 ? 16000 : 9000;
            int ax = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTX);
            int ay = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTY);
            /* one direction at a time: a slightly diagonal stick must not move two ways */
            if (abs(ax) >= abs(ay)) ay = 0; else ax = 0;
            int dx = BTN(DPAD_RIGHT) || ax > dz ? 1 : BTN(DPAD_LEFT) || ax < -dz ? -1 : 0;
            int dy = BTN(DPAD_DOWN) || ay > dz ? 1 : BTN(DPAD_UP) || ay < -dz ? -1 : 0;
            if (dx && dy) dx = 0;
            if (!dx && !dy) held = 0;
            else if (!held || SDL_GetTicks() >= repeat_at) {
                move(dx, dy);
                repeat_at = SDL_GetTicks() + (held ? (S.speed == 0 ? 170 : S.speed == 1 ? 110 : 60) : 350);
                held = 1; atomic_store(&g_dirty, 1);
            }
        }
        net_pump();
        transfer_tick();
        gw_tick();
        call_tick();
        menu_tick();
        sync_tick();
        if (g_state == ST_LOGIN && !atomic_load(&g_qr_dead)) atomic_store(&g_dirty, 1); /* spinner */
        static Uint32 updated_at;
        if (atomic_load(&g_up) == UP_DONE) {
            if (!updated_at) updated_at = SDL_GetTicks();
            else if (SDL_GetTicks() - updated_at > 4000) {
                settings_save();
                if (up_result == PC_UPDATE_RESTART && sceSystemServiceLoadExec("/app0/eboot.bin", NULL) == 0)
                    SDL_Delay(15000); /* the system ends this process */
                running = 0;
            }
        }
        if (atomic_exchange(&g_dirty, 0)) render(ren);
        SDL_Delay(16);
    }
    atomic_store(&g_quit, 1);
    /* transfers may still be running: ending the process closes them */
    IMG_Quit(); TTF_Quit(); SDL_Quit();
    plog("closed");
    return 0;
}
