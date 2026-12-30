/*
 * PadChat - unofficial homebrew Discord client for jailbroken PS5.
 * Uses a user token, which breaks Discord's Terms and can get the account
 * disabled. SDL2 + SDL2_ttf + SDL2_image + libcurl.
 */
#define _GNU_SOURCE
#include <SDL2/SDL.h>
#include <SDL2/SDL_image.h>
#include <SDL2/SDL_ttf.h>
#include <curl/curl.h>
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

#define TOKEN_FILE "padchat_token.txt"
#define CA_FILE    "assets/cacert.pem"
#define API_BASE   "https://discord.com/api/v10"
#define CDN        "https://cdn.discordapp.com"
#define W 1920
#define H 1080
#define RAIL 108
#define SIDE 390
#define CHAT_X (RAIL + SIDE)

#define RGB(r,g,b) ((SDL_Color){r, g, b, 255})
#define BG_RAIL  RGB(17,19,26)
#define BG_SIDE  RGB(26,29,39)
#define BG_CHAT  RGB(35,39,51)
#define BG_RAISE RGB(50,55,71)
#define ACCENT   RGB(0,112,209)
#define TEXT     RGB(232,235,242)
#define DIM      RGB(146,153,171)
#define ERR      RGB(240,100,100)

typedef struct { char id[24], name[128], icon[48]; } Guild;
typedef struct { char id[24], name[128], avatar[48], user[24]; int category, pos; unsigned long long last; } Channel;
typedef struct { char author[128], uid[24], avatar[48], day[12], clock[8], text[4096]; } Msg;

#define MAX_GUILDS 200
#define MAX_CHANNELS 500
#define MAX_MSGS 50
static Guild g_guilds[MAX_GUILDS];         static int g_guild_count;
static Channel g_channels[MAX_CHANNELS];   static int g_channel_count;
static Msg g_msgs[MAX_MSGS];               static int g_msg_count;
static char g_token[256], g_me_name[128] = "Me", g_me_id[24], g_me_avatar[48];
static char g_error[160], g_draft[8192], g_open_id[24], g_open_name[128];

typedef enum { ST_LOGIN, ST_APP } AppState;
static AppState g_state = ST_LOGIN;
enum { F_RAIL, F_LIST, F_CHAT };
static int g_focus = F_RAIL, g_rail = 0 /* 0 = DMs */, g_shown = 0, g_sel = 0, g_scroll = 0, g_typing = 0;

/* --------------------------------- network ------------------------------- */
struct Buf { char *data; size_t len; };
static size_t curl_collect(char *ptr, size_t sz, size_t n, void *ud) {
    struct Buf *b = ud; size_t add = sz * n;
    if (b->len + add > 8u << 20) return 0;
    char *g = realloc(b->data, b->len + add + 1);
    if (!g) return 0;
    b->data = g; memcpy(g + b->len, ptr, add); b->len += add; g[b->len] = 0;
    return add;
}
static long http(const char *url, struct curl_slist *hdr, const char *body, struct Buf *buf) {
    CURL *c = curl_easy_init();
    if (!c) return 0;
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdr);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, curl_collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, buf);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "PadChat/0.2 (PS5 homebrew; +unofficial)");
    if (access(CA_FILE, R_OK) == 0) curl_easy_setopt(c, CURLOPT_CAINFO, CA_FILE);
    if (body) curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
    long status = 0;
    if (curl_easy_perform(c) == CURLE_OK) curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(c);
    return status;
}
/* Returns parsed JSON (caller j_free's) or NULL with g_error set. */
static J *api(const char *path, const char *body) {
    static Uint32 last;
    char url[512], auth[300];
    snprintf(url, sizeof url, API_BASE "%s", path);
    snprintf(auth, sizeof auth, "Authorization: %s", g_token);
    g_error[0] = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        if (last && SDL_GetTicks() - last < 400) SDL_Delay(400 - (SDL_GetTicks() - last));
        last = SDL_GetTicks();
        struct curl_slist *h = curl_slist_append(NULL, auth);
        h = curl_slist_append(h, "Content-Type: application/json");
        struct Buf b = {0};
        long st = http(url, h, body, &b);
        curl_slist_free_all(h);
        J *j = j_parse(b.data);
        free(b.data);
        if (st >= 200 && st < 300 && j) return j;
        double wait = atof(j_s(j, "retry_after"));
        j_free(j);
        if (st == 429 && wait <= 10) { SDL_Delay((Uint32)(wait * 1000) + 100); continue; }
        if (st == 401) { unlink(TOKEN_FILE); snprintf(g_error, sizeof g_error, "Token rejected. Restart PadChat to log in again."); }
        else if (st == 403) snprintf(g_error, sizeof g_error, "You don't have access to this channel.");
        else if (!st) snprintf(g_error, sizeof g_error, "Can't reach Discord. Check the connection.");
        else snprintf(g_error, sizeof g_error, "Discord returned error %ld.", st);
        return NULL;
    }
    snprintf(g_error, sizeof g_error, "Rate limited. Wait a moment.");
    return NULL;
}
#define COPY(dst, src) snprintf(dst, sizeof(dst), "%s", src)
static const char *display_name(const J *u) {
    const char *n = j_s(u, "global_name");
    return *n ? n : j_s(u, "username");
}

