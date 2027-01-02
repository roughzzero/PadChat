/* What PadChat has loaded: servers, channel lists, messages, friends. Everything here
 * is only touched from the main loop; the network workers hand their answers back
 * through net_pump(). Anything already seen is shown at once and refreshed behind. */
enum { L_NONE, L_LOADING, L_OK, L_FAILED };
typedef struct { int state, fails; Uint32 retry_at; char why[160]; } Load;

static int load_due(const Load *l) {
    return l->state == L_NONE || (l->state == L_FAILED && SDL_TICKS_PASSED(SDL_GetTicks(), l->retry_at));
}
static void load_result(Load *l, const Job *j) {
    if (job_ok(j)) { l->state = L_OK; l->fails = 0; return; }
    l->state = L_FAILED;
    if (l->fails < 4) l->fails++;
    /* a refusal will not change by asking again soon */
    l->retry_at = SDL_GetTicks() + (j->status >= 400 && j->status < 429 ? 3600000u : 2000u << l->fails);
    job_error(j, l->why, sizeof l->why);
}

/* ------------------------------ you and servers --------------------------- */
static Load g_me_load, g_guild_load;

static void me_done(Job *j) {
    load_result(&g_me_load, j);
    if (!job_ok(j)) return;
    COPY(g_me_name, display_name(j->json)); COPY(g_me_username, j_s(j->json, "username"));
    COPY(g_me_id, j_s(j->json, "id")); COPY(g_me_avatar, j_s(j->json, "avatar"));
    person_add(j->json);
}
static void guilds_done(Job *j) {
    load_result(&g_guild_load, j);
    if (!job_ok(j) || !j->json) return;
    g_guild_count = 0;
    for (J *o = j->json->child; o && g_guild_count < MAX_GUILDS; o = o->next) {
        Guild *g = &g_guilds[g_guild_count++];
        COPY(g->id, j_s(o, "id")); COPY(g->name, j_s(o, "name")); COPY(g->icon, j_s(o, "icon"));
    }
}

/* ------------------------------ channel lists ----------------------------- */
typedef struct { Load load; Channel *ch; int n; } List;
static List g_lists[MAX_GUILDS + 1]; /* 0 = DMs */

/* voice channels sit under the text channels, as in Discord */
static int by_pos(const void *a, const void *b) { const Channel *x = a, *y = b; return x->voice != y->voice ? x->voice - y->voice : x->pos - y->pos; }
static int by_recent(const void *a, const void *b) { const Channel *x = a, *y = b; return (x->last < y->last) - (x->last > y->last); }

