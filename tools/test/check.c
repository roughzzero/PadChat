/* Runs the real update check (src/update.h) on made-up GitHub answers. */
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "json.h"
struct Buf { char *data; size_t len; };
static const char *answer;
static long answer_status = 200;
static atomic_int g_dirty;
#define CA_FILE "none"
static long http(const char *url, void *h, const char *body, struct Buf *b) {
    (void)url; (void)h; (void)body; b->data = strdup(answer); return answer_status;
}
#include "update.h"
void plog(const char *fmt, ...) { (void)fmt; }
int pc_update_install(const char *a, const char *b, const char *c, unsigned long long d, const char *e,
                      void (*f)(unsigned long long), char *g, size_t h) {
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; return 0;
}
#define SHA "sha256:0000000000000000000000000000000000000000000000000000000000000000"
#define URL "https://github.com/roughzzero/PadChat/releases/download/x/PPSA09999.zip"
#define REL(tag, name, url, sha, draft) "{\"tag_name\":\"" tag "\",\"draft\":" draft ",\"assets\":[{\"name\":\"" name \
    "\",\"size\":5,\"digest\":\"" sha "\",\"browser_download_url\":\"" url "\"}]}"
static int failures;
static void expect(const char *what, const char *json, int state) {
#ifdef UPDATE_PRERELEASE
    static char list[4096];
    snprintf(list, sizeof list, "[%s]", json);
    answer = list;
#else
    answer = json;
#endif
    check_thread(NULL);
    int ok = atomic_load(&g_up) == state;
    failures += !ok;
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
}
int main(void) {
    (void)download_thread; (void)start_job;
    expect("newer release with zip is offered", REL("v1.2.1", "PPSA09999.zip", URL, SHA, "false"), UP_AVAILABLE);
    expect("same version is not", REL("v1.2.0", "PPSA09999.zip", URL, SHA, "false"), UP_NONE);
    expect("only a .ffpfsc is ignored", REL("v1.3.0", "PPSA09999.ffpfsc", URL, SHA, "false"), UP_NONE);
    expect("no checksum is ignored", REL("v1.3.0", "PPSA09999.zip", URL, "", "false"), UP_NONE);
    expect("another host is ignored", REL("v1.3.0", "PPSA09999.zip", "https://example.com/PPSA09999.zip", SHA, "false"), UP_NONE);
    expect("a draft is ignored", REL("v1.3.0", "PPSA09999.zip", URL, SHA, "true"), UP_NONE);
    answer_status = 403;
    expect("GitHub error is reported", "{}", UP_FAILED);
    return failures != 0;
}
