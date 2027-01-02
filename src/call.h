/* Call screens: the icons in a DM header, the call view above a chat and the
 * voice panel by your name. */
enum { CB_MIC, CB_DEAF, CB_END, CB_COUNT };
static struct { int on, focus, sel, muted, deaf, dm, rang; char guild[24], channel[24], name[128], user[24], avatar[48]; } CALL;
enum { G_PHONE, G_VIDEO, G_MIC, G_HEADSET, G_HANGUP };

/* Line icons in a 32 px square centred on cx, cy; off draws a slash through. */
static void glyph(SDL_Renderer *r, int kind, int cx, int cy, SDL_Color col, int off) {
    for (int py = -16; py < 16; py++) for (int px = -16; px < 16; px++) {
        float x = px + 0.5f, y = py + 0.5f, d, e;
        if (kind == G_PHONE) { /* handset on a slant */
            d = seg(x, y, -7, -8, -5, 0) - 1; e = seg(x, y, -5, 0, 1, 6); if (e < d) d = e;
            e = seg(x, y, 1, 6, 8, 8) - 1; if (e < d) d = e;
            e = seg(x, y, -7, -8, -3, -9) - 1.5f; if (e < d) d = e;
            e = seg(x, y, 8, 8, 9, 4) - 1.5f; if (e < d) d = e;
            d -= 1;
        } else if (kind == G_HANGUP) { /* handset lying down */
            d = seg(x, y, -10, 2, -6, -3); e = seg(x, y, -6, -3, 6, -3); if (e < d) d = e;
            e = seg(x, y, 6, -3, 10, 2); if (e < d) d = e;
            d -= 2.5f;
        } else if (kind == G_VIDEO) {
            d = bar(x + 3, y, 8, 6) - 1;
            e = seg(x, y, 7, 0, 11, -5); float f = seg(x, y, 7, 0, 11, 5); if (f < e) e = f;
            f = seg(x, y, 11, -5, 11, 5); if (f < e) e = f;
            if (e - 1.8f < d) d = e - 1.8f;
        } else if (kind == G_MIC) {
            d = seg(x, y, 0, -7, 0, 0) - 4;
            e = SDL_fabsf(SDL_sqrtf(x * x + y * y) - 8) - 1.2f; if (y >= 0 && e < d) d = e;
            e = seg(x, y, 0, 8, 0, 11) - 1.2f; if (e < d) d = e;
        } else {
            d = y <= 1 ? SDL_fabsf(SDL_sqrtf(x * x + y * y) - 9) - 1.5f : 9;
            e = seg(x, y, -8.5f, 2, -8.5f, 7) - 2.5f; if (e < d) d = e;
            e = seg(x, y, 8.5f, 2, 8.5f, 7) - 2.5f; if (e < d) d = e;
        }
        if (off) { e = seg(x, y, -11, -11, 11, 11) - 1.3f; if (e < d) d = e; }
        float a = cover(d);
        if (a <= 0) continue;
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(r, col.r, col.g, col.b, (Uint8)(a * 255));
        SDL_RenderDrawPoint(r, cx + px, cy + py);
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
    }
}

static int can_call(void) { return g_view == V_CHAT && g_open_id[0] && (!g_open_guild[0] || g_open_voice); }
static int call_here(void) { return CALL.on && g_view == V_CHAT && !strcmp(CALL.channel, g_open_id); }
#define CALL_H (call_here() && CALL.dm ? 300 : 0)

