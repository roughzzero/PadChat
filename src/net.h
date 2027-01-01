/* All Discord traffic. Requests run on worker threads, so a slow connection never
 * freezes the screen: job_new() + job_submit() from the main loop, and done() runs
 * back on the main loop from net_pump(). Each worker keeps its connection open, so
 * only the first request pays for the TLS handshake. */

struct Buf { char *data; size_t len; };
static size_t curl_collect(char *ptr, size_t sz, size_t n, void *ud) {
    struct Buf *b = ud; size_t add = sz * n;
    if (b->len + add > 8u << 20 || !add) return 0;
    char *g = realloc(b->data, b->len + add + 1);
    if (!g) return 0;
    b->data = g; memcpy(g + b->len, ptr, add); b->len += add; g[b->len] = 0;
    return add;
}

/* method NULL means GET, or POST when there is a body. Returns the status, 0 if none. */
static long http_on(CURL *c, const char *method, const char *url, struct curl_slist *hdr, const char *body, struct Buf *buf) {
    curl_easy_reset(c); /* keeps the open connection and the DNS cache */
    console_curl_setup(c);
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdr);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, curl_collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, buf);
    /* slow is fine as long as something keeps arriving */
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 50L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 20L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 90L);
    curl_easy_setopt(c, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, ""); /* compressed replies are far smaller */
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "PadChat/0.2 (PS5 homebrew; +unofficial)");
    if (access(CA_FILE, R_OK) == 0) curl_easy_setopt(c, CURLOPT_CAINFO, CA_FILE);
    if (!hdr) curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L); /* never with the token */
    if (body) curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
    if (method) curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method);
    long status = 0;
    if (curl_easy_perform(c) == CURLE_OK) curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    return status;
}
static long http(const char *url, struct curl_slist *hdr, const char *body, struct Buf *buf) {
    CURL *c = curl_easy_init();
    if (!c) return 0;
    long status = http_on(c, NULL, url, hdr, body, buf);
    curl_easy_cleanup(c);
    return status;
}

typedef struct Job Job;
struct Job {
    Job *next;
    const char *method;    /* "GET", "POST", "PUT" or "DELETE" */
    char path[192];
    char *body;            /* freed with the job */
    int resend;            /* a POST that is safe to send twice */
    void (*done)(Job *);
    unsigned gen; int arg; /* for the caller */
    char id[24], extra[64];
    long status; J *json;  /* the answer */
};
typedef struct { Job *head, *tail; pthread_cond_t more; } Queue;
static Queue q_read = {NULL, NULL, PTHREAD_COND_INITIALIZER}, q_write = {NULL, NULL, PTHREAD_COND_INITIALIZER},
             q_done = {NULL, NULL, PTHREAD_COND_INITIALIZER};
static pthread_mutex_t g_net_lock = PTHREAD_MUTEX_INITIALIZER;

static void q_push(Queue *q, Job *j) {
    j->next = NULL;
    pthread_mutex_lock(&g_net_lock);
    if (q->tail) q->tail->next = j; else q->head = j;
    q->tail = j;
    pthread_cond_signal(&q->more);
    pthread_mutex_unlock(&g_net_lock);
}
static Job *q_pop(Queue *q, int wait) {
    pthread_mutex_lock(&g_net_lock);
    while (wait && !q->head) pthread_cond_wait(&q->more, &g_net_lock);
    Job *j = q->head;
    if (j && !(q->head = j->next)) q->tail = NULL;
    pthread_mutex_unlock(&g_net_lock);
    return j;
}

/* Keeps requests a little apart, across all workers. */
static void net_pace(void) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static Uint32 last;
    pthread_mutex_lock(&lock);
    Uint32 since = SDL_GetTicks() - last;
    if (last && since < 120) SDL_Delay(120 - since);
    last = SDL_GetTicks();
    pthread_mutex_unlock(&lock);
}

