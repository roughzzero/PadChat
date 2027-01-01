// Plays the app: app <url> <sha256> <size>. Prints the result of pc_update_install and ends.
#include "../../src/updater_bridge.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <curl/curl.h>
extern "C" void console_curl_setup(CURL *) {}
extern "C" void plog(const char *, ...) {}
int main(int, char **argv)
{
    char err[200] = "";
    const int r = pc_update_install(argv[1], argv[2], "1.2.1", std::strtoull(argv[3], nullptr, 10), "none", nullptr, err, sizeof err);
    std::printf("%d %s\n", r, err);
    return 0;
}
