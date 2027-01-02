/* The Control Center menu's other half. The menu (control-center/, from dcord) runs in
 * the PS5's system interface and asks 127.0.0.1:9047 for the call. PadChat answers
 * while it is running. The main loop writes the answer and carries out the requests;
 * the server thread only passes text, under g_menu_lock.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <fcntl.h>
#include <sys/stat.h>

#define MENU_PORT 9047
#define MENU_DIR_ "/data/padchat-menu"
static pthread_mutex_t g_menu_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_menu_state[24000] = "{}", g_menu_key[65];
static struct { int join, leave, set, mute, deaf; char guild[24], channel[24]; } g_menu_cmd;

static int menu_reply(int fd, int code, const char *body) {
    char head[160];
    int n = snprintf(head, sizeof head, "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                     code, code == 200 ? "OK" : "No", strlen(body));
    return send(fd, head, n, 0) == n && send(fd, body, strlen(body), 0) >= 0;
}
static void menu_serve(int fd) {
    char req[4096];
    size_t len = 0;
    struct timeval tv = {2, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    char *body = NULL;
    while (len < sizeof req - 1) {
        ssize_t n = recv(fd, req + len, sizeof req - 1 - len, 0);
        if (n <= 0) return;
        len += n; req[len] = 0;
        if (!(body = strstr(req, "\r\n\r\n"))) continue;
        const char *cl = strcasestr(req, "\r\nContent-Length:");
        if (len >= (size_t)(body + 4 - req) + (cl ? (size_t)atoi(cl + 17) : 0)) break;
    }
    const char *key = body ? strcasestr(req, "\r\nX-Core-Key: ") : NULL;
    if (!key || strncmp(key + 14, g_menu_key, 64)) { menu_reply(fd, 403, "key"); return; }
    body += 4;
    if (!strncmp(req, "GET /api/menu", 13) && (req[13] == '?' || req[13] == ' ')) {
        static char out[sizeof g_menu_state];
        pthread_mutex_lock(&g_menu_lock);
        COPY(out, g_menu_state);
        pthread_mutex_unlock(&g_menu_lock);
        menu_reply(fd, 200, out);
        return;
    }
    J *j = j_parse(body);
    int ok = 1;
    pthread_mutex_lock(&g_menu_lock);
    if (!strncmp(req, "POST /api/menu/join ", 20)) {
        COPY(g_menu_cmd.guild, j_s(j, "guild")); COPY(g_menu_cmd.channel, j_s(j, "channel"));
        g_menu_cmd.join = g_menu_cmd.channel[0] != 0;
    } else if (!strncmp(req, "POST /api/voice/leave ", 22)) g_menu_cmd.leave = 1;
    else if (!strncmp(req, "POST /api/voice/set ", 20)) {
        g_menu_cmd.set = 1;
        g_menu_cmd.mute = *j_s(j, "mute") ? !strcmp(j_s(j, "mute"), "true") : -1;
        g_menu_cmd.deaf = *j_s(j, "deaf") ? !strcmp(j_s(j, "deaf"), "true") : -1;
    } else ok = 0;
    pthread_mutex_unlock(&g_menu_lock);
    j_free(j);
    menu_reply(fd, ok ? 200 : 409, ok ? "{}" : "Not in PadChat yet.");
}
static void *menu_thread(void *arg) {
    int s = (int)(intptr_t)arg;
    while (!atomic_load(&g_quit)) {
        int c = accept(s, NULL, NULL);
        if (c < 0) { SDL_Delay(200); continue; }
        menu_serve(c);
        close(c);
    }
    return NULL;
}

/* A new key each start, readable by the menu, so other callers are refused. */
static int menu_listen(void) {
    uint8_t raw[32];
    if (RAND_bytes(raw, sizeof raw) != 1) return 0;
    for (int i = 0; i < 32; i++) snprintf(g_menu_key + i * 2, 3, "%02x", raw[i]);
    mkdir(MENU_DIR_, 0755); mkdir(MENU_DIR_ "/overlay", 0755);
    int f = open(MENU_DIR_ "/overlay/control.key", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (f < 0) return 0;
    int wrote = write(f, g_menu_key, 64) == 64;
    close(f);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(MENU_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    pthread_t t;
    if (!wrote || s < 0) return 0;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 4) ||
        pthread_create(&t, NULL, menu_thread, (void *)(intptr_t)s)) { close(s); return 0; }
    pthread_detach(t);
    return 1;
}

