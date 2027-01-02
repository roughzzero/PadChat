/* The Friends page, the people panel, the profile card and the message menu. */

/* A bright outline around whatever the controller is on. */
static void focus_ring(SDL_Renderer *r, int x, int y, int w, int h, int rad, SDL_Color inside) {
    round_rect(r, x - 3, y - 3, w + 6, h + 6, rad + 3, ACCENT);
    round_rect(r, x, y, w, h, rad, inside);
}
static void badge(SDL_Renderer *r, int n, int x, int y) {
    if (n <= 0) return;
    char s[8]; snprintf(s, sizeof s, n > 99 ? "99+" : "%d", n);
    int w = text_w(FS, s) + 10; if (w < 22) w = 22;
    round_rect(r, x - w / 2, y - 11, w, 22, 11, ERR);
    text(r, FS, s, x - text_w(FS, s) / 2, y - 9, 0, RGB(255,255,255));
}
static void button(SDL_Renderer *r, int x, int y, int w, const char *label, int cur, SDL_Color fill_) {
    if (cur) round_rect(r, x - 3, y - 3, w + 6, 52, 11, TEXT);
    round_rect(r, x, y, w, 46, 8, fill_);
    text(r, FB, label, x + w / 2 - text_w(FB, label) / 2, y + 11, w - 16, RGB(255,255,255));
}

/* ------------------------------ friends page ------------------------------ */
enum { FT_ALL, FT_PENDING, FT_ADD, FT_COUNT };
static const char *FT_NAME[] = {"All", "Pending", "Add Friend"};
static int g_ftab, g_fsel = -1; /* -1: on the tabs */

static int friend_rows(int *out) {
    int n = 0;
    if (g_ftab == FT_ALL) for (int i = 0; i < g_rel_count; i++) if (g_rel[i].type == R_FRIEND) out[n++] = i;
    if (g_ftab == FT_PENDING) {
        for (int i = 0; i < g_rel_count; i++) if (g_rel[i].type == R_INCOMING) out[n++] = i;
        for (int i = 0; i < g_rel_count; i++) if (g_rel[i].type == R_OUTGOING) out[n++] = i;
    }
    return n;
}
static void draw_friends(SDL_Renderer *r, int x0, int x1) {
    static int rows[MAX_RELATIONS];
    int n = friend_rows(rows), focused = g_focus == F_CHAT;
    if (g_fsel >= (g_ftab == FT_ADD ? 2 : n)) g_fsel = (g_ftab == FT_ADD ? 2 : n) - 1;
    fill(r, x0, TOP, x1 - x0, H - TOP, BG_CHAT);
    text(r, FB, "Friends", x0 + 20, TOP + 14, 0, TEXT);
    int x = x0 + 130;
    for (int i = 0; i < FT_COUNT; i++) {
        int w = text_w(FB, FT_NAME[i]) + 28, cur = g_ftab == i;
        SDL_Color bg = i == FT_ADD ? ACCENT : cur ? BG_RAISE : BG_CHAT;
        if (focused && cur && g_fsel < 0) focus_ring(r, x, TOP + 8, w, 32, 8, bg);
        else round_rect(r, x, TOP + 8, w, 32, 8, bg);
        text(r, FB, FT_NAME[i], x + 14, TOP + 13, 0, i == FT_ADD ? RGB(255,255,255) : cur ? TEXT : DIM);
        if (i == FT_PENDING) badge(r, incoming_count(), x + w, TOP + 12);
        x += w + 16;
    }
    fill(r, x0, TOP + 48, x1 - x0, 1, LINE);
    const int cx = x0 + 32, cw = x1 - x0 - 64 < 1000 ? x1 - x0 - 64 : 1000;
    if (g_ftab == FT_ADD) {
        text(r, FM, "Add Friend", cx, TOP + 76, 0, TEXT);
        text(r, F, "You can add friends with their Discord usernames.", cx, TOP + 114, cw, DIM);
        if (focused && g_fsel == 0) focus_ring(r, cx, TOP + 152, cw, 62, 10, BG_INPUT);
        else box(r, cx, TOP + 152, cw, 62, 10, BG_INPUT);
        text(r, F, g_friend_name[0] ? g_friend_name : "Enter a username", cx + 18, TOP + 170, cw - 36, g_friend_name[0] ? TEXT : DIM);
        button(r, cx, TOP + 234, 260, "Send Friend Request", focused && g_fsel == 1, g_friend_name[0] ? ACCENT : BG_RAISE);
        if (g_friend_note[0]) wrap(r, g_friend_note, cx, TOP + 304, cw, 3);
        return;
    }
    char head[64];
    snprintf(head, sizeof head, "%s - %d", g_ftab == FT_ALL ? "All friends" : "Pending", n);
    text(r, FS, head, cx, TOP + 66, 0, DIM);
    if (g_friend_note[0]) text(r, FS, g_friend_note, cx + 220, TOP + 66, cw - 220, g_friend_note_bad ? ERR : DIM);
    if (!n) {
        const char *s = g_rel_load.state == L_FAILED ? g_rel_load.why : g_rel_load.state != L_OK && !g_rel_count ? "Loading..."
                      : g_ftab == FT_ALL ? "No friends here yet. Use Add Friend." : "No pending friend requests.";
        text(r, F, s, cx, TOP + 110, cw, DIM);
        return;
    }
    const int rowh = 62, top = TOP + 96, vis = (H - 70 - top) / rowh;
    int first = clampi(g_fsel - vis / 2, 0, n > vis ? n - vis : 0);
    for (int i = first; i < n && i < first + vis; i++) {
        Relation *q = &g_rel[rows[i]];
        int y = top + (i - first) * rowh;
        fill(r, cx, y, cw, 1, LINE);
        if (focused && i == g_fsel) focus_ring(r, cx - 10, y + 5, cw + 20, rowh - 8, 8, BG_RAISE);
        avatar(r, "avatars", q->id, q->avatar, q->name, cx, y + 11, 40);
        text(r, FB, q->name, cx + 54, y + 11, cw - 300, TEXT);
        text(r, FS, q->type == R_INCOMING ? "Incoming friend request" : q->type == R_OUTGOING ? "Outgoing friend request" : q->username,
             cx + 54, y + 36, cw - 300, DIM);
        if (q->type == R_INCOMING) text(r, FS, "Accept / Ignore", cx + cw - text_w(FS, "Accept / Ignore"), y + 22, 0, ACCENT);
    }
}

