/* The live connection to Discord (gateway): who is in voice channels, and new
 * messages in the open chat as they arrive. One thread owns the socket; what it
 * learns is read from the main loop under g_gw_lock. */
#ifndef GATEWAY_URL /* the tests point this at a local stand-in */
#define GATEWAY_URL "wss://gateway.discord.gg"
#endif
#define GW_QUERY "/?v=10&encoding=json"
#define GW_MAX_MESSAGE (16u << 20) /* READY is large on a busy account */
#define MAX_VOICE 2000

typedef struct { char user[24], channel[24], guild[24], name[64], avatar[48]; int muted, deaf; } Voice;
static pthread_mutex_t g_gw_lock = PTHREAD_MUTEX_INITIALIZER;
static Voice g_voice[MAX_VOICE];
static int g_voice_count;
static char g_gw_open[24];       /* the chat on screen, set by the main loop */
static atomic_int g_gw_newmsg;   /* a message arrived in it */

/* A call being asked for, and what Discord answers (all under g_gw_lock). */
static struct { char guild[24], channel[24], session[96], token[128], endpoint[200]; int send, want; Uint32 at; } g_call;
static void gw_call(const char *guild, const char *channel, int muted, int deaf); /* below */

/* Only the gateway thread touches these. */
static struct {
    CURL *c;
    char session[96], resume[200];
    long long seq;
    Uint32 every, next_beat;
    int acked, ready;
} GW;

/* ------------------------------- voice states ----------------------------- */
/* An empty channel means the person left. */
static void voice_put(const char *guild, const J *s) {
    const char *user = j_s(s, "user_id"), *channel = j_s(s, "channel_id");
    if (!*user) return;
    pthread_mutex_lock(&g_gw_lock);
    int i = 0;
    while (i < g_voice_count && (strcmp(g_voice[i].user, user) || strcmp(g_voice[i].guild, guild))) i++;
    if (!*channel) {
        if (i < g_voice_count) g_voice[i] = g_voice[--g_voice_count];
    } else if (i < MAX_VOICE) {
        Voice *v = &g_voice[i];
        if (i == g_voice_count) { memset(v, 0, sizeof *v); g_voice_count++; COPY(v->user, user); COPY(v->guild, guild); }
        COPY(v->channel, channel);
        v->muted = !strcmp(j_s(s, "mute"), "true") || !strcmp(j_s(s, "self_mute"), "true");
        v->deaf = !strcmp(j_s(s, "deaf"), "true") || !strcmp(j_s(s, "self_deaf"), "true");
        const J *m = j_get(s, "member"), *u = j_get(m, "user");
        const char *name = *j_s(m, "nick") ? j_s(m, "nick") : display_name(u);
        if (*name) COPY(v->name, name);
        if (*j_s(u, "avatar")) COPY(v->avatar, j_s(u, "avatar"));
    }
    pthread_mutex_unlock(&g_gw_lock);
}

static void voice_ready(const J *d) {
    pthread_mutex_lock(&g_gw_lock);
    g_voice_count = 0;
    pthread_mutex_unlock(&g_gw_lock);
    const J *guilds = j_get(d, "guilds");
    for (const J *g = guilds ? guilds->child : NULL; g; g = g->next) {
        const char *guild = j_s(g, "id");
        const J *states = j_get(g, "voice_states"), *members = j_get(g, "members");
        for (const J *s = states ? states->child : NULL; s; s = s->next) {
            voice_put(guild, s);
            for (const J *m = members ? members->child : NULL; m; m = m->next) {
                const J *u = j_get(m, "user");
                if (strcmp(j_s(u, "id"), j_s(s, "user_id"))) continue;
                pthread_mutex_lock(&g_gw_lock);
                for (int i = 0; i < g_voice_count; i++)
                    if (!strcmp(g_voice[i].user, j_s(u, "id")) && !strcmp(g_voice[i].guild, guild))
                        {
                        COPY(g_voice[i].name, *j_s(m, "nick") ? j_s(m, "nick") : display_name(u));
                        COPY(g_voice[i].avatar, j_s(u, "avatar"));
                    }
                pthread_mutex_unlock(&g_gw_lock);
            }
        }
    }
}