#ifdef __PROSPERO__
/* Hands the menu to the ELF loader, as the update helper is. Two starts that the app
 * did not outlive by a minute turn this off (delete menu_tries to try again). */
static void *menu_launch(void *arg) {
    (void)arg;
    const char *count = "/data/padchat/menu_tries";
    FILE *f = fopen(count, "r");
    int tries = 0;
    if (f) { if (fscanf(f, "%d", &tries) != 1) tries = 0; fclose(f); }
    if (tries >= 2) { plog("menu: not started, it failed twice"); return NULL; }
    FILE *elf = fopen("/app0/assets/padchat-control-center.bin", "rb");
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET; a.sin_port = htons(9021); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int s = socket(AF_INET, SOCK_STREAM, 0), sent = 0;
    if (elf && s >= 0 && !connect(s, (struct sockaddr *)&a, sizeof a)) {
        if ((f = fopen(count, "w"))) { fprintf(f, "%d\n", tries + 1); fclose(f); }
        char part[4096];
        size_t n;
        sent = 1;
        while (sent && (n = fread(part, 1, sizeof part, elf)))
            for (size_t at = 0; at < n;) {
                ssize_t w = send(s, part + at, n - at, 0);
                if (w <= 0) { sent = 0; break; }
                at += w;
            }
    }
    if (elf) fclose(elf);
    if (s >= 0) close(s);
    plog("menu: %s", sent ? "sent to the ELF loader" : "could not be sent (is the loader on port 9021 running?)");
    if (sent) { SDL_Delay(60000); unlink(count); }
    return NULL;
}
#endif

