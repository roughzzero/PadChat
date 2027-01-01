# Credits and licenses

PadChat is licensed under the GNU GPL v3 (`LICENSE-GPL3`). Each release's source is
in `PadChat-<version>-source.zip` beside `PPSA09999.zip` on the release page.

## Code in this repository

| Where | From | License |
|---|---|---|
| `updater/` except `bridge.cpp`, `util.h` | [Unofficial Stremio PS5 Port](https://github.com/Sp9nky/unofficial-stremio-ps5-port) by Sp9nky, commit 2802991 (`main.cpp`, `install.h` changed for PadChat) | GPL-3.0 |
| `updater/bridge.cpp` | written for PadChat, after that port's `gl/session_update.cpp` | GPL-3.0 |
| `native/` | the same port; it takes `console_curl.*` and `ps5-app.ld` from [ps5-native-app-boilerplate](https://github.com/BlackBearRevived/ps5-native-app-boilerplate) (BlackBearReloaded) and parts of `heap.c`, `posix_fixes.c`, `ps5_modules.c` from the [Kodi PS5 port](https://github.com/VivaLaVent/kodi-ps5) (GPL-2.0-or-later) | GPL-3.0-or-later |
| `native/dlmalloc.c` | Doug Lea's malloc | MIT-0 |
| `src/qrcodegen.*` | [QR Code generator](https://www.nayuki.io/page/qr-code-generator-library) by Project Nayuki | MIT |
| `assets/*.otf` | [Inter](https://github.com/rsms/inter), see `assets/FONT-LICENSE.txt` | OFL 1.1 |

## In the released binaries

Built with [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) and
[pacbrew-repo](https://github.com/ps5-payload-dev/pacbrew-repo) v0.41.1, and the
boilerplate's start-up code and `libc.prx`. Linked in: SDL2, SDL2_ttf, SDL2_image,
FreeType, libpng, libwebp, libcurl, OpenSSL, libpsl, zlib, minizip, zstd, bzip2,
libiconv, libsamplerate, libc++. Each keeps its own license.
