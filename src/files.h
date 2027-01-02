/* Sending files from the PS5's storage (R1 in a chat) and saving received ones
 * (message menu > Save files). One transfer runs at a time, on its own thread. */

#define MAX_ENTRIES 600
#define MAX_UPLOAD (500ll << 20) /* Discord's largest; smaller account limits are reported by Discord */

typedef struct { char name[256]; int dir; long long size; } Entry;
static struct {
    int open, confirm, n, sel, cut;
    char dir[768];                          /* "" is the list of drives */
    char channel[24], channel_name[128];    /* fixed when the browser opens */
    char path[1100], note[120];
    long long size;
    Entry e[MAX_ENTRIES];
} FP;

/* ------------------------------ transfers --------------------------------- */
static struct {
    int upload, count;
    char channel[24], path[1100], token[256];
    struct { char name[128], url[600]; } f[MAX_FILES];
} X;
static atomic_int g_xbusy, g_xsent, g_xpercent;
static pthread_mutex_t g_xlock = PTHREAD_MUTEX_INITIALIZER;
static char g_xnote[200];
static int g_xbad;
static Uint32 g_xnote_at;

static void xnote(int bad, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    pthread_mutex_lock(&g_xlock);
    vsnprintf(g_xnote, sizeof g_xnote, fmt, a);
    g_xbad = bad; g_xnote_at = SDL_GetTicks();
    pthread_mutex_unlock(&g_xlock);
    va_end(a);
    atomic_store(&g_dirty, 1);
}

static int xprogress(void *p, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un) {
    (void)p;
    curl_off_t total = X.upload ? ut : dt, now = X.upload ? un : dn;
    int pct = total > 0 ? (int)(now * 100 / total) : 0;
    if (atomic_exchange(&g_xpercent, pct) != pct) atomic_store(&g_dirty, 1);
    return atomic_load(&g_quit);
}

static CURL *xcurl(const char *url) {
    CURL *c = curl_easy_init();
    if (!c) return NULL;
    console_curl_setup(c);
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 90L); /* no total limit: big files are slow */
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "PadChat/0.2 (PS5 homebrew; +unofficial)");
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, xprogress);
    if (access(CA_FILE, R_OK) == 0) curl_easy_setopt(c, CURLOPT_CAINFO, CA_FILE);
    return c;
}

/* A name from the network, made safe to use inside the downloads folder. */
static void safe_name(const char *in, char *out, size_t n) {
    size_t k = 0;
    while (*in == '.' || *in == ' ') in++;
    for (; *in && k + 1 < n; in++) {
        unsigned char c = (unsigned char)*in;
        out[k++] = c < 0x20 || c == 0x7f || strchr("/\\:*?\"<>|", c) ? '_' : (char)c;
    }
    if (*in) while (k && ((unsigned char)out[k] & 0xC0) == 0x80) k--; /* not mid-character */
    out[k] = 0;
    if (!k) snprintf(out, n, "file");
}

static size_t to_file(char *p, size_t sz, size_t n, void *f) { return fwrite(p, 1, sz * n, f); }

/* 1 if saved. Never replaces a file that is already there. */
static int save_one(const char *dir, const char *url, const char *wanted) {
    if (strncmp(url, CDN "/", strlen(CDN) + 1)) return 0; /* only Discord's file server; no token sent */
    char name[120], path[300], part[320];
    safe_name(wanted, name, sizeof name);
    const char *dot = strrchr(name, '.');
    int stem = dot && dot != name ? (int)(dot - name) : (int)strlen(name);
    snprintf(path, sizeof path, "%s/%s", dir, name);
    for (int i = 1; !access(path, F_OK) && i < 1000; i++)
        snprintf(path, sizeof path, "%s/%.*s (%d)%s", dir, stem, name, i, name + stem);
    if (!access(path, F_OK)) return 0;
    snprintf(part, sizeof part, "%s.part", path);
    FILE *f = fopen(part, "wb");
    if (!f) return 0;
    CURL *c = xcurl(url);
    long status = 0;
    int ok = 0;
    if (c) {
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, to_file);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
        if (curl_easy_perform(c) == CURLE_OK) curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_cleanup(c);
        ok = status == 200;
    }
    if (fclose(f)) ok = 0; /* a full disk shows up here */
    if (ok && rename(part, path)) ok = 0;
    if (!ok) { unlink(part); plog("download failed, status %ld", status); }
    return ok;
}