/* ------------------------------ people panel ------------------------------ */
/* Discord only gives the full member list over its gateway, so this lists the
 * people who wrote in the messages that are loaded. */
#define MAX_HERE 60
typedef struct { char id[24], name[128], username[64], avatar[48]; } Here;
static Here g_here[MAX_HERE];
static int g_here_count, g_psel;

static void here_build(void) {
    char at[24] = "";
    if (g_psel < g_here_count) COPY(at, g_here[g_psel].id);
    g_here_count = 0;
    for (int i = g_msg_count - 1; i >= 0 && g_here_count < MAX_HERE; i--) {
        const Msg *m = &g_msgs[i];
        int k = 0;
        while (k < g_here_count && strcmp(g_here[k].id, m->uid)) k++;
        if (k < g_here_count || !m->uid[0]) continue;
        Here *h = &g_here[g_here_count++];
        COPY(h->id, m->uid); COPY(h->name, m->author); COPY(h->username, m->username); COPY(h->avatar, m->avatar);
    }
    for (int i = 0; i < g_here_count; i++) if (at[0] && !strcmp(g_here[i].id, at)) g_psel = i;
    g_psel = clampi(g_psel, 0, g_here_count ? g_here_count - 1 : 0);
}
static void draw_people(SDL_Renderer *r, int x0) {
    fill(r, x0, TOP + 49, W - x0, H - TOP - 49, BG_SIDE);
    fill(r, x0, TOP + 49, 1, H - TOP - 49, LINE);
    char head[48]; snprintf(head, sizeof head, "In this chat - %d", g_here_count);
    text(r, FS, head, x0 + 18, TOP + 64, 0, DIM);
    const int rowh = 48, top = TOP + 92, vis = (H - 10 - top) / rowh;
    int first = clampi(g_psel - vis / 2, 0, g_here_count > vis ? g_here_count - vis : 0);
    for (int i = first; i < g_here_count && i < first + vis; i++) {
        int y = top + (i - first) * rowh;
        if (g_focus == F_PEOPLE && i == g_psel) focus_ring(r, x0 + 8, y + 2, W - x0 - 16, rowh - 6, 8, BG_RAISE);
        avatar(r, "avatars", g_here[i].id, g_here[i].avatar, g_here[i].name, x0 + 16, y + 7, 32);
        text(r, FB, g_here[i].name, x0 + 58, y + 11, W - x0 - 70, TEXT);
    }
}

/* ------------------------------ profile card ------------------------------ */
enum { A_MESSAGE, A_ADD, A_ACCEPT, A_IGNORE, A_CANCEL, A_REMOVE, A_MENTION, A_CLOSE, A_REPLY, A_PROFILE, A_NEWEST, A_SAVE };
static struct {
    int open, menu, sel, confirm, loading; /* menu: the small message menu instead */
    unsigned gen;
    char id[24], name[128], username[64], avatar[48], bio[600];
    int act[6], n;
} P;