/* How many are in a voice channel; names (may be NULL) gets "A, B, C". */
static int voice_in(const char *channel, char *names, size_t n) {
    int count = 0;
    size_t len = 0;
    if (names) names[0] = 0;
    pthread_mutex_lock(&g_gw_lock);
    for (int i = 0; i < g_voice_count; i++) {
        if (strcmp(g_voice[i].channel, channel)) continue;
        count++;
        if (!names || len + 1 >= n) continue;
        const Person *p = g_voice[i].name[0] ? NULL : person_by_id(g_voice[i].user);
        const char *who = g_voice[i].name[0] ? g_voice[i].name : p ? p->name : "Someone";
        len += snprintf(names + len, n - len, "%s%s%s", len ? ", " : "", who, g_voice[i].muted ? " (muted)" : "");
    }
    pthread_mutex_unlock(&g_gw_lock);
    return count;
}

/* A copy of who is in a channel, for drawing. */
static int voice_list(const char *channel, Voice *out, int max) {
    int n = 0;
    pthread_mutex_lock(&g_gw_lock);
    for (int i = 0; i < g_voice_count && n < max; i++)
        if (!strcmp(g_voice[i].channel, channel)) out[n++] = g_voice[i];
    pthread_mutex_unlock(&g_gw_lock);
    return n;
}

/* Join (or, with an empty channel, leave) a call. Sent by the gateway thread. */
static int g_call_mute, g_call_deaf;
static void gw_call(const char *guild, const char *channel, int muted, int deaf) {
    pthread_mutex_lock(&g_gw_lock);
    if (strcmp(g_call.channel, channel)) g_call.session[0] = g_call.token[0] = g_call.endpoint[0] = 0;
    COPY(g_call.guild, guild); COPY(g_call.channel, channel);
    g_call_mute = muted; g_call_deaf = deaf;
    g_call.send = 1; g_call.want = channel[0] != 0; g_call.at = SDL_GetTicks();
    pthread_mutex_unlock(&g_gw_lock);
}

/* -------------------------------- the socket ------------------------------ */
static int gw_send(const char *s) {
    size_t len = strlen(s), done = 0;
    Uint32 start = SDL_GetTicks();
    while (done < len) {
        size_t sent = 0;
        CURLcode rc = curl_ws_send(GW.c, s + done, len - done, &sent, 0, CURLWS_TEXT);
        done += sent;
        if (rc != CURLE_OK && rc != CURLE_AGAIN) return 0;
        if (SDL_GetTicks() - start > 5000) return 0;
        if (done < len) SDL_Delay(10);
    }
    return 1;
}
static int gw_send(const char *s);
static int gw_voice_state(void) {
    char s[256], guild[32] = "null", channel[32] = "null";
    pthread_mutex_lock(&g_gw_lock);
    int send = g_call.send;
    g_call.send = 0;
    if (g_call.guild[0]) snprintf(guild, sizeof guild, "\"%s\"", g_call.guild);
    if (g_call.channel[0]) snprintf(channel, sizeof channel, "\"%s\"", g_call.channel);
    snprintf(s, sizeof s, "{\"op\":4,\"d\":{\"guild_id\":%s,\"channel_id\":%s,\"self_mute\":%s,\"self_deaf\":%s}}",
             guild, channel, g_call_mute ? "true" : "false", g_call_deaf ? "true" : "false");
    pthread_mutex_unlock(&g_gw_lock);
    return !send || gw_send(s);
}
static int gw_beat(void) {
    char s[64];
    if (GW.seq) snprintf(s, sizeof s, "{\"op\":1,\"d\":%lld}", GW.seq);
    else snprintf(s, sizeof s, "{\"op\":1,\"d\":null}");
    GW.next_beat = SDL_GetTicks() + GW.every;
    GW.acked = 0;
    return gw_send(s);
}
/* Resumes the last session if there is one, else signs in. Never log either. */
static int gw_hello(void) {
    char token[sizeof g_token * 6 + 1], s[sizeof token + 320];
    json_escape(g_token, token);
    if (GW.session[0])
        snprintf(s, sizeof s, "{\"op\":6,\"d\":{\"token\":\"%s\",\"session_id\":\"%s\",\"seq\":%lld}}", token, GW.session, GW.seq);
    else
        snprintf(s, sizeof s, "{\"op\":2,\"d\":{\"token\":\"%s\",\"properties\":{\"os\":\"Linux\",\"browser\":\"PadChat\",\"device\":\"PS5\"},"
                              "\"compress\":false}}", token);
    return gw_send(s);
}