static void tidy_name(char *s); /* drops what the font cannot draw */
static void parse_channel(Channel *c, const J *o) {
    memset(c, 0, sizeof *c);
    int type = atoi(j_s(o, "type"));
    COPY(c->id, j_s(o, "id")); COPY(c->name, j_s(o, "name")); c->pos = atoi(j_s(o, "position"));
    tidy_name(c->name);
    if (type == 1 || type == 3) {
        J *r = j_get(o, "recipients"), *u = r ? r->child : NULL;
        c->group = type == 3;
        c->last = strtoull(j_s(o, "last_message_id"), NULL, 10);
        for (J *x = u; x; x = x->next) person_add(x);
        if (type == 1 && u) { COPY(c->name, display_name(u)); COPY(c->user, j_s(u, "id")); COPY(c->avatar, j_s(u, "avatar")); COPY(c->username, j_s(u, "username")); }
        else if (!c->name[0]) COPY(c->name, u ? display_name(u) : "Group chat");
    }
}
/* Puts the Friends row first, then DMs or a server's channels grouped by category. */
static int build_list(const J *a, int slot, Channel *out) {
    static Channel raw[MAX_CHANNELS], cats[100];
    static char parent[MAX_CHANNELS][24];
    const char *guild = slot ? g_guilds[slot - 1].id : "";
    int n = 0, nc = 0, count = 0;
    for (J *o = a ? a->child : NULL; o && n < MAX_CHANNELS - 1; o = o->next) {
        Channel c;
        int type = atoi(j_s(o, "type"));
        parse_channel(&c, o);
        if (slot && type != 4) name_add(c.id, c.name, guild, 0);
        if (slot && type == 4) { if (nc < 100) { c.category = 1; cats[nc++] = c; } continue; }
        if (slot && type != 0 && type != 5 && type != 2) continue;
        c.voice = type == 2;
        COPY(parent[n], j_s(o, "parent_id"));
        raw[n++] = c;
    }
    if (!slot) {
        qsort(raw, n, sizeof *raw, by_recent);
        memset(&out[0], 0, sizeof out[0]);
        COPY(out[0].id, "friends"); COPY(out[0].name, "Friends"); out[0].category = 2;
        memcpy(out + 1, raw, n * sizeof *raw);
        return n + 1;
    }
    qsort(cats, nc, sizeof *cats, by_pos);
    for (int k = -1; k < nc; k++) {
        int start = count;
        if (k >= 0 && count < MAX_CHANNELS) out[count++] = cats[k];
        int first = count;
        for (int i = 0; i < n && count < MAX_CHANNELS; i++)
            if (!strcmp(parent[i], k < 0 ? "" : cats[k].id)) out[count++] = raw[i];
        qsort(out + first, count - first, sizeof *raw, by_pos);
        if (k >= 0 && count == first) count = start; /* empty category */
    }
    return count;
}
static void list_show(int slot);
static void list_done(Job *j) {
    static Channel built[MAX_CHANNELS];
    int slot = j->arg;
    List *l = &g_lists[slot];
    load_result(&l->load, j);
    if (!job_ok(j)) return;
    int n = build_list(j->json, slot, built);
    Channel *ch = realloc(l->ch, (n ? n : 1) * sizeof *ch);
    if (!ch) return;
    memcpy(ch, built, n * sizeof *ch);
    l->ch = ch; l->n = n;
    if (g_shown == slot) list_show(slot);
}
static void list_fetch(int slot) {
    List *l = &g_lists[slot];
    if (l->load.state == L_LOADING || (slot && slot > g_guild_count)) return;
    Job *j = slot ? job_new("GET", list_done, "/guilds/%s/channels", g_guilds[slot - 1].id)
                  : job_new("GET", list_done, "/users/@me/channels");
    if (!j) return;
    j->arg = slot; l->load.state = L_LOADING;
    job_submit(j);
}
/* Copies a cached list to the screen, keeping the cursor on the same channel. */
static void list_show(int slot) {
    char at[24] = "";
    if (g_shown == slot && g_sel < g_channel_count) COPY(at, g_channels[g_sel].id);
    g_shown = slot;
    List *l = &g_lists[slot];
    g_channel_count = l->n;
    if (l->n) memcpy(g_channels, l->ch, l->n * sizeof *g_channels);
    else if (!slot) { /* Friends works even before the DMs arrive */
        memset(&g_channels[0], 0, sizeof g_channels[0]);
        COPY(g_channels[0].id, "friends"); COPY(g_channels[0].name, "Friends"); g_channels[0].category = 2;
        g_channel_count = 1;
    }
    g_sel = 0;
    for (int i = 0; i < g_channel_count; i++) if (at[0] && !strcmp(g_channels[i].id, at)) g_sel = i;
    while (g_sel < g_channel_count - 1 && g_channels[g_sel].category == 1) g_sel++;
}
static void roles_done(Job *j) {
    if (!job_ok(j) || !j->json) return;
    for (J *o = j->json->child; o; o = o->next) name_add(j_s(o, "id"), j_s(o, "name"), j->extra, 1);
}
static void roles_fetch(const char *guild) {
    static char asked[MAX_GUILDS][24]; static int n;
    for (int i = 0; i < n; i++) if (!strcmp(asked[i], guild)) return;
    if (n < MAX_GUILDS) COPY(asked[n++], guild);
    Job *j = job_new("GET", roles_done, "/guilds/%s/roles", guild);
    if (!j) return;
    snprintf(j->extra, sizeof j->extra, "%s", guild);
    job_submit(j);
}

/* -------------------------------- messages -------------------------------- */
#define MEDIA_PROXY ".discordapp.net/"
static long long to_min(int y, int m, int d, int hh, int mm);