static const char *action_label(int a) {
    static const char *s[] = {"Message", "Add Friend", "Accept Friend Request", "Ignore Request", "Cancel Request",
                              "Remove Friend", "Mention", "Close", "Reply", "View profile", "Jump to newest", "Save files"};
    return a == A_REMOVE && P.confirm ? "Press again to remove" : s[a];
}
static void profile_actions(void) {
    int was = P.sel < P.n ? P.act[P.sel] : -1;
    P.n = 0;
    if (strcmp(P.id, g_me_id)) {
        int rel = relation_of(P.id);
        if (rel == R_INCOMING) { P.act[P.n++] = A_ACCEPT; P.act[P.n++] = A_IGNORE; }
        P.act[P.n++] = A_MESSAGE;
        if (rel == R_NONE) P.act[P.n++] = A_ADD;
        if (rel == R_OUTGOING) P.act[P.n++] = A_CANCEL;
        if (rel == R_FRIEND) P.act[P.n++] = A_REMOVE;
    }
    if (g_open_id[0] && g_view == V_CHAT) P.act[P.n++] = A_MENTION;
    P.act[P.n++] = A_CLOSE;
    for (int i = 0; i < P.n; i++) if (P.act[i] == was) P.sel = i;
    P.sel = clampi(P.sel, 0, P.n - 1);
}
static void profile_done(Job *j) {
    if (j->gen != P.gen) return;
    P.loading = 0;
    if (!job_ok(j)) return; /* the card works without it */
    const char *bio = j_s(j_get(j->json, "user_profile"), "bio");
    if (!*bio) bio = j_s(j_get(j->json, "user"), "bio");
    P.bio[0] = 0;
    add_text(P.bio, sizeof P.bio, bio, NULL);
}
static void profile_open(const char *id, const char *name, const char *username, const char *avatar_) {
    unsigned gen = P.gen + 1;
    memset(&P, 0, sizeof P);
    P.open = 1; P.gen = gen;
    COPY(P.id, id); COPY(P.name, name); COPY(P.username, username); COPY(P.avatar, avatar_);
    g_friend_note[0] = 0;
    profile_actions();
    Job *j = job_new("GET", profile_done, "/users/%s/profile?with_mutual_guilds=false", id);
    if (j) { j->gen = gen; P.loading = 1; job_submit(j); }
}
static void menu_open(void) {
    unsigned gen = P.gen + 1;
    memset(&P, 0, sizeof P);
    P.open = 1; P.menu = 1; P.gen = gen;
    P.act[P.n++] = A_REPLY; P.act[P.n++] = A_PROFILE; P.act[P.n++] = A_MENTION; P.act[P.n++] = A_NEWEST;
    if (g_msg_sel >= 0 && g_msg_sel < g_msg_count && g_msgs[g_msg_sel].nfile) P.act[P.n++] = A_SAVE; P.act[P.n++] = A_CLOSE;
}
static void dim_screen(SDL_Renderer *r) {
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 150);
    SDL_Rect all = {0, 0, W, H};
    SDL_RenderFillRect(r, &all);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}
static void draw_card(SDL_Renderer *r) {
    dim_screen(r);
    if (P.menu) {
        int h = 36 + P.n * 58, x = W / 2 - 220, y = (H - h) / 2;
        box(r, x, y, 440, h, 14, BG_SIDE);
        for (int i = 0; i < P.n; i++) button(r, x + 20, y + 24 + i * 58, 400, action_label(P.act[i]), i == P.sel, i == P.sel ? ACCENT : BG_RAISE);
        return;
    }
    if (!P.confirm) profile_actions(); /* follows friend changes */
    int bio = P.bio[0] ? wrap(NULL, P.bio, 0, 0, 500, 5) : 0;
    int about = bio ? 34 + bio * g_lh + 10 : 0, note = g_friend_note[0] ? 30 : 0;
    int w = 560, h = 276 + about + note + P.n * 58 + 20, x = (W - w) / 2, y = (H - h) / 2;
    box(r, x, y, w, h, 16, BG_SIDE);
    round_rect(r, x + 1, y + 1, w - 2, 120, 16, ACCENT);
    fill(r, x + 1, y + 90, w - 2, 32, ACCENT);
    round_rect(r, x + 24, y + 60, 124, 124, 62, BG_SIDE);
    avatar(r, "avatars", P.id, P.avatar, P.name, x + 30, y + 66, 112);
    text(r, FH, P.name, x + 30, y + 192, w - 60, TEXT);
    text(r, F, P.username, x + 30, y + 236, w - 60, DIM);
    int yy = y + 276;
    if (about) {
        text(r, FS, "About me", x + 30, yy, 0, DIM);
        wrap(r, P.bio, x + 30, yy + 28, 500, 5);
        yy += about;
    }
    if (note) { text(r, FS, g_friend_note, x + 30, yy, w - 60, g_friend_note_bad ? ERR : DIM); yy += note; }
    for (int i = 0; i < P.n; i++) {
        int a = P.act[i];
        SDL_Color c = a == A_REMOVE || a == A_IGNORE || a == A_CANCEL ? ERR : i == P.sel ? ACCENT : BG_RAISE;
        button(r, x + 30, yy + i * 58, w - 60, action_label(a), i == P.sel, c);
    }
}