static void upload_one(void) {
    char url[320], auth[300], payload[96];
    static unsigned count;
    snprintf(url, sizeof url, API_BASE "/channels/%s/messages", X.channel);
    snprintf(auth, sizeof auth, "Authorization: %s", X.token);
    snprintf(payload, sizeof payload, "{\"content\":\"\",\"nonce\":\"%llu\",\"enforce_nonce\":true}",
             (unsigned long long)time(NULL) * 1000000ull + count++);
    const char *base = strrchr(X.path, '/');
    base = base ? base + 1 : X.path;
    CURL *c = xcurl(url);
    curl_mime *form = c ? curl_mime_init(c) : NULL;
    if (!form) { if (c) curl_easy_cleanup(c); xnote(1, "Not sent. Out of memory."); return; }
    curl_mimepart *p = curl_mime_addpart(form);
    curl_mime_name(p, "payload_json");
    curl_mime_data(p, payload, CURL_ZERO_TERMINATED);
    curl_mime_type(p, "application/json");
    p = curl_mime_addpart(form);
    curl_mime_name(p, "files[0]");
    CURLcode rc = curl_mime_filedata(p, X.path);
    curl_mime_filename(p, base);
    struct curl_slist *h = curl_slist_append(NULL, auth);
    struct Buf b = {0};
    long status = 0;
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
    curl_easy_setopt(c, CURLOPT_MIMEPOST, form);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, curl_collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &b);
    if (rc == CURLE_OK && curl_easy_perform(c) == CURLE_OK) curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    if (status >= 200 && status < 300) { atomic_store(&g_xsent, 1); xnote(0, "Sent %.150s", base); }
    else if (rc != CURLE_OK) xnote(1, "Not sent. The file could not be read.");
    else if (status == 413) xnote(1, "Not sent. The file is over your Discord upload limit.");
    else if (status == 429) xnote(1, "Not sent. Rate limited, wait a moment.");
    else if (status) xnote(1, "Not sent. Discord returned error %ld.", status);
    else xnote(1, "Not confirmed. Check the chat before sending again.");
    free(b.data);
    curl_slist_free_all(h);
    curl_mime_free(form);
    curl_easy_cleanup(c);
}

static void downloads_dir(char *out, size_t n) {
    snprintf(out, n, "%s/downloads", g_data_dir);
}

static void *transfer_thread(void *arg) {
    (void)arg;
    if (X.upload) upload_one();
    else {
        char dir[64];
        downloads_dir(dir, sizeof dir);
        mkdir(dir, 0777);
        int saved = 0;
        for (int i = 0; i < X.count; i++) saved += save_one(dir, X.f[i].url, X.f[i].name);
        if (saved == X.count) xnote(0, "Saved %d file%s to %s", saved, saved == 1 ? "" : "s", dir);
        else xnote(1, "Saved %d of %d files. Check free space and the connection.", saved, X.count);
    }
    atomic_store(&g_xbusy, 0);
    atomic_store(&g_dirty, 1);
    return NULL;
}

static void transfer_start(void) {
    pthread_t t;
    atomic_store(&g_xpercent, 0);
    atomic_store(&g_xbusy, 1);
    if (pthread_create(&t, NULL, transfer_thread, NULL)) { atomic_store(&g_xbusy, 0); xnote(1, "Could not start the transfer."); }
    else pthread_detach(t);
}
static int transfer_free(void) {
    if (!atomic_load(&g_xbusy)) return 1;
    snprintf(g_error, sizeof g_error, "A file is still transferring.");
    return 0;
}

static void save_files(const Msg *m) {
    if (!m->nfile || !transfer_free()) return;
    X.upload = 0; X.count = m->nfile;
    for (int i = 0; i < m->nfile; i++) { COPY(X.f[i].name, m->file[i].name); COPY(X.f[i].url, m->file[i].url); }
    g_error[0] = 0;
    transfer_start();
}