static void load_home(void) {
    J *me = api("/users/@me", NULL);
    if (me) { COPY(g_me_name, display_name(me)); COPY(g_me_id, j_s(me, "id")); COPY(g_me_avatar, j_s(me, "avatar")); }
    j_free(me);
    J *a = api("/users/@me/guilds", NULL);
    g_guild_count = 0;
    for (J *o = a ? a->child : NULL; o && g_guild_count < MAX_GUILDS; o = o->next) {
        Guild *g = &g_guilds[g_guild_count++];
        COPY(g->id, j_s(o, "id")); COPY(g->name, j_s(o, "name")); COPY(g->icon, j_s(o, "icon"));
    }
    j_free(a);
}

static int by_pos(const void *a, const void *b) { const Channel *x = a, *y = b; return x->pos - y->pos; }
static int by_recent(const void *a, const void *b) { const Channel *x = a, *y = b; return (x->last < y->last) - (x->last > y->last); }

/* slot 0 loads DMs, otherwise the server at slot - 1 (grouped by category) */
static void load_list(int slot) {
    static Channel raw[MAX_CHANNELS], cats[100];
    static char parent[MAX_CHANNELS][24];
    char path[128] = "/users/@me/channels";
    if (slot) snprintf(path, sizeof path, "/guilds/%s/channels", g_guilds[slot - 1].id);
    g_shown = slot; g_channel_count = 0; g_sel = 0;
    J *a = api(path, NULL);
    int n = 0, nc = 0;
    for (J *o = a ? a->child : NULL; o && n < MAX_CHANNELS; o = o->next) {
        Channel c = {0};
        int type = atoi(j_s(o, "type"));
        COPY(c.id, j_s(o, "id")); COPY(c.name, j_s(o, "name")); c.pos = atoi(j_s(o, "position"));
        if (slot && type == 4) { if (nc < 100) { c.category = 1; cats[nc++] = c; } continue; }
        if (slot && type != 0 && type != 5) continue;
        if (!slot) {
            J *r = j_get(o, "recipients"), *u = r ? r->child : NULL;
            c.last = strtoull(j_s(o, "last_message_id"), NULL, 10);
            if (type == 1 && u) { COPY(c.name, display_name(u)); COPY(c.user, j_s(u, "id")); COPY(c.avatar, j_s(u, "avatar")); }
            else if (!c.name[0]) COPY(c.name, u ? display_name(u) : "Group chat");
        }
        COPY(parent[n], j_s(o, "parent_id"));
        c.category = 0; raw[n++] = c;
    }
    j_free(a);
    if (!slot) { qsort(raw, n, sizeof *raw, by_recent); memcpy(g_channels, raw, n * sizeof *raw); g_channel_count = n; return; }
    qsort(cats, nc, sizeof *cats, by_pos);
    for (int k = -1; k < nc; k++) {
        int start = g_channel_count;
        if (k >= 0 && g_channel_count < MAX_CHANNELS) g_channels[g_channel_count++] = cats[k];
        int first = g_channel_count;
        for (int i = 0; i < n && g_channel_count < MAX_CHANNELS; i++)
            if (!strcmp(parent[i], k < 0 ? "" : cats[k].id)) g_channels[g_channel_count++] = raw[i];
        qsort(g_channels + first, g_channel_count - first, sizeof *raw, by_pos);
        if (k >= 0 && g_channel_count == first) g_channel_count = start; /* empty category */
    }
    while (g_sel < g_channel_count - 1 && g_channels[g_sel].category) g_sel++;
}

