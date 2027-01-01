/* Checks GitHub releases for PPSA09999.zip and asks before installing it. Never sends the Discord token. */
#include "updater_bridge.h"
#ifndef APP_VERSION
#define APP_VERSION "1.2.0"
#endif
#ifndef UPDATE_REPO
#define UPDATE_REPO "roughzzero/PadChat"
#endif
#define UPDATE_ASSET "PPSA09999.zip"
#define UPDATE_FROM "https://github.com/" UPDATE_REPO "/releases/download/"
/* A test build also takes GitHub pre-releases, so updating can be tried without publishing to everyone. */
#ifdef UPDATE_PRERELEASE
#define UPDATE_URL "https://api.github.com/repos/" UPDATE_REPO "/releases?per_page=10"
#else
#define UPDATE_URL "https://api.github.com/repos/" UPDATE_REPO "/releases/latest"
#endif

enum { UP_IDLE, UP_CHECKING, UP_AVAILABLE, UP_NONE, UP_FAILED, UP_DOWNLOADING, UP_DONE, UP_DL_FAILED };
static atomic_int g_up;
static char up_tag[32], up_url[512], up_sha[72], up_err[200];
static unsigned long long up_size;
static atomic_ullong up_got;
static int up_result; /* PC_UPDATE_*, set before UP_DONE */

static int newer(const char *tag, const char *cur) {
    int a[3] = {0}, b[3] = {0};
    if (*tag == 'v') tag++;
    sscanf(tag, "%d.%d.%d", a, a+1, a+2); sscanf(cur, "%d.%d.%d", b, b+1, b+2);
    for (int i = 0; i < 3; i++) if (a[i] != b[i]) return a[i] > b[i];
    return 0;
}

/* Takes the release if it is newer than `best` and its zip has a size and a SHA-256. */
static void consider(const J *rel, const char **best) {
    const char *tag = j_s(rel, "tag_name");
    J *as = j_get(rel, "assets");
    if (!strcmp(j_s(rel, "draft"), "true") || !newer(tag, *best)) return;
    for (J *a = as ? as->child : NULL; a; a = a->next) {
        const char *url = j_s(a, "browser_download_url"), *sha = j_s(a, "digest");
        unsigned long long size = strtoull(j_s(a, "size"), NULL, 10);
        if (strcmp(j_s(a, "name"), UPDATE_ASSET) || !size) continue;
        if (strncmp(sha, "sha256:", 7) || strlen(sha) != 71) continue;
        if (strncmp(url, UPDATE_FROM, sizeof UPDATE_FROM - 1)) continue;
        snprintf(up_tag, sizeof up_tag, "%s", tag);
        snprintf(up_url, sizeof up_url, "%s", url);
        snprintf(up_sha, sizeof up_sha, "%s", sha + 7);
        up_size = size;
        *best = up_tag;
    }
}

static void *check_thread(void *arg) {
    (void)arg;
    struct Buf b = {0};
    int result = UP_FAILED;
    long status = http(UPDATE_URL, NULL, NULL, &b);
    J *j = status == 200 ? j_parse(b.data) : NULL;
    if (j) {
        const char *best = APP_VERSION;
#ifdef UPDATE_PRERELEASE
        for (J *rel = j->child; rel; rel = rel->next) consider(rel, &best);
#else
        consider(j, &best);
#endif
        result = best == up_tag ? UP_AVAILABLE : UP_NONE;
    }
    plog("update check: HTTP %ld, %s", status, result == UP_AVAILABLE ? up_tag : result == UP_NONE ? "nothing newer" : "failed");
    j_free(j);
    free(b.data);
    atomic_store(&g_up, result); atomic_store(&g_dirty, 1);
    return NULL;
}

static void up_progress(unsigned long long done) {
    unsigned long long before = atomic_exchange(&up_got, done);
    if (done * 100 / up_size != before * 100 / up_size) atomic_store(&g_dirty, 1);
}
static void *download_thread(void *arg) {
    (void)arg;
    const char *version = up_tag + (*up_tag == 'v');
    up_result = pc_update_install(up_url, up_sha, version, up_size, CA_FILE, up_progress, up_err, sizeof up_err);
    atomic_store(&g_up, up_result == PC_UPDATE_FAILED ? UP_DL_FAILED : UP_DONE); atomic_store(&g_dirty, 1);
    return NULL;
}
static void start_job(void *(*fn)(void *), int state) {
    pthread_t t;
    atomic_store(&up_got, 0);
    atomic_store(&g_up, state);
    if (!pthread_create(&t, NULL, fn, NULL)) pthread_detach(t);
    else atomic_store(&g_up, UP_FAILED);
}
