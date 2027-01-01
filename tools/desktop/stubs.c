/* The console functions PadChat needs, for running it on a PC. */
#include <curl/curl.h>
#include <stdio.h>
void ps5_load_modules(void) {}
int sceSystemServiceHideSplashScreen(void) { return 0; }
int sceSystemServiceLoadExec(const char *p, const char **a) { (void)p; (void)a; return -1; }
int sceKernelDebugOutText(int c, const char *t) { (void)c; fputs(t, stderr); return 0; }
void console_curl_setup(CURL *c) { (void)c; }
void pc_update_refresh(void) {}
int pc_update_install(const char *u, const char *s, const char *v, unsigned long long n, const char *ca,
                      void (*p)(unsigned long long), char *e, size_t c) {
    (void)u; (void)s; (void)v; (void)n; (void)ca; (void)p; (void)e; (void)c; return 0;
}