/* Replaces <@id> with @name using the message's mentions list. */
static void add_text(Msg *m, const char *s, const J *mentions) {
    size_t n = strlen(m->text);
    while (*s && n + 140 < sizeof m->text) {
        if (s[0] == '<' && s[1] == '@') {
            const char *id = s + 2 + (s[2] == '!'), *end = strchr(id, '>');
            J *u = mentions ? mentions->child : NULL;
            while (u && end && (strlen(j_s(u, "id")) != (size_t)(end - id) || strncmp(j_s(u, "id"), id, end - id))) u = u->next;
            if (u && end) { n += snprintf(m->text + n, 130, "@%s", display_name(u)); s = end + 1; continue; }
        }
        m->text[n++] = *s++; m->text[n] = 0;
    }
}
static void load_messages(void) {
    char path[128];
    snprintf(path, sizeof path, "/channels/%s/messages?limit=%d", g_open_id, MAX_MSGS);
    g_msg_count = 0; g_scroll = 0;
    J *a = api(path, NULL);
    for (J *o = a ? a->child : NULL; o && g_msg_count < MAX_MSGS; o = o->next) {
        Msg *m = &g_msgs[g_msg_count++];
        memset(m, 0, sizeof *m);
        J *u = j_get(o, "author");
        COPY(m->author, display_name(u)); COPY(m->uid, j_s(u, "id")); COPY(m->avatar, j_s(u, "avatar"));
        int y, mo, d, hh, mm;
        if (sscanf(j_s(o, "timestamp"), "%d-%d-%dT%d:%d", &y, &mo, &d, &hh, &mm) == 5) {
            snprintf(m->day, sizeof m->day, "%02d/%02d/%02d", d % 100, mo % 100, y % 100);
            snprintf(m->clock, sizeof m->clock, "%02d:%02d", hh % 100, mm % 100); /* UTC */
        }
        add_text(m, j_s(o, "content"), j_get(o, "mentions"));
        J *att = j_get(o, "attachments");
        for (J *f = att ? att->child : NULL; f; f = f->next) {
            add_text(m, m->text[0] ? "\n[file] " : "[file] ", NULL); add_text(m, j_s(f, "filename"), NULL);
        }
        if (!m->text[0]) add_text(m, "[embed, sticker or system message]", NULL);
    }
    j_free(a);
    for (int i = 0, k = g_msg_count - 1; i < k; i++, k--) { static Msg t; t = g_msgs[i]; g_msgs[i] = g_msgs[k]; g_msgs[k] = t; }
}
static void send_message(const char *text) {
    char path[128], *body = malloc(strlen(text) * 6 + 32);
    if (!body) return;
    size_t o = sprintf(body, "{\"content\":\"");
    for (const unsigned char *s = (const unsigned char *)text; *s; s++) {
        if (*s == '"' || *s == '\\') { body[o++] = '\\'; body[o++] = *s; }
        else if (*s < 0x20) o += sprintf(body + o, "\\u%04x", *s);
        else body[o++] = *s;
    }
    strcpy(body + o, "\"}");
    snprintf(path, sizeof path, "/channels/%s/messages", g_open_id);
    J *r = api(path, body);
    free(body);
    if (r) { g_draft[0] = 0; load_messages(); }
    j_free(r);
}

/* ------------------- images: downloaded on a worker thread ---------------- */
#define MAX_IMG 384
typedef struct { char url[200]; SDL_Surface *surf; SDL_Texture *tex; int state; Uint32 used; } Img; /* 0 free 1 want 2 busy 3 ready */
static Img g_img[MAX_IMG];
static pthread_mutex_t g_img_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int g_quit, g_dirty;