/* The token only ever goes to Discord, whatever address a reply names. */
static int gw_trusted(const char *url) {
    if (!strncmp(url, GATEWAY_URL, strlen(GATEWAY_URL))) return 1;
    if (strncmp(url, "wss://", 6)) return 0;
    size_t host = strcspn(url + 6, "/?:");
    return host > 11 && !strncmp(url + 6 + host - 11, ".discord.gg", 11);
}

/* One message from Discord. 0 = drop this connection. */
static int gw_message(const char *text) {
    J *m = j_parse(text);
    if (!m) return 0;
    int op = atoi(j_s(m, "op")), keep = 1;
    const J *d = j_get(m, "d");
    if (*j_s(m, "s")) GW.seq = atoll(j_s(m, "s"));
    if (op == 10) {
        int ms = atoi(j_s(d, "heartbeat_interval"));
        GW.every = ms >= 100 ? (Uint32)ms : 41250;
        GW.next_beat = SDL_GetTicks() + GW.every;
        GW.acked = 1;
        keep = gw_hello();
    } else if (op == 11) GW.acked = 1;
    else if (op == 1) keep = gw_beat();
    else if (op == 7) keep = 0; /* please reconnect */
    else if (op == 9) { /* session over: sign in afresh after a pause */
        if (d && d->str && strcmp(d->str, "true")) { GW.session[0] = 0; GW.seq = 0; }
        SDL_Delay(2000);
        keep = 0;
    } else if (op == 0) {
        const char *t = j_s(m, "t");
        if (!strcmp(t, "READY")) {
            COPY(GW.session, j_s(d, "session_id"));
            COPY(GW.resume, j_s(d, "resume_gateway_url"));
            voice_ready(d);
            GW.ready = 1;
            plog("live connection ready");
        } else if (!strcmp(t, "RESUMED")) GW.ready = 1;
        else if (!strcmp(t, "VOICE_STATE_UPDATE")) {
            voice_put(j_s(d, "guild_id"), d);
            if (!strcmp(j_s(d, "user_id"), g_me_id)) {
                pthread_mutex_lock(&g_gw_lock);
                if (g_call.want && !strcmp(j_s(d, "channel_id"), g_call.channel)) COPY(g_call.session, j_s(d, "session_id"));
                pthread_mutex_unlock(&g_gw_lock);
            }
        } else if (!strcmp(t, "VOICE_SERVER_UPDATE")) {
            pthread_mutex_lock(&g_gw_lock);
            const char *where = j_s(d, "guild_id")[0] ? j_s(d, "guild_id") : j_s(d, "channel_id");
            if (g_call.want && (!*where || !strcmp(where, g_call.guild[0] ? g_call.guild : g_call.channel))) {
                COPY(g_call.token, j_s(d, "token")); COPY(g_call.endpoint, j_s(d, "endpoint"));
            }
            pthread_mutex_unlock(&g_gw_lock);
        }
        else if (!strcmp(t, "MESSAGE_CREATE")) {
            pthread_mutex_lock(&g_gw_lock);
            if (!strcmp(j_s(d, "channel_id"), g_gw_open)) atomic_store(&g_gw_newmsg, 1);
            pthread_mutex_unlock(&g_gw_lock);
        }
        atomic_store(&g_dirty, 1);
    }
    j_free(m);
    return keep;
}