/* ------------------------------ main loop side ---------------------------- */
typedef struct { char *p; size_t n, cap; } JOut;
static void jadd(JOut *o, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(o->p + o->n, o->cap - o->n, fmt, a);
    va_end(a);
    o->n = n < 0 || o->n + n >= o->cap ? o->cap - 1 : o->n + n;
}
static void jfield(JOut *o, const char *key, const char *val) {
    char esc[800], cut[128];
    COPY(cut, val);
    json_escape(cut, esc);
    jadd(o, "\"%s\":\"%s\",", key, esc);
}
static void menu_snapshot(void) {
    static char buf[sizeof g_menu_state];
    static Voice all[MAX_VOICE];
    JOut o = {buf, 0, sizeof buf};
    pthread_mutex_lock(&g_gw_lock);
    int n = g_voice_count;
    memcpy(all, g_voice, n * sizeof *all);
    pthread_mutex_unlock(&g_gw_lock);
    int state = atomic_load(&g_vstate);
    jadd(&o, "{\"ready\":true,");
    jfield(&o, "me", g_me_id);
    jadd(&o, "\"call\":{");
    jfield(&o, "channel", CALL.on ? CALL.channel : "");
    jfield(&o, "guild", CALL.on ? CALL.guild : "");
    jfield(&o, "name", CALL.on ? CALL.name : "");
    jfield(&o, "server", "");
    jfield(&o, "state", !CALL.on ? "idle" : state == VC_ON ? "connected" : state == VC_FAILED ? "error" : "connecting");
    jfield(&o, "error", state == VC_FAILED ? g_vwhy : "");
    jadd(&o, "\"mute\":%s,\"deaf\":%s,\"speaking\":[],\"people\":[", CALL.muted ? "true" : "false", CALL.deaf ? "true" : "false");
    int shown = 0;
    for (int i = 0; CALL.on && i < n && shown < 12; i++) {
        if (strcmp(all[i].channel, CALL.channel)) continue;
        jadd(&o, "%s{", shown++ ? "," : "");
        jfield(&o, "id", all[i].user);
        jfield(&o, "name", all[i].name[0] ? all[i].name : "Someone");
        jadd(&o, "\"self\":%s,\"mute\":%s,\"deaf\":%s,\"volume\":100,\"silenced\":false}", strcmp(all[i].user, g_me_id) ? "false" : "true",
            all[i].muted ? "true" : "false", all[i].deaf ? "true" : "false");
    }
    jadd(&o, "]},\"rooms\":[");
    int rooms = 0;
    for (int i = 0; i < n && rooms < 12; i++) { /* one row for each channel with somebody in it */
        int first = 1, count = 0;
        char names[160] = "";
        for (int k = 0; k < i; k++) first &= strcmp(all[k].channel, all[i].channel) != 0;
        if (!first) continue;
        for (int k = i; k < n; k++)
            if (!strcmp(all[k].channel, all[i].channel)) {
                size_t l = strlen(names);
                if (count++ < 3) snprintf(names + l, sizeof names - l, "%s%s", l ? ", " : "", all[k].name[0] ? all[k].name : "Someone");
            }
        const Channel *c = NULL;
        for (int k = 0; k < g_channel_count; k++) if (!strcmp(g_channels[k].id, all[i].channel)) c = &g_channels[k];
        jadd(&o, "%s{", rooms++ ? "," : "");
        jfield(&o, "channel", all[i].channel);
        jfield(&o, "guild", all[i].guild);
        jfield(&o, "name", c ? c->name : all[i].guild[0] ? "Voice channel" : "Direct call");
        jfield(&o, "server", "");
        jfield(&o, "names", names);
        jadd(&o, "\"count\":%d,\"faces\":[]}", count);
    }
    jadd(&o, "],\"rooms_total\":%d,\"rooms_live\":%d,\"waiting\":0,\"prefs\":{}}", rooms, rooms);
    if (o.n >= sizeof buf - 1) return; /* keep the last whole answer */
    pthread_mutex_lock(&g_menu_lock);
    memcpy(g_menu_state, buf, o.n + 1);
    pthread_mutex_unlock(&g_menu_lock);
}
static void menu_tick(void) {
    static int started;
    static Uint32 next;
    if (g_state != ST_APP) return;
    if (!started) {
        started = 1;
        if (!menu_listen()) { plog("menu: could not listen"); return; }
#ifdef __PROSPERO__
        pthread_t t;
        if (!pthread_create(&t, NULL, menu_launch, NULL)) pthread_detach(t);
#endif
    }
    pthread_mutex_lock(&g_menu_lock);
    __typeof__(g_menu_cmd) c = g_menu_cmd;
    memset(&g_menu_cmd, 0, sizeof g_menu_cmd);
    pthread_mutex_unlock(&g_menu_lock);
    if (c.leave) call_end();
    if (c.join && !(CALL.on && !strcmp(CALL.channel, c.channel))) {
        if (atomic_load(&g_vrunning)) { call_end(); pthread_mutex_lock(&g_menu_lock); g_menu_cmd = c; g_menu_cmd.leave = 0; pthread_mutex_unlock(&g_menu_lock); }
        else {
            const char *name = "Voice channel";
            for (int k = 0; k < g_channel_count; k++) if (!strcmp(g_channels[k].id, c.channel)) name = g_channels[k].name;
            call_begin(c.guild, c.channel, name);
            CALL.focus = 0;
        }
    }
    if (c.set && CALL.on) {
        if (c.mute >= 0) { CALL.muted = c.mute; if (!c.mute) CALL.deaf = 0; }
        if (c.deaf >= 0) { CALL.deaf = c.deaf; if (c.deaf) CALL.muted = 1; }
        call_flags();
    }
    if (c.leave || c.join || c.set || SDL_TICKS_PASSED(SDL_GetTicks(), next)) {
        next = SDL_GetTicks() + 250;
        menu_snapshot();
    }
}