static SDL_Surface *circle_mask(SDL_Surface *in) {
    SDL_Surface *s = SDL_ConvertSurfaceFormat(in, SDL_PIXELFORMAT_ARGB8888, 0);
    SDL_FreeSurface(in);
    if (!s) return NULL;
    float cx = s->w / 2.0f, cy = s->h / 2.0f, r = cx < cy ? cx : cy;
    for (int y = 0; y < s->h; y++) {
        Uint32 *row = (Uint32 *)((Uint8 *)s->pixels + y * s->pitch);
        for (int x = 0; x < s->w; x++) {
            float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
            if (dx * dx + dy * dy > r * r) row[x] &= 0x00FFFFFF;
        }
    }
    return s;
}
static void *image_thread(void *arg) {
    (void)arg;
    while (!atomic_load(&g_quit)) {
        int k = -1; char url[200];
        pthread_mutex_lock(&g_img_lock);
        for (int i = 0; i < MAX_IMG; i++) if (g_img[i].state == 1) { k = i; g_img[i].state = 2; COPY(url, g_img[i].url); break; }
        pthread_mutex_unlock(&g_img_lock);
        if (k < 0) { SDL_Delay(30); continue; }
        struct Buf b = {0};
        SDL_Surface *s = NULL;
        if (http(url, NULL, NULL, &b) == 200) { /* the CDN never gets the token */
            s = IMG_Load_RW(SDL_RWFromConstMem(b.data, (int)b.len), 1);
            if (s) s = circle_mask(s);
        }
        free(b.data);
        pthread_mutex_lock(&g_img_lock);
        g_img[k].surf = s; g_img[k].state = 3;
        pthread_mutex_unlock(&g_img_lock);
        atomic_store(&g_dirty, 1);
    }
    return NULL;
}
/* NULL while loading or if the download failed. */
static SDL_Texture *image(SDL_Renderer *r, const char *kind, const char *id, const char *hash) {
    if (!*id || !*hash) return NULL;
    char url[200];
    snprintf(url, sizeof url, CDN "/%s/%s/%s.png?size=128", kind, id, hash);
    SDL_Texture *t = NULL; int k = -1;
    pthread_mutex_lock(&g_img_lock);
    for (int i = 0; i < MAX_IMG; i++) {
        Img *m = &g_img[i];
        if (m->state && !strcmp(m->url, url)) {
            m->used = SDL_GetTicks();
            if (m->state == 3 && m->surf) { m->tex = SDL_CreateTextureFromSurface(r, m->surf); SDL_FreeSurface(m->surf); m->surf = NULL; }
            t = m->tex; k = -2; break;
        }
        if (m->state == 0) { if (k < 0 || g_img[k].state) k = i; }
        else if (m->state == 3 && (k < 0 || (g_img[k].state && m->used < g_img[k].used))) k = i;
    }
    if (k >= 0) {
        Img *m = &g_img[k];
        if (m->tex) SDL_DestroyTexture(m->tex);
        if (m->surf) SDL_FreeSurface(m->surf);
        memset(m, 0, sizeof *m); COPY(m->url, url); m->state = 1; m->used = SDL_GetTicks();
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
        char req[8192] = {0};
        ssize_t n = 0, got;
        while ((got = read(fd, req + n, sizeof(req) - 1 - n)) > 0) {
            n += got;
            char *h = strstr(req, "\r\n\r\n");
            char *cl_hdr = strcasestr(req, "Content-Length:");
            if (h && (!cl_hdr || (long)strlen(h + 4) >= atol(cl_hdr + 15))) break;
        }
        if (n > 0 && strncmp(req, "POST /token", 11) == 0) {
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

/* --------------------------------- drawing ------------------------------- */
static TTF_Font *F, *FS, *FB, *FH; /* body, small, bold, heading */

static void fill(SDL_Renderer *r, int x, int y, int w, int h, SDL_Color c) {
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, 255);
    SDL_Rect q = {x, y, w, h};
    SDL_RenderFillRect(r, &q);
}
static void round_rect(SDL_Renderer *r, int x, int y, int w, int h, int rad, SDL_Color c) {
    if (rad * 2 > h) rad = h / 2;
    fill(r, x, y + rad, w, h - 2 * rad, c);
    for (int i = 0; i < rad; i++) {
        int d = rad - i, in = 0;
        while ((rad - in) * (rad - in) + d * d > rad * rad && in < rad) in++;
        fill(r, x + in, y + i, w - 2 * in, 1, c);
        fill(r, x + in, y + h - 1 - i, w - 2 * in, 1, c);
    }
}
static int text_w(TTF_Font *f, const char *s) { int w = 0, h = 0; TTF_SizeUTF8(f, s, &w, &h); return w; }
static void text(SDL_Renderer *r, TTF_Font *f, const char *s, int x, int y, int maxw, SDL_Color c) {
    if (!*s) return;
    SDL_Surface *su = TTF_RenderUTF8_Blended(f, s, c);
    if (!su) return;
    SDL_Texture *t = SDL_CreateTextureFromSurface(r, su);
    int w = maxw && su->w > maxw ? maxw : su->w;
    SDL_Rect src = {0, 0, w, su->h}, dst = {x, y, w, su->h};
    SDL_RenderCopy(r, t, &src, &dst);
    SDL_DestroyTexture(t);
    SDL_FreeSurface(su);
}
/* Word wraps s; returns line count. Draws only when r is set. */
static int wrap(SDL_Renderer *r, const char *s, int x, int y, int maxw) {
    int lines = 0;
    while (*s) {
        char line[600]; size_t n = 0, brk = 0;
        while (s[n] && s[n] != '\n' && n < sizeof line - 5) {
            size_t m = n + 1;
            while ((s[m] & 0xC0) == 0x80) m++;
            memcpy(line, s, m); line[m] = 0;
            if (text_w(F, line) > maxw) { if (brk) n = brk; break; }
            if (s[n] == ' ') brk = n;
            n = m;
        }
        if (!n && s[n] != '\n') n = 1;
        memcpy(line, s, n); line[n] = 0;
        if (r) text(r, F, line, x, y + lines * 33, 0, TEXT);
        lines++; s += n;
        if (*s == '\n' || *s == ' ') s++;
    }
    return lines ? lines : 1;
}
/* Picture if we have one, otherwise a colored circle with the initial. */
static void avatar(SDL_Renderer *r, const char *kind, const char *id, const char *hash, const char *name, int x, int y, int d) {
    SDL_Texture *t = image(r, kind, id, hash);
    if (t) { SDL_Rect q = {x, y, d, d}; SDL_RenderCopy(r, t, NULL, &q); return; }
    static const SDL_Color pal[] = {{0,112,209,255},{0,150,136,255},{158,87,200,255},{200,110,40,255},{190,60,100,255}};
    unsigned h = 0; for (const char *p = id; *p; p++) h = h * 31 + (unsigned char)*p;
    round_rect(r, x, y, d, d, d / 2, pal[h % 5]);
    char ini[5] = {0}; int n = name[0] ? 1 : 0;
    while (n && n < 4 && (name[n] & 0xC0) == 0x80) n++;
    memcpy(ini, name, n);
    text(r, FB, ini, x + (d - text_w(FB, ini)) / 2, y + (d - 32) / 2, 0, TEXT);
}
static void draw_rail(SDL_Renderer *r) {
    fill(r, 0, 0, RAIL, H, BG_RAIL);
    int vis = 12, first = g_rail > vis - 2 ? g_rail - (vis - 2) : 0;
    for (int i = first; i <= g_guild_count && i < first + vis; i++) {
        int y = 18 + (i - first) * 88, cur = g_focus == F_RAIL && i == g_rail, open = i == g_shown;
        if (cur) round_rect(r, 14, y - 4, 80, 80, 40, TEXT);
        if (cur || open) round_rect(r, -6, y + (open ? 12 : 26), 12, open ? 48 : 20, 6, TEXT);
        if (cur) round_rect(r, 16, y - 2, 76, 76, 38, BG_RAIL);
        if (!i) { round_rect(r, 18, y, 72, 72, 36, open ? ACCENT : BG_RAISE); text(r, FB, "DM", 54 - text_w(FB, "DM") / 2, y + 20, 0, TEXT); }
        else { Guild *g = &g_guilds[i - 1]; avatar(r, "icons", g->id, g->icon, g->name, 18, y, 72); }
    }
}
static void draw_list(SDL_Renderer *r) {
    fill(r, RAIL, 0, SIDE, H, BG_SIDE);
    text(r, FH, g_shown ? g_guilds[g_shown - 1].name : "Direct Messages", RAIL + 24, 24, SIDE - 40, TEXT);
    fill(r, RAIL, 84, SIDE, 2, BG_RAIL);
    int rowh = g_shown ? 48 : 68, vis = (H - 200) / rowh, first = g_sel > vis / 2 ? g_sel - vis / 2 : 0;
    if (first > g_channel_count - vis) first = g_channel_count > vis ? g_channel_count - vis : 0;
    for (int i = first; i < g_channel_count && i < first + vis; i++) {
        Channel *c = &g_channels[i];
        int y = 100 + (i - first) * rowh, x = RAIL + 12;
        if (c->category) { text(r, FS, c->name, x + 4, y + 16, SIDE - 40, DIM); continue; }
        int open = !strcmp(c->id, g_open_id), cur = g_focus == F_LIST && i == g_sel;
        if (cur || open) round_rect(r, x, y + 2, SIDE - 24, rowh - 4, 10, cur ? ACCENT : BG_RAISE);
        SDL_Color col = cur || open ? TEXT : DIM;
        if (g_shown) { text(r, FH, "#", x + 14, y + 6, 0, col); text(r, F, c->name, x + 48, y + 9, SIDE - 90, col); }
        else { avatar(r, "avatars", c->user, c->avatar, c->name, x + 10, y + 8, 52); text(r, F, c->name, x + 76, y + 20, SIDE - 120, col); }
    }
    round_rect(r, RAIL + 10, H - 92, SIDE - 20, 80, 14, BG_RAIL);
    avatar(r, "avatars", g_me_id, g_me_avatar, g_me_name, RAIL + 22, H - 80, 56);
    text(r, FB, g_me_name, RAIL + 94, H - 68, SIDE - 120, TEXT);
}
/* ---- controller button icons, drawn with anti-aliasing so no image files ---- */
enum { I_CROSS, I_CIRCLE, I_SQUARE, I_TRIANGLE, I_UPDOWN, I_LEFTRIGHT };
static float seg(float px, float py, float ax, float ay, float bx, float by) {
    float vx = bx - ax, vy = by - ay, t = ((px - ax) * vx + (py - ay) * vy) / (vx * vx + vy * vy);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return SDL_sqrtf((px - ax - t * vx) * (px - ax - t * vx) + (py - ay - t * vy) * (py - ay - t * vy));
}
static float cover(float d) { return d < -0.5f ? 1 : d > 0.5f ? 0 : 0.5f - d; }
static SDL_Color mix(SDL_Color a, SDL_Color b, float t) {
    return RGB((Uint8)(a.r + (b.r - a.r) * t), (Uint8)(a.g + (b.g - a.g) * t), (Uint8)(a.b + (b.b - a.b) * t));
}
/* distance to a bar (|x| <= hw, |y| <= hh), negative inside */
static float bar(float x, float y, float hw, float hh) {
    float dx = SDL_fabsf(x) - hw, dy = SDL_fabsf(y) - hh;
    return dx > dy ? dx : dy;
}
static void icon(SDL_Renderer *r, int kind, int x0, int y0) {
    static const SDL_Color col[] = {{124,178,232,255},{255,110,110,255},{232,140,220,255},{70,220,170,255}};
    for (int py = 0; py < 36; py++) for (int px = 0; px < 36; px++) {
        float x = px + 0.5f - 18, y = py + 0.5f - 18;
        SDL_Color c = BG_CHAT;
        if (kind >= I_UPDOWN) {
            float v = bar(x, y, 6, 17), h = bar(x, y, 17, 6);
            c = mix(c, RGB(82,90,112), cover(v < h ? v : h));
            float along = SDL_fabsf(kind == I_UPDOWN ? y : x), across = SDL_fabsf(kind == I_UPDOWN ? x : y);
            if (along > 7 && along < 14 && across < (14 - along) * 0.7f) c = TEXT; /* the two lit arrows */
        } else {
            float len = SDL_sqrtf(x * x + y * y), d;
            c = mix(c, BG_RAIL, cover(len - 17.5f));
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
        if (c.r != BG_CHAT.r || c.g != BG_CHAT.g || c.b != BG_CHAT.b) fill(r, x0 + px, y0 + py, 1, 1, c);
    }
}
static void hints(SDL_Renderer *r, int x) {
    static const struct { int icon; const char *label; } chat[] = {
        {I_TRIANGLE, "Type"}, {I_SQUARE, "Refresh"}, {I_UPDOWN, "Scroll"}, {I_CIRCLE, "Back"}},
      list[] = {{I_CROSS, "Open"}, {I_LEFTRIGHT, "Switch column"}, {I_SQUARE, "Refresh"}};
    int n = g_focus == F_CHAT ? 4 : 3;
    for (int i = 0; i < n; i++) {
        int k = g_focus == F_CHAT ? chat[i].icon : list[i].icon;
        const char *label = g_focus == F_CHAT ? chat[i].label : list[i].label;
        icon(r, k, x, H - 54);
        text(r, FS, label, x + 46, H - 48, 0, DIM);
        x += 46 + text_w(FS, label) + 36;
    }
}
static void draw_chat(SDL_Renderer *r) {
    fill(r, CHAT_X, 0, W - CHAT_X, H, BG_CHAT);
    const int x = CHAT_X + 28, tx = x + 80, tw = W - tx - 40, bottom = H - 160;
    int y = bottom + g_scroll * 100;
    for (int i = g_msg_count - 1; i >= 0 && y > 0; i--) {
        Msg *m = &g_msgs[i], *p = i ? &g_msgs[i - 1] : NULL;
        int head = !p || strcmp(p->uid, m->uid) || strcmp(p->day, m->day);
        y -= wrap(NULL, m->text, 0, 0, tw) * 33 + (head ? 56 : 4);
        if (head) {
            avatar(r, "avatars", m->uid, m->avatar, m->author, x, y + 22, 58);
            text(r, FB, m->author, tx, y + 18, tw - 220, TEXT);
            char when[24]; snprintf(when, sizeof when, "%s %s UTC", m->day, m->clock);
            int aw = text_w(FB, m->author); if (aw > tw - 220) aw = tw - 220;
            text(r, FS, when, tx + aw + 16, y + 23, 0, DIM);
        }
        wrap(r, m->text, tx, y + (head ? 54 : 2), tw);
    }
    /* header and composer are drawn over the scrolled messages */
    fill(r, CHAT_X, 0, W - CHAT_X, 84, BG_CHAT);
    fill(r, CHAT_X, 84, W - CHAT_X, 2, BG_RAIL);
    char title[160] = "Pick a channel";
    if (g_open_id[0]) COPY(title, g_open_name);
    text(r, FH, title, x, 24, W - x - 40, TEXT);
    fill(r, CHAT_X, bottom, W - CHAT_X, H - bottom, BG_CHAT);
    round_rect(r, x, bottom + 14, W - x - 28, 72, 16, BG_RAISE);
    char hint[220] = "Choose a channel to start chatting";
    if (g_open_id[0]) snprintf(hint, sizeof hint, "Message %s", g_open_name);
    text(r, F, g_draft[0] ? g_draft : hint, x + 24, bottom + 34, W - x - 80, g_draft[0] ? TEXT : DIM);
    if (g_error[0]) text(r, FS, g_error, x, H - 46, W - x - 20, ERR);
    else hints(r, x);
}
static char g_login_url[96];
static void draw_qr(SDL_Renderer *r, const char *s, int x, int y, int px) {
    static uint8_t tmp[qrcodegen_BUFFER_LEN_MAX], qr[qrcodegen_BUFFER_LEN_MAX];
    if (!qrcodegen_encodeText(s, tmp, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN,
                              qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true)) return;
    int n = qrcodegen_getSize(qr);
    round_rect(r, x - 32, y - 32, n * px + 64, n * px + 64, 16, RGB(255,255,255));
    for (int j = 0; j < n; j++) for (int i = 0; i < n; i++)
        if (qrcodegen_getModule(qr, i, j)) fill(r, x + i * px, y + j * px, px, px, BG_RAIL);
}
static void render(SDL_Renderer *r) {
    fill(r, 0, 0, W, H, BG_CHAT);
    if (g_state == ST_LOGIN) {
        round_rect(r, 360, 160, 1200, 760, 24, BG_SIDE);
        text(r, FH, "Log in to PadChat", 440, 250, 0, TEXT);
        text(r, F, "Scan with a phone on the same Wi-Fi,", 440, 340, 0, DIM);
        text(r, F, "then paste your account token.", 440, 378, 0, DIM);
        text(r, F, g_login_url, 440, 470, 0, ACCENT);
        draw_qr(r, g_login_url, 1100, 330, 12);
    } else { draw_rail(r); draw_list(r); draw_chat(r); }
    SDL_RenderPresent(r);
}

/* ---------------------------------- input -------------------------------- */
static void start_typing(void) {
    if (!g_open_id[0]) return;
#ifdef __PROSPERO__
    int rc = ime_open(g_open_name, g_draft);
    if (rc) snprintf(g_error, sizeof g_error, "PS5 keyboard failed to open (0x%08x).", (unsigned)rc);
    else g_typing = 1;
#else
    g_typing = 1; SDL_StartTextInput(); /* desktop testing */
#endif
}
static void move(int dx, int dy) {
    if (dx < 0 && g_focus > F_RAIL) g_focus--;
    if (dx > 0 && (g_focus == F_RAIL || (g_focus == F_LIST && g_open_id[0]))) g_focus++;
    if (!dy) return;
    if (g_focus == F_RAIL && g_rail + dy >= 0 && g_rail + dy <= g_guild_count) g_rail += dy;
    if (g_focus == F_LIST) {
        int i = g_sel + dy;
        while (i >= 0 && i < g_channel_count && g_channels[i].category) i += dy;
        if (i >= 0 && i < g_channel_count) g_sel = i;
    }
    if (g_focus == F_CHAT && g_scroll - dy >= 0 && g_scroll - dy < g_msg_count * 2) g_scroll -= dy;
}
static void press(SDL_Renderer *r, int b) {
    if (g_state != ST_APP) return;
    if (b == SDL_CONTROLLER_BUTTON_A) {
        if (g_focus == F_RAIL) { COPY(g_error, "Loading..."); render(r); load_list(g_rail); g_focus = F_LIST; }
        else if (g_focus == F_LIST && g_sel < g_channel_count && !g_channels[g_sel].category) {
            Channel *c = &g_channels[g_sel];
            if (strcmp(g_open_id, c->id)) g_draft[0] = 0;
            COPY(g_open_id, c->id);
            snprintf(g_open_name, sizeof g_open_name, "%s%.120s", g_shown ? "#" : "@", c->name);
            COPY(g_error, "Loading..."); render(r); load_messages(); g_focus = F_CHAT;
        } else if (g_focus == F_CHAT) start_typing();
    } else if (b == SDL_CONTROLLER_BUTTON_B) { if (g_focus > F_RAIL) g_focus--; }
    else if (b == SDL_CONTROLLER_BUTTON_Y) start_typing();
    else if (b == SDL_CONTROLLER_BUTTON_X && g_open_id[0]) load_messages();
}
/* ---------------------------------- main --------------------------------- */
int main(void) {
    SDL_SetHint(SDL_HINT_ENABLE_SCREEN_KEYBOARD, "0"); /* we open the PS5 one ourselves */
    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER);
    SDL_StopTextInput();
    TTF_Init();
    IMG_Init(IMG_INIT_PNG);
    curl_global_init(CURL_GLOBAL_DEFAULT);
    SDL_Window *win = SDL_CreateWindow("PadChat", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, W, H, SDL_WINDOW_SHOWN);
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, 0);
    F = TTF_OpenFont("assets/font.ttf", 25); FS = TTF_OpenFont("assets/font.ttf", 20);
    FB = TTF_OpenFont("assets/font.ttf", 26); FH = TTF_OpenFont("assets/font.ttf", 30);
    if (!ren || !F || !FS || !FB || !FH) { fprintf(stderr, "PadChat init failed: %s\n", SDL_GetError()); return 1; }
    TTF_SetFontStyle(FB, TTF_STYLE_BOLD); TTF_SetFontStyle(FH, TTF_STYLE_BOLD);

    pthread_t img_thread, http_thread;
    pthread_create(&img_thread, NULL, image_thread, NULL);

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
    }

    SDL_GameController *pad = NULL;
    int running = 1, need_home = g_token[0] != 0, saw_return = 0, held = 0;
    Uint32 repeat_at = 0;
    atomic_store(&g_dirty, 1);
    while (running) {
        if (need_home || (g_state == ST_LOGIN && atomic_load(&g_got_token))) {
            need_home = 0; g_state = ST_APP; render(ren);
            load_home(); load_list(0); atomic_store(&g_dirty, 1);
        }
#ifdef __PROSPERO__
        /* poll before SDL_PollEvent, which also watches the dialog */
        if (g_typing) {
            static char typed[8192];
            int res = ime_poll(typed, sizeof typed, saw_return);
            if (res >= 0) {
                g_typing = 0; atomic_store(&g_dirty, 1);
                if (res == 1) { COPY(g_draft, typed); if (typed[0]) send_message(g_draft); }
            }
        }
#endif
        saw_return = 0;
        (void)saw_return;
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            atomic_store(&g_dirty, 1);
            if (e.type == SDL_QUIT) running = 0;
            if (e.type == SDL_CONTROLLERDEVICEADDED && !pad) pad = SDL_GameControllerOpen(e.cdevice.which);
            if (g_typing) {
                if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_RETURN) {
#ifdef __PROSPERO__
                    saw_return = 1;
#else
                    g_typing = 0; SDL_StopTextInput(); if (g_draft[0]) send_message(g_draft);
                } else if (e.type == SDL_TEXTINPUT && strlen(g_draft) + 40 < sizeof g_draft) {
                    strcat(g_draft, e.text.text);
#endif
                }
            } else if (e.type == SDL_CONTROLLERBUTTONDOWN) press(ren, e.cbutton.button);
        }
        if (pad && !g_typing && g_state == ST_APP) {
            #define BTN(b) SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_##b)
            int ax = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTX);
            int ay = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTY);
            int dx = BTN(DPAD_RIGHT) || ax > 16000 ? 1 : BTN(DPAD_LEFT) || ax < -16000 ? -1 : 0;
            int dy = BTN(DPAD_DOWN) || ay > 16000 ? 1 : BTN(DPAD_UP) || ay < -16000 ? -1 : 0;
            if (!dx && !dy) held = 0;
            else if (!held || SDL_GetTicks() >= repeat_at) {
                move(dx, dy);
                repeat_at = SDL_GetTicks() + (held ? 110 : 350);
                held = 1; atomic_store(&g_dirty, 1);
            }
        }
        if (atomic_exchange(&g_dirty, 0)) render(ren);
        SDL_Delay(16);
    }
    atomic_store(&g_quit, 1);
    pthread_join(img_thread, NULL);
    curl_global_cleanup();
    IMG_Quit(); TTF_Quit(); SDL_Quit();
    return 0;
}