/* ------------------------------ file browser ------------------------------ */
/* The login token must never be sendable, whatever path or link leads to it. */
static int is_secret(const char *path) {
    const char *base = strrchr(path, '/');
    struct stat a, b;
    if (!strcasecmp(base ? base + 1 : path, "padchat_token.txt")) return 1;
    return !stat(path, &a) && !stat(TOKEN_FILE, &b) && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

static void fp_add(const char *name) {
    if (name[0] == '.') return;
    char path[1100];
    struct stat st;
    snprintf(path, sizeof path, "%s/%s", FP.dir, name);
    if (stat(path, &st) || (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)) || is_secret(path)) return;
    if (FP.n == MAX_ENTRIES) { FP.cut = 1; return; }
    Entry *e = &FP.e[FP.n++];
    COPY(e->name, name); e->dir = S_ISDIR(st.st_mode); e->size = st.st_size;
}
static int by_entry(const void *a, const void *b) {
    const Entry *x = a, *y = b;
    return x->dir != y->dir ? y->dir - x->dir : strcasecmp(x->name, y->name);
}
static void fp_list(const char *dir) {
    FP.n = FP.sel = FP.cut = FP.confirm = 0;
    FP.note[0] = 0;
    COPY(FP.dir, dir);
    if (!dir[0]) { /* the places files usually are */
        char roots[14][64];
        int n = 0;
        downloads_dir(roots[n++], 64);
        COPY(roots[n], "/data"); n++;
        for (int i = 0; i < 8; i++) snprintf(roots[n++], 64, "/mnt/usb%d", i);
        for (int i = 0; i < 2; i++) snprintf(roots[n++], 64, "/mnt/ext%d", i);
        for (int i = 0; i < n; i++) {
            struct stat st;
            if (stat(roots[i], &st) || !S_ISDIR(st.st_mode)) continue;
            Entry *e = &FP.e[FP.n++];
            COPY(e->name, roots[i]); e->dir = 1; e->size = 0;
        }
        return;
    }
#ifdef __PROSPERO__ /* opendir is refused inside a PS5 title */
    static char part[1 << 16] __attribute__((aligned(8)));
    int fd = open(dir, O_RDONLY | O_DIRECTORY), n;
    if (fd < 0) { snprintf(FP.note, sizeof FP.note, "This folder cannot be opened."); return; }
    while ((n = sceKernelGetdents(fd, part, sizeof part)) > 0)
        for (int at = 0; at < n;) {
            const struct dirent *e = (const struct dirent *)(part + at);
            if (!e->d_reclen) { at = n; break; }
            fp_add(e->d_name);
            at += e->d_reclen;
        }
    close(fd);
#else
    DIR *d = opendir(dir);
    if (!d) { snprintf(FP.note, sizeof FP.note, "This folder cannot be opened."); return; }
    struct dirent *e;
    while ((e = readdir(d))) fp_add(e->d_name);
    closedir(d);
#endif
    qsort(FP.e, FP.n, sizeof *FP.e, by_entry);
}

static void fp_open(void) {
    if (!transfer_free()) return;
    FP.open = 1;
    COPY(FP.channel, g_open_id); COPY(FP.channel_name, g_open_name);
    fp_list("");
}
static void fp_up(void) {
    if (!FP.dir[0]) { FP.open = 0; return; }
    char up[768], dl[64];
    downloads_dir(dl, sizeof dl);
    COPY(up, FP.dir);
    char *s = strrchr(up, '/');
    int root = !strcmp(up, dl) || !strcmp(up, "/data") || (!strncmp(up, "/mnt/", 5) && s == up + 4);
    if (s) *s = 0;
    fp_list(root ? "" : up);
}
static void fp_move(int dy) { if (!FP.confirm && FP.n) FP.sel = clampi(FP.sel + dy, 0, FP.n - 1); }
static void fp_press(int b) {
    if (b == SDL_CONTROLLER_BUTTON_B) { if (FP.confirm) FP.confirm = 0; else fp_up(); return; }
    if (b != SDL_CONTROLLER_BUTTON_A) return;
    if (FP.confirm) {
        if (is_secret(FP.path) || !transfer_free()) { FP.open = 0; return; }
        X.upload = 1; X.count = 1;
        COPY(X.channel, FP.channel); COPY(X.path, FP.path); COPY(X.token, g_token);
        FP.open = 0;
        transfer_start();
        return;
    }
    if (FP.sel >= FP.n) return;
    const Entry *e = &FP.e[FP.sel];
    char path[1100];
    if (FP.dir[0]) snprintf(path, sizeof path, "%s/%s", FP.dir, e->name);
    else COPY(path, e->name);
    if (e->dir) {
        if (strlen(path) < sizeof FP.dir) fp_list(path);
        else snprintf(FP.note, sizeof FP.note, "This folder's path is too long.");
    } else if (e->size <= 0 || e->size > MAX_UPLOAD) {
        snprintf(FP.note, sizeof FP.note, e->size > 0 ? "Too large for Discord (over 500 MB)." : "This file is empty.");
    } else { COPY(FP.path, path); FP.size = e->size; FP.confirm = 1; FP.note[0] = 0; }
}