/* Adds an inline picture from an attachment or image embed; 0 if it can't be shown. */
static int add_pic(Msg *m, const J *o) {
    const char *u = j_s(o, "proxy_url");
    int w = atoi(j_s(o, "width")), h = atoi(j_s(o, "height"));
    const char *host = strncmp(u, "https://", 8) ? NULL : strstr(u + 8, MEDIA_PROXY);
    if (m->npics >= MAX_PICS || w <= 0 || h <= 0 || !host || host > strchr(u + 8, '/') || strlen(u) > 520) return 0;
    Pic *p = &m->pic[m->npics++];
    snprintf(p->url, sizeof p->url, "%s", u); /* sized and made PNG in fit_pics */
    p->w = w; p->h = h;
    return 1;
}
/* One picture is shown large, several as a two-column grid. */
static void fit_pics(Msg *m) {
    int mw = m->npics > 1 ? 260 : 520, mh = m->npics > 1 ? 200 : 320;
    for (int i = 0; i < m->npics; i++) {
        Pic *p = &m->pic[i];
        double k = 1, kw = (double)mw / p->w, kh = (double)mh / p->h;
        if (kw < k) k = kw;
        if (kh < k) k = kh;
        p->w = (int)(p->w * k); p->h = (int)(p->h * k);
        if (p->w < 1) p->w = 1;
        if (p->h < 1) p->h = 1;
        size_t n = strlen(p->url);
        const char *sep = p->url[n - 1] == '?' || p->url[n - 1] == '&' ? "" : strchr(p->url, '?') ? "&" : "?";
        snprintf(p->url + n, sizeof p->url - n, "%sformat=png&width=%d&height=%d", sep, p->w, p->h);
    }
}
static void parse_message(Msg *m, const J *o) {
    memset(m, 0, sizeof *m);
    J *u = j_get(o, "author"), *men = j_get(o, "mentions");
    person_add(u);
    for (J *x = men ? men->child : NULL; x; x = x->next) {
        person_add(x);
        if (!strcmp(j_s(x, "id"), g_me_id)) m->pings = 1;
    }
    if (!strcmp(j_s(o, "mention_everyone"), "true")) m->pings = 1;
    COPY(m->id, j_s(o, "id")); COPY(m->author, display_name(u)); COPY(m->uid, j_s(u, "id")); COPY(m->avatar, j_s(u, "avatar"));
    COPY(m->username, j_s(u, "username"));
    int y, mo, d, hh, mm;
    J *ref = j_get(o, "referenced_message"), *em = j_get(o, "embeds");
    if (ref && ref->type == 'o') {
        char body[200] = "", plain[200];
        add_text(body, sizeof body, j_s(ref, "content"), j_get(ref, "mentions"));
        strip_marks(body, plain, sizeof plain);
        snprintf(m->reply, sizeof m->reply, "@%.60s  %.120s", display_name(j_get(ref, "author")), plain);
    }
    for (char *q = m->reply; *q; q++) if (*q == '\n') *q = ' ';
    if (em && em->child) { COPY(m->eprov, j_s(j_get(em->child, "provider"), "name")); COPY(m->etitle, j_s(em->child, "title")); COPY(m->edesc, j_s(em->child, "description")); }
    if (sscanf(j_s(o, "timestamp"), "%d-%d-%dT%d:%d", &y, &mo, &d, &hh, &mm) == 5) m->when = to_min(y, mo, d, hh, mm);
    add_text(m->text, sizeof m->text, j_s(o, "content"), men);
    J *att = j_get(o, "attachments");
    for (J *f = att ? att->child : NULL; f; f = f->next) {
        const char *link = j_s(f, "url");
        if (m->nfile < MAX_FILES && *link && strlen(link) < sizeof m->file[0].url) {
            Att *a = &m->file[m->nfile++];
            COPY(a->name, j_s(f, "filename")); COPY(a->url, link);
        }
        if (!strncmp(j_s(f, "content_type"), "image/", 6) && add_pic(m, f)) continue;
        add_text(m->text, sizeof m->text, m->text[0] ? "\n[file] " : "[file] ", NULL);
        add_text(m->text, sizeof m->text, j_s(f, "filename"), NULL);
    }
    for (J *x = em ? em->child : NULL; x; x = x->next) /* links that are just a picture */
        if (!strcmp(j_s(x, "type"), "image")) add_pic(m, j_get(x, "thumbnail"));
    fit_pics(m);
    if (!m->text[0] && !m->etitle[0] && !m->npics) add_text(m->text, sizeof m->text, "[embed, sticker or system message]", NULL);
}
/* Discord sends newest first; out[] ends up oldest first. */
static int parse_page(Msg *out, const J *a) {
    int count = 0;
    for (J *o = a ? a->child : NULL; o && count < PAGE_MSGS; o = o->next) parse_message(&out[count++], o);
    for (int i = 0, k = count - 1; i < k; i++, k--) { static Msg t; t = out[i]; out[i] = out[k]; out[k] = t; }
    return count;
}
static Msg g_page[PAGE_MSGS];

static Load g_chat;        /* the open channel */
static unsigned g_msg_gen; /* bumped on every channel change, so older answers are dropped */
static Uint32 g_refresh_at;
static int g_refreshing, g_older_busy, g_has_older;