/* One connection until it drops. Returns the close code, or 0. */
static int gw_session(void) {
    char url[240];
    snprintf(url, sizeof url, "%s" GW_QUERY, GW.session[0] && gw_trusted(GW.resume) ? GW.resume : GATEWAY_URL);
    GW.c = curl_easy_init();
    if (!GW.c) return 0;
    console_curl_setup(GW.c);
    struct curl_slist *h = curl_slist_append(NULL, "Origin: https://discord.com");
    curl_easy_setopt(GW.c, CURLOPT_URL, url);
    curl_easy_setopt(GW.c, CURLOPT_HTTPHEADER, h);
    curl_easy_setopt(GW.c, CURLOPT_CONNECT_ONLY, 2L);
    curl_easy_setopt(GW.c, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(GW.c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(GW.c, CURLOPT_USERAGENT, "PadChat/0.2 (PS5 homebrew; +unofficial)");
    if (access(CA_FILE, R_OK) == 0) curl_easy_setopt(GW.c, CURLOPT_CAINFO, CA_FILE);

    int code = 0;
    char *buf = NULL;
    size_t len = 0, cap = 0;
    CURLcode rc = curl_easy_perform(GW.c);
    if (rc != CURLE_OK) plog("live connection failed: %s", curl_easy_strerror(rc));
    GW.every = 0;
    Uint32 opened = SDL_GetTicks();
    while (rc == CURLE_OK && !atomic_load(&g_quit)) {
        if (GW.every && SDL_TICKS_PASSED(SDL_GetTicks(), GW.next_beat)) {
            if (!GW.acked || !gw_beat()) break; /* a silent connection is a dead one */
        }
        if (!GW.every && SDL_GetTicks() - opened > 15000) break;
        if (GW.ready && !gw_voice_state()) break;
        if (cap - len < 16384) {
            size_t more = cap ? cap * 2 : 65536;
            char *grown = more <= GW_MAX_MESSAGE ? realloc(buf, more) : NULL;
            if (!grown) { plog("live connection: message too large"); break; }
            buf = grown; cap = more;
        }
        size_t got = 0;
        const struct curl_ws_frame *meta = NULL;
        CURLcode r = curl_ws_recv(GW.c, buf + len, cap - len - 1, &got, &meta);
        if (r == CURLE_AGAIN) { SDL_Delay(30); continue; }
        if (r != CURLE_OK || !meta) break;
        if (meta->flags & CURLWS_CLOSE) {
            code = got >= 2 ? (unsigned char)buf[len] << 8 | (unsigned char)buf[len + 1] : 0;
            break;
        }
        if (!(meta->flags & (CURLWS_TEXT | CURLWS_CONT))) continue;
        len += got;
        if (meta->bytesleft || (meta->flags & CURLWS_CONT)) continue;
        buf[len] = 0;
        len = 0;
        if (!gw_message(buf)) break;
    }
    free(buf);
    curl_slist_free_all(h);
    curl_easy_cleanup(GW.c);
    GW.c = NULL;
    return code;
}

static void *gw_thread(void *arg) {
    (void)arg;
    unsigned wait = 1000;
    while (!atomic_load(&g_quit)) {
        GW.ready = 0;
        int code = gw_session();
        if (code) plog("live connection closed, code %d", code);
        /* bad token or a request Discord will never accept: trying again cannot help */
        if (code == 4004 || (code >= 4010 && code <= 4014)) break;
        if (code == 4007 || code == 4009) { GW.session[0] = 0; GW.seq = 0; }
        wait = GW.ready ? 1000 : wait < 30000 ? wait * 2 : 60000;
        for (unsigned t = 0; t < wait && !atomic_load(&g_quit); t += 100) SDL_Delay(100);
    }
    return NULL;
}

static void gw_start(void) {
    static int started;
    pthread_t t;
    if (started || !g_token[0]) return;
    started = !pthread_create(&t, NULL, gw_thread, NULL);
    if (started) pthread_detach(t);
}
/* Called every frame from the main loop. */
static void gw_tick(void) {
    pthread_mutex_lock(&g_gw_lock);
    if (strcmp(g_gw_open, g_open_id)) COPY(g_gw_open, g_open_id);
    pthread_mutex_unlock(&g_gw_lock);
    if (atomic_exchange(&g_gw_newmsg, 0)) g_refresh_at = SDL_GetTicks();
}