static void size_text(long long n, char *out, size_t len) {
    if (n >= 1 << 20) snprintf(out, len, "%.1f MB", n / 1048576.0);
    else snprintf(out, len, "%lld KB", (n + 1023) / 1024);
}
static void draw_files(SDL_Renderer *r) {
    const int x = 460, y = 120, w = 1000, h = 840, rowh = 52, top = y + 120, vis = 12;
    char line[1300], s[32];
    dim_screen(r);
    box(r, x, y, w, h, 16, BG_SIDE);
    snprintf(line, sizeof line, "Send a file to %s", FP.channel_name);
    text(r, FM, line, x + 30, y + 26, w - 60, TEXT);
    if (FP.confirm) {
        size_text(FP.size, s, sizeof s);
        text(r, F, FP.path, x + 30, top + 40, w - 60, TEXT);
        text(r, F, s, x + 30, top + 84, w - 60, DIM);
        text(r, FB, "Cross: send    Circle: back", x + 30, top + 160, w - 60, ACCENT);
        return;
    }
    text(r, FS, FP.dir[0] ? FP.dir : "Choose a place", x + 30, y + 76, w - 60, DIM);
    int first = clampi(FP.sel - vis / 2, 0, FP.n > vis ? FP.n - vis : 0);
    for (int i = first; i < FP.n && i < first + vis; i++) {
        const Entry *e = &FP.e[i];
        int yy = top + (i - first) * rowh;
        if (i == FP.sel) focus_ring(r, x + 20, yy, w - 40, rowh - 8, 8, BG_RAISE);
        snprintf(line, sizeof line, "%s%s", e->name, e->dir && FP.dir[0] ? "/" : "");
        text(r, F, line, x + 36, yy + 9, w - 220, TEXT);
        if (!e->dir) { size_text(e->size, s, sizeof s); text(r, FS, s, x + w - 36 - text_w(FS, s), yy + 12, 0, DIM); }
    }
    if (!FP.n) text(r, F, "Nothing here.", x + 30, top + 8, w - 60, DIM);
    const char *foot = FP.note[0] ? FP.note : FP.cut ? "Only the first 600 items are shown." : "Cross: open    Circle: back";
    text(r, FS, foot, x + 30, y + h - 44, w - 60, FP.note[0] ? ERR : DIM);
}

/* Progress, then the result for a few seconds. */
static void draw_transfer(SDL_Renderer *r) {
    char s[200] = "";
    int bad = 0;
    if (atomic_load(&g_xbusy)) snprintf(s, sizeof s, "%s  %d%%", X.upload ? "Sending file..." : "Saving...", atomic_load(&g_xpercent));
    else {
        pthread_mutex_lock(&g_xlock);
        if (g_xnote[0] && SDL_GetTicks() - g_xnote_at < 6000) { COPY(s, g_xnote); bad = g_xbad; }
        pthread_mutex_unlock(&g_xlock);
    }
    if (!s[0]) return;
    int w = text_w(FS, s) + 32;
    if (w > 900) w = 900;
    box(r, W - w - 24, H - 130, w, 40, 10, BG_SIDE);
    text(r, FS, s, W - w - 8, H - 120, w - 32, bad ? ERR : TEXT);
}
/* Called every frame: refreshes the chat after a send and clears the old note. */
static void transfer_tick(void) {
    static int shown;
    if (atomic_exchange(&g_xsent, 0)) g_refresh_at = SDL_GetTicks();
    pthread_mutex_lock(&g_xlock);
    int visible = g_xnote[0] && SDL_GetTicks() - g_xnote_at < 6000;
    pthread_mutex_unlock(&g_xlock);
    if (shown && !visible) atomic_store(&g_dirty, 1);
    shown = visible;
}