/* Joins a server channel, or (no guild) a direct call. */
static void call_begin(const char *guild, const char *channel, const char *name) {
    memset(&CALL, 0, sizeof CALL);
    CALL.on = CALL.focus = CALL.muted = 1; /* calls start muted */
    CALL.sel = CB_MIC;
    CALL.dm = !guild[0];
    COPY(CALL.guild, guild); COPY(CALL.channel, channel); COPY(CALL.name, name);
    atomic_store(&g_vmuted, 1); atomic_store(&g_vdeaf, 0);
    atomic_store(&g_vstate, VC_JOINING);
    atomic_store(&g_vstop, 0);
    g_vwhy[0] = 0;
    gw_call(CALL.guild, CALL.channel, 1, 0);
}
static void call_end(void) {
    if (!CALL.on) return;
    CALL.on = CALL.focus = 0;
    gw_call(CALL.guild, "", 0, 0);
    atomic_store(&g_vstop, 1);
    atomic_store(&g_vstate, VC_OFF);
}
static void call_flags(void) {
    atomic_store(&g_vmuted, CALL.muted); atomic_store(&g_vdeaf, CALL.deaf);
    gw_call(CALL.guild, CALL.channel, CALL.muted, CALL.deaf);
}
static void rang(Job *j) { if (!job_ok(j)) job_error(j, g_error, sizeof g_error); }
/* Every frame: start the audio when Discord answers, and ring a DM once. */
static void call_tick(void) {
    static int left;
    if (CALL.on && atomic_load(&g_vstate) == VC_FAILED) { /* don't stay listed in the channel */
        if (!left) { left = 1; gw_call(CALL.guild, "", 0, 0); }
        return;
    }
    left = 0;
    if (!CALL.on || (atomic_load(&g_vstate) != VC_JOINING && atomic_load(&g_vstate) != VC_ON)) return;
    char session[96], token[128], endpoint[200];
    pthread_mutex_lock(&g_gw_lock);
    COPY(session, g_call.session); COPY(token, g_call.token); COPY(endpoint, g_call.endpoint);
    Uint32 asked = g_call.at;
    pthread_mutex_unlock(&g_gw_lock);
    if (!atomic_load(&g_vrunning) && atomic_load(&g_vstate) == VC_JOINING) {
        if (session[0] && token[0] && endpoint[0]) voice_start(CALL.guild, CALL.channel, session, token, endpoint);
        else if (SDL_GetTicks() - asked > 15000) voice_fail("Discord did not answer the join request.");
    }
    if (CALL.dm && !CALL.rang && atomic_load(&g_vstate) == VC_ON) {
        CALL.rang = 1;
        if (voice_in(CALL.channel, NULL, 0) <= 1) { /* nobody else there yet */
            Job *j = job_new("POST", rang, "/channels/%s/call/ring", CALL.channel);
            if (j && (j->body = strdup("{\"recipients\":null}"))) job_submit(j);
            else free(j);
        }
    }
}
static void call_start(void) {
    const Channel *d = open_dm();
    call_begin(g_open_guild, g_open_id, g_open_name);
    if (d) { COPY(CALL.user, d->user); COPY(CALL.avatar, d->avatar); }
}
/* L1: start a call here, or move in and out of its buttons. */
static void call_l1(void) {
    if (CALL.on && (CALL.focus || call_here() || !can_call())) CALL.focus = !CALL.focus;
    else if (can_call()) { if (atomic_load(&g_vrunning)) snprintf(g_error, sizeof g_error, "End the current call first."); else call_start(); }
}
static void call_press(int b) {
    if (b == SDL_CONTROLLER_BUTTON_B || b == SDL_CONTROLLER_BUTTON_LEFTSHOULDER) CALL.focus = 0;
    else if (b != SDL_CONTROLLER_BUTTON_A) return;
    else if (CALL.sel == CB_MIC) { CALL.muted = !CALL.muted; if (!CALL.muted) CALL.deaf = 0; call_flags(); }
    else if (CALL.sel == CB_DEAF) { CALL.deaf = !CALL.deaf; if (CALL.deaf) CALL.muted = 1; call_flags(); }
    else call_end();
}
static void call_buttons(SDL_Renderer *r, int x, int y, int w) {
    for (int i = 0; i < CB_COUNT; i++) {
        int bx = x + i * (w + 10), off = (i == CB_MIC && CALL.muted) || (i == CB_DEAF && CALL.deaf);
        SDL_Color bg = i == CB_END ? ERR : BG_RAISE;
        if (CALL.focus && CALL.sel == i) focus_ring(r, bx, y, w, 48, 10, bg);
        else round_rect(r, bx, y, w, 48, 10, bg);
        glyph(r, i == CB_MIC ? G_MIC : i == CB_DEAF ? G_HEADSET : G_HANGUP, bx + w / 2, y + 24,
              off ? ERR : RGB(255,255,255), off);
    }
}
static const char *call_status(void) {
    int s = atomic_load(&g_vstate);
    if (s == VC_FAILED) return g_vwhy;
    if (s != VC_ON) return "Connecting...";
    if (!atomic_load(&g_vmic_ok)) return "Listen only: no mic";
    if (atomic_load(&g_vsecure) == 2) return "Securing call...";
    return atomic_load(&g_vsecure) ? "Connected (encrypted)" : "Connected";
}
/* The black stage above a DM while calling. */
static void draw_call(SDL_Renderer *r, int x0, int x1) {
    const int y = TOP + 49, mid = (x0 + x1) / 2;
    fill(r, x0, y, x1 - x0, CALL_H, RGB(0,0,0));
    avatar(r, "avatars", g_me_id, g_me_avatar, g_me_name, mid - 116, y + 36, 100);
    avatar(r, "avatars", CALL.user, CALL.avatar, CALL.name + 1, mid + 16, y + 36, 100);
    const char *s = call_status();
    text(r, FS, s, mid - text_w(FS, s) / 2, y + 160, x1 - x0 - 40, RGB(180,180,190));
    call_buttons(r, mid - 125, y + 200, 76);
}
/* Above your name box while in a call. */
static void draw_call_panel(SDL_Renderer *r) {
    const int y = BOXY - 132;
    fill(r, RAIL, y, CHAT_X - RAIL, 124, BG_SIDE);
    fill(r, RAIL, y, CHAT_X - RAIL, 1, LINE);
    text(r, FB, call_status(), RAIL + 16, y + 10, 260, ACCENT);
    text(r, FS, CALL.name, RAIL + 16, y + 36, 260, DIM);
    if (!(call_here() && CALL.dm)) call_buttons(r, RAIL + 16, y + 66, 80);
}