/* Puts the latest page under whatever older history is already loaded. */
static void merge_latest(const J *a) {
    int n = parse_page(g_page, a), keep = 0;
    if (n == PAGE_MSGS) {
        unsigned long long first = strtoull(g_page[0].id, NULL, 10);
        while (keep < g_msg_count && strtoull(g_msgs[keep].id, NULL, 10) < first) keep++;
        if (keep == g_msg_count) keep = 0; /* no overlap: there may be a gap, start over */
    }
    if (!keep) g_has_older = n == PAGE_MSGS;
    int drop = keep + n - MAX_MSGS;
    if (drop > 0) {
        memmove(g_msgs, g_msgs + drop, (keep - drop) * sizeof *g_msgs);
        keep -= drop; g_has_older = 1; g_msgs[0].height = 0;
    }
    memcpy(g_msgs + keep, g_page, n * sizeof *g_msgs);
    g_msg_count = keep + n;
}

/* The latest page of the last few channels, so going back to one is instant. */
#define MAX_CACHED 8
static struct { char id[24]; Msg *m; int n, has_older; Uint32 used; } g_mc[MAX_CACHED];

static void cache_store(void) {
    if (!g_open_id[0] || !g_msg_count) return;
    int k = 0;
    for (int i = 0; i < MAX_CACHED; i++) {
        if (!strcmp(g_mc[i].id, g_open_id)) { k = i; break; }
        if (g_mc[i].used < g_mc[k].used) k = i;
    }
    if (!g_mc[k].m) g_mc[k].m = malloc(PAGE_MSGS * sizeof(Msg));
    if (!g_mc[k].m) return;
    int n = g_msg_count < PAGE_MSGS ? g_msg_count : PAGE_MSGS;
    memcpy(g_mc[k].m, g_msgs + g_msg_count - n, n * sizeof(Msg));
    COPY(g_mc[k].id, g_open_id);
    g_mc[k].n = n; g_mc[k].has_older = g_has_older || n < g_msg_count; g_mc[k].used = SDL_GetTicks() + 1;
}
static void cache_restore(const char *id) {
    g_msg_count = 0; g_has_older = 0;
    for (int i = 0; i < MAX_CACHED; i++)
        if (g_mc[i].m && !strcmp(g_mc[i].id, id)) {
            memcpy(g_msgs, g_mc[i].m, g_mc[i].n * sizeof(Msg));
            g_msg_count = g_mc[i].n; g_has_older = g_mc[i].has_older;
            for (int k = 0; k < g_msg_count; k++) g_msgs[k].height = 0;
        }
}

static void latest_done(Job *j) {
    if (j->gen != g_msg_gen) return; /* the chat was left or reloaded */
    g_refreshing = 0;
    load_result(&g_chat, j);
    g_refresh_at = SDL_GetTicks() + REFRESH_MS; /* counted from the answer, so requests never pile up */
    if (!job_ok(j)) {
        if (j->status == 429) g_refresh_at += (Uint32)(atof(j_s(j->json, "retry_after")) * 1000);
        else g_refresh_at = g_chat.retry_at;
        return;
    }
    char sel[24] = "";
    if (g_msg_sel >= 0 && g_msg_sel < g_msg_count) COPY(sel, g_msgs[g_msg_sel].id);
    merge_latest(j->json);
    g_msg_sel = -1; /* keep the same message selected, not the same row */
    for (int i = 0; sel[0] && i < g_msg_count; i++)
        if (!strcmp(g_msgs[i].id, sel)) g_msg_sel = i;
}
static void fetch_latest(void) {
    if (!g_open_id[0] || g_refreshing || g_rejected) return;
    Job *j = job_new("GET", latest_done, "/channels/%s/messages?limit=%d", g_open_id, PAGE_MSGS);
    if (!j) return;
    j->gen = g_msg_gen; g_refreshing = 1;
    if (g_chat.state != L_OK) g_chat.state = L_LOADING;
    job_submit(j);
}
static void older_done(Job *j) {
    if (j->gen != g_msg_gen) return;
    g_older_busy = 0;
    if (!job_ok(j)) { job_error(j, g_error, sizeof g_error); return; }
    int n = parse_page(g_page, j->json), room = MAX_MSGS - g_msg_count;
    if (n > room) n = room;
    g_has_older = n == j->arg;
    if (!n) return;
    memmove(g_msgs + n, g_msgs, g_msg_count * sizeof *g_msgs);
    memcpy(g_msgs, g_page, n * sizeof *g_msgs);
    g_msg_count += n;
    g_msgs[n].height = 0; /* it may no longer need a date line or name */
    if (g_msg_sel >= 0) g_msg_sel += n - (g_msg_sel == 0); /* step up onto the newest of the older ones */
}
static void fetch_older(void) {
    int room = MAX_MSGS - g_msg_count, limit = room < PAGE_MSGS ? room : PAGE_MSGS;
    if (!g_has_older || !g_msg_count || limit <= 0 || g_older_busy) return;
    Job *j = job_new("GET", older_done, "/channels/%s/messages?limit=%d&before=%s", g_open_id, limit, g_msgs[0].id);
    if (!j) return;
    j->gen = g_msg_gen; j->arg = limit; g_older_busy = 1;
    job_submit(j);
}

