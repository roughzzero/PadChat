#include <cstddef>
#include <cstdio>
extern "C" int sceKernelSendNotificationRequest(int, void *r, std::size_t, int)
{
    if (FILE *f = std::fopen("notify.txt", "a")) { std::fprintf(f, "%s\n", static_cast<char *>(r) + 45); std::fclose(f); }
    return 0;
}
extern "C" int klog_puts(const char *) { return 0; }
