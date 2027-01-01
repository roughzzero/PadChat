/* C interface to the updater in updater/ (which is C++, taken from the Stremio PS5 port). */
#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { PC_UPDATE_FAILED, PC_UPDATE_RESTART, PC_UPDATE_CLOSE };

/* Downloads PPSA09999.zip, checks its size and SHA-256 and installs it.
 * PC_UPDATE_RESTART: the new files are in place, start /app0/eboot.bin again.
 * PC_UPDATE_CLOSE: the helper has the download; exit and it does the swap.
 * PC_UPDATE_FAILED: err says why. */
int pc_update_install(const char *url, const char *sha256_hex, const char *version, unsigned long long size,
                      const char *ca_file, void (*progress)(unsigned long long done), char *err, size_t cap);

/* After an update: ask the helper to refresh the home screen's copy of the name, version and icon. */
void pc_update_refresh(void);

void plog(const char *fmt, ...); /* native.h */
#ifdef __cplusplus
}
#endif
