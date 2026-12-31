/* Checks GitHub releases. Never sends the Discord token, never overwrites the running app. */
#define UPDATE_URL "https://api.github.com/repos/roughzzero/PadChat/releases/latest"
#ifndef APP_VERSION
#define APP_VERSION "1.1.1"
#endif
enum { UP_IDLE, UP_CHECKING, UP_AVAILABLE, UP_NONE, UP_FAILED, UP_DOWNLOADING, UP_DONE, UP_DL_FAILED };
static atomic_int g_up;
static char up_tag[32], up_url[512], up_name[96], up_path[160];
static long long up_size;

static int newer(const char *tag, const char *cur) {
    int a[3] = {0}, b[3] = {0};
    if (*tag == 'v') tag++;
    sscanf(tag, "%d.%d.%d", a, a+1, a+2); sscanf(cur, "%d.%d.%d", b, b+1, b+2);
    for (int i = 0; i < 3; i++) if (a[i] != b[i]) return a[i] > b[i];
    return 0;
}
static void *check_thread(void *arg) {
    (void)arg;
    struct Buf b = {0};
    int result = UP_FAILED;
    if (http(UPDATE_URL, NULL, NULL, &b) == 200) {
        J *j = j_parse(b.data);
        J *as = j_get(j, "assets"), *pick = as ? as->child : NULL;
        for (J *a = pick; a; a = a->next) if (strstr(j_s(a, "name"), ".ffpfsc")) { pick = a; break; }
        if (j) result = UP_NONE;
        if (pick && newer(j_s(j, "tag_name"), APP_VERSION) && !strchr(j_s(pick, "name"), '/')) {
            snprintf(up_tag, sizeof up_tag, "%s", j_s(j, "tag_name"));
            snprintf(up_name, sizeof up_name, "%s", j_s(pick, "name"));
            snprintf(up_url, sizeof up_url, "%s", j_s(pick, "browser_download_url"));
            up_size = atoll(j_s(pick, "size"));
            if (!strncmp(up_url, "https://github.com/", 19)) result = UP_AVAILABLE;
        }
        j_free(j);
    }
    free(b.data);
    atomic_store(&g_up, result); atomic_store(&g_dirty, 1);
    return NULL;
}
static size_t to_file(char *p, size_t s, size_t n, void *f) { return fwrite(p, s, n, f); }
static void *download_thread(void *arg) {
    (void)arg;
    char part[200];
    snprintf(up_path, sizeof up_path, "/data/%s-%s", up_tag[0] && !strchr(up_tag, '/') ? up_tag : "new", up_name);
    snprintf(part, sizeof part, "%s.part", up_path);
    FILE *f = fopen(part, "wb");
    if (!f) { /* /data not writable: save next to the app */
        memmove(up_path, up_path + 6, strlen(up_path + 6) + 1);
        snprintf(part, sizeof part, "%s.part", up_path);
        f = fopen(part, "wb");
    }
    int ok = 0;
    CURL *c = f ? curl_easy_init() : NULL;
    if (c) {
        curl_easy_setopt(c, CURLOPT_URL, up_url);
        curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, to_file);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
        curl_easy_setopt(c, CURLOPT_USERAGENT, "PadChat");
        curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 100L);
        curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
        if (access(CA_FILE, R_OK) == 0) curl_easy_setopt(c, CURLOPT_CAINFO, CA_FILE);
        long status = 0;
        if (curl_easy_perform(c) == CURLE_OK) curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_cleanup(c);
        ok = status == 200 && ftell(f) == up_size;
    }
    if (f) fclose(f);
    if (ok) ok = rename(part, up_path) == 0; else unlink(part);
    atomic_store(&g_up, ok ? UP_DONE : UP_DL_FAILED); atomic_store(&g_dirty, 1);
    return NULL;
}
static void start_job(void *(*fn)(void *), int state) {
    pthread_t t;
    atomic_store(&g_up, state);
    if (!pthread_create(&t, NULL, fn, NULL)) pthread_detach(t);
    else atomic_store(&g_up, UP_FAILED);
}