/* -------------------------------- sending --------------------------------- */
#define MAX_PENDING 6
static struct { int used; char channel[24], nonce[24], reply[24]; char *raw, shown[400]; } g_pending[MAX_PENDING];
static struct { char channel[24], reply[24], reply_name[128]; char text[sizeof g_draft]; } g_unsent;

static void send_done(Job *j) {
    int k = j->arg;
    if (!job_ok(j)) { /* give the text back to be sent again */
        job_error(j, g_error, sizeof g_error);
        char why[120]; snprintf(why, sizeof why, "%.100s", g_error);
        snprintf(g_error, sizeof g_error, "Not sent. Press Triangle to try again. %s", why);
        if (!strcmp(g_open_id, g_pending[k].channel) && !g_draft[0]) {
            COPY(g_draft, g_pending[k].raw); COPY(g_reply_id, g_pending[k].reply);
        } else if (!strcmp(g_open_id, g_pending[k].channel)) { /* something new is already typed */
            size_t n = strlen(g_draft);
            snprintf(g_draft + n, sizeof g_draft - n, " %s", g_pending[k].raw);
        } else { COPY(g_unsent.channel, g_pending[k].channel); COPY(g_unsent.text, g_pending[k].raw); COPY(g_unsent.reply, g_pending[k].reply); }
    } else if (!strcmp(g_open_id, g_pending[k].channel) && j->json) {
        int have = 0;
        for (int i = g_msg_count - 1; i >= 0; i--) if (!strcmp(g_msgs[i].id, j_s(j->json, "id"))) have = 1;
        if (!have) {
            if (g_msg_count == MAX_MSGS) { memmove(g_msgs, g_msgs + 1, (MAX_MSGS - 1) * sizeof *g_msgs); g_msg_count--; g_has_older = 1; g_msgs[0].height = 0; }
            parse_message(&g_msgs[g_msg_count++], j->json);
        }
        g_error[0] = 0;
    }
    free(g_pending[k].raw);
    memset(&g_pending[k], 0, sizeof g_pending[k]);
}
static const char *open_guild(void) { return g_open_guild; }
static int send_message(const char *typed) {
    int k = 0;
    while (k < MAX_PENDING && g_pending[k].used) k++;
    if (k == MAX_PENDING) { snprintf(g_error, sizeof g_error, "Still sending earlier messages. Wait a moment."); return 0; }
    static unsigned count;
    char *wire = to_discord(typed, open_guild());
    Job *j = job_new("POST", send_done, "/channels/%s/messages", g_open_id);
    char *esc = wire ? malloc(strlen(wire) * 6 + 1) : NULL, *body = wire ? malloc(strlen(wire) * 6 + 256) : NULL;
    if (!j || !esc || !body) { free(wire); free(j); free(esc); free(body); return 0; }
    g_pending[k].used = 1;
    COPY(g_pending[k].channel, g_open_id); COPY(g_pending[k].reply, g_reply_id);
    g_pending[k].raw = strdup(typed);
    /* the nonce lets Discord drop a repeat if the answer to the first try got lost */
    snprintf(g_pending[k].nonce, sizeof g_pending[k].nonce, "%llu", (unsigned long long)time(NULL) * 1000000ull + (SDL_GetTicks() % 1000) * 1000 + count++ % 1000);
    char preview[400] = "";
    add_text(preview, sizeof preview, wire, NULL);
    COPY(g_pending[k].shown, preview);
    json_escape(wire, esc);
    int n = sprintf(body, "{\"content\":\"%s\",\"nonce\":\"%s\",\"enforce_nonce\":true", esc, g_pending[k].nonce);
    if (g_reply_id[0]) sprintf(body + n, ",\"message_reference\":{\"message_id\":\"%s\",\"fail_if_not_exists\":false}}", g_reply_id);
    else strcpy(body + n, "}");
    free(esc); free(wire);
    j->body = body; j->arg = k; j->resend = 1;
    job_submit(j);
    g_reply_id[0] = 0; g_msg_sel = -1; g_scroll = 0;
    return 1;
}

