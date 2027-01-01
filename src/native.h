/* What an installed (ShadowMount+) app needs that a homebrew payload doesn't. */
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/stat.h>
#include "console_curl.h"
#include "updater_bridge.h"
#ifndef APP_VERSION
#define APP_VERSION "1.2.0"
#endif
void ps5_load_modules(void);
int sceSystemServiceHideSplashScreen(void);
int sceSystemServiceLoadExec(const char *path, const char **arguments);
int sceKernelDebugOutText(int channel, const char *text);
int sceKernelGetdents(int fd, char *data, int size);

/* The token, settings, themes and log live outside the app folder, so updates keep them. */
static char g_data_dir[32], g_token_path[64], g_settings_path[64], g_themes_dir[64], g_log_path[64];
#define TOKEN_FILE g_token_path
#define SETTINGS_FILE g_settings_path

/* Goes to the kernel log and to padchat.log. Never pass it the token. */
void plog(const char *fmt, ...) {
    char line[512] = "[padchat] ";
    va_list a;
    va_start(a, fmt);
    vsnprintf(line + 10, sizeof line - 11, fmt, a);
    va_end(a);
    strcat(line, "\n");
    sceKernelDebugOutText(0, line);
    FILE *f = g_log_path[0] ? fopen(g_log_path, "a") : NULL;
    if (f) { fputs(line + 10, f); fclose(f); }
}

static int writable(const char *dir) {
    char path[64];
    mkdir(dir, 0777);
    snprintf(path, sizeof path, "%s/.write", dir);
    FILE *f = fopen(path, "w");
    if (!f) return 0;
    fclose(f);
    unlink(path);
    return 1;
}

/* Copies from /download0 what was saved before ShadowMount+ allowed /data. */
static void carry_over(const char *name, const char *to) {
    char from[64], buf[1024];
    size_t n;
    snprintf(from, sizeof from, "/download0/%s", name);
    if (!access(to, F_OK)) return;
    FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
    while (out && (n = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, n, out);
    if (out) fclose(out);
    if (in) fclose(in);
}

static void *home_refresh_thread(void *arg) { (void)arg; pc_update_refresh(); return NULL; }

static void native_setup(void) {
    signal(SIGPIPE, SIG_IGN); /* a closed connection fails the write instead of ending the app */
    (void)!chdir("/app0");
    /* /data needs ShadowMount+ 1.7beta4 or newer; otherwise use the app's own storage */
    int data = writable("/data/padchat");
    snprintf(g_data_dir, sizeof g_data_dir, "%s", data ? "/data/padchat" : "/download0");
    snprintf(g_token_path, sizeof g_token_path, "%s/padchat_token.txt", g_data_dir);
    snprintf(g_settings_path, sizeof g_settings_path, "%s/padchat_settings.txt", g_data_dir);
    snprintf(g_themes_dir, sizeof g_themes_dir, "%s/themes", g_data_dir);
    snprintf(g_log_path, sizeof g_log_path, "%s/padchat.log", g_data_dir);
    char old[72];
    snprintf(old, sizeof old, "%s.old", g_log_path);
    rename(g_log_path, old);
    plog("PadChat %s starting, data in %s", APP_VERSION, g_data_dir);
    if (data) { carry_over("padchat_token.txt", g_token_path); carry_over("padchat_settings.txt", g_settings_path); }
    ps5_load_modules(); /* the on-screen keyboard */
    plog("keyboard module requested");

    /* first start of a new version: the home screen still has the old name, version and icon */
    char path[64], seen[32] = "";
    snprintf(path, sizeof path, "%s/version", g_data_dir);
    FILE *f = fopen(path, "r");
    if (f) { if (!fgets(seen, sizeof seen, f)) seen[0] = 0; fclose(f); }
    if (strcmp(seen, APP_VERSION)) {
        f = fopen(path, "w");
        if (f) { fputs(APP_VERSION, f); fclose(f); }
        pthread_t t;
        if (seen[0] && !pthread_create(&t, NULL, home_refresh_thread, NULL)) pthread_detach(t);
    }
}