static void job_run(CURL *c, Job *j) {
    char url[320], auth[300];
    snprintf(url, sizeof url, API_BASE "%s", j->path);
    snprintf(auth, sizeof auth, "Authorization: %s", g_token);
    int again_ok = j->resend || strcmp(j->method, "POST");
    for (int attempt = 0; attempt < 3; attempt++) {
        net_pace();
        struct curl_slist *h = curl_slist_append(NULL, auth);
        h = curl_slist_append(h, "Content-Type: application/json");
        struct Buf b = {0};
        const char *custom = !strcmp(j->method, "PUT") || !strcmp(j->method, "DELETE") ? j->method : NULL;
        j->status = c ? http_on(c, custom, url, h, j->body, &b) : 0;
        curl_slist_free_all(h);
        j_free(j->json);
        j->json = j_parse(b.data);
        free(b.data);
        if (j->status == 429) {
            double wait = atof(j_s(j->json, "retry_after"));
            if (wait > 10 || attempt == 2) return;
            SDL_Delay((Uint32)(wait * 1000) + 100);
            continue;
        }
        if ((j->status && j->status < 500) || !again_ok || attempt == 2) return;
        SDL_Delay(1000u << attempt); /* dropped connection or Discord hiccup */
    }
}

static void *net_thread(void *arg) {
    Queue *q = arg;
    CURL *c = curl_easy_init();
    for (;;) {
        Job *j = q_pop(q, 1);
        job_run(c, j);
        q_push(&q_done, j);
        atomic_store(&g_dirty, 1);
    }
    return NULL;
}
/* Two readers, and one writer so messages arrive in the order they were typed. */
static void net_start(void) {
    Queue *q[] = {&q_read, &q_read, &q_write};
    for (int i = 0; i < 3; i++) {
        pthread_t t;
        if (!pthread_create(&t, NULL, net_thread, q[i])) pthread_detach(t);
        else plog("network thread %d failed to start", i);
    }
}
static Job *job_new(const char *method, void (*done)(Job *), const char *fmt, ...) {
    Job *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->method = method; j->done = done;
    va_list a;
    va_start(a, fmt);
    vsnprintf(j->path, sizeof j->path, fmt, a);
    va_end(a);
    return j;
}
static void job_submit(Job *j) { q_push(strcmp(j->method, "GET") ? &q_write : &q_read, j); }
static int job_ok(const Job *j) { return j->status >= 200 && j->status < 300; }

static void net_pump(void) {
    Job *j;
    while ((j = q_pop(&q_done, 0))) {
        if (j->status == 401 && !g_rejected) {
            g_rejected = 1;
            unlink(TOKEN_FILE);
            snprintf(g_error, sizeof g_error, "Token rejected. Restart PadChat to log in again.");
        }
        j->done(j);
        j_free(j->json); free(j->body); free(j);
        atomic_store(&g_dirty, 1);
    }
}

/* Why a request failed, in words. */
static void job_error(const Job *j, char *out, size_t n) {
    const char *said = j_s(j->json, "message");
    if (j_get(j->json, "captcha_key")) snprintf(out, n, "Discord wants a CAPTCHA. Do this one from the Discord phone app.");
    else if (j->status == 401) snprintf(out, n, "Token rejected. Restart PadChat to log in again.");
    else if (!j->status) snprintf(out, n, "Can't reach Discord. Check the connection.");
    else if (j->status == 429) snprintf(out, n, "Rate limited. Wait a moment.");
    else if (*said) snprintf(out, n, "Discord: %.120s", said);
    else snprintf(out, n, "Discord returned error %ld.", j->status);
}

/* s as the inside of a JSON string; out needs strlen(s) * 6 + 1 bytes. */
static void json_escape(const char *s, char *out) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '"' || *p == '\\') { *out++ = '\\'; *out++ = (char)*p; }
        else if (*p < 0x20) out += sprintf(out, "\\u%04x", *p);
        else *out++ = (char)*p;
    }
    *out = 0;
}