/* -------------------------------- friends --------------------------------- */
enum { R_NONE, R_FRIEND = 1, R_BLOCKED = 2, R_INCOMING = 3, R_OUTGOING = 4 };
#define MAX_RELATIONS 1000
typedef struct { char id[24], name[128], username[64], avatar[48]; int type; } Relation;
static Relation g_rel[MAX_RELATIONS];
static int g_rel_count;
static Load g_rel_load;
static Uint32 g_rel_at;
static char g_friend_note[160]; /* result of the last friend action */
static int g_friend_note_bad;

static int relation_of(const char *id) {
    for (int i = 0; i < g_rel_count; i++) if (!strcmp(g_rel[i].id, id)) return g_rel[i].type;
    return R_NONE;
}
static int incoming_count(void) {
    int n = 0;
    for (int i = 0; i < g_rel_count; i++) n += g_rel[i].type == R_INCOMING;
    return n;
}
static int by_name(const void *a, const void *b) { return strcasecmp(((const Relation *)a)->name, ((const Relation *)b)->name); }
static void rel_done(Job *j) {
    load_result(&g_rel_load, j);
    g_rel_at = SDL_GetTicks() + (job_ok(j) ? 30000u : 10000u);
    if (!job_ok(j) || !j->json) return;
    g_rel_count = 0;
    for (J *o = j->json->child; o && g_rel_count < MAX_RELATIONS; o = o->next) {
        J *u = j_get(o, "user");
        Relation *r = &g_rel[g_rel_count++];
        person_add(u);
        COPY(r->id, j_s(o, "id")); COPY(r->name, display_name(u)); COPY(r->username, j_s(u, "username"));
        COPY(r->avatar, j_s(u, "avatar")); r->type = atoi(j_s(o, "type"));
    }
    qsort(g_rel, g_rel_count, sizeof *g_rel, by_name);
}
static void rel_fetch(void) {
    if (g_rel_load.state == L_LOADING || g_rejected) return;
    Job *j = job_new("GET", rel_done, "/users/@me/relationships");
    if (!j) return;
    g_rel_load.state = L_LOADING;
    job_submit(j);
}
static char g_friend_name[64]; /* the Add Friend box */
static void friend_note(const char *s, int bad) { snprintf(g_friend_note, sizeof g_friend_note, "%s", s); g_friend_note_bad = bad; }
static void friend_done(Job *j) {
    if (job_ok(j)) friend_note(j->extra, 0);
    else { char why[160]; job_error(j, why, sizeof why); friend_note(why, 1); }
    if (job_ok(j) && !strcmp(j->method, "POST")) g_friend_name[0] = 0;
    rel_fetch();
}
static void friend_job(Job *j, const char *ok_text) {
    if (!j) return;
    snprintf(j->extra, sizeof j->extra, "%.63s", ok_text);
    friend_note("Working...", 0);
    job_submit(j);
}
static void friend_accept(const char *id) {
    Job *j = job_new("PUT", friend_done, "/users/@me/relationships/%s", id);
    if (j) j->body = strdup("{}");
    friend_job(j, "Friend request accepted.");
}
static void friend_remove(const char *id, const char *ok_text) {
    friend_job(job_new("DELETE", friend_done, "/users/@me/relationships/%s", id), ok_text);
}
/* By username, as typed in Add Friend. */
static void friend_request(const char *typed) {
    char name[40]; size_t n = 0;
    while (*typed == ' ' || *typed == '@') typed++;
    for (; *typed && *typed != ' ' && n + 1 < sizeof name; typed++) name[n++] = (char)tolower((unsigned char)*typed);
    name[n] = 0;
    if (n < 2 || n > 32 || strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789_.") != n) {
        friend_note("A username is 2 to 32 letters, numbers, dots or underscores.", 1);
        return;
    }
    Job *j = job_new("POST", friend_done, "/users/@me/relationships");
    if (!j) return;
    char body[96];
    snprintf(body, sizeof body, "{\"username\":\"%s\",\"discriminator\":null}", name);
    j->body = strdup(body);
    char ok[64]; snprintf(ok, sizeof ok, "Friend request sent to %s.", name);
    friend_job(j, ok);
}
