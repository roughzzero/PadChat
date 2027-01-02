#!/usr/bin/env bash
# Builds PadChat as a ShadowMount+ folder install: dist/PPSA09999/, dist/PPSA09999.zip and the source zip.
#
#   PS5_PAYLOAD_SDK    pacbrew-repo v0.41.1 SDK            (default /opt/ps5-payload-sdk)
#   BOILERPLATE_DIR    ps5-native-app-boilerplate 1b8dc01, after `make deps`, tools/rebuild-libc.sh
#                      and tools/build-host-tools.sh       (default ../ps5-native-app-boilerplate)
#   SDK_SRC            ps5-payload-dev/sdk checkout at dfcd88c5, for the helper's start code
#                      (knows firmware up to 14.42)        (default ../ps5-payload-sdk-src)
#   DAVE_DIR           include/, lib/ and licenses/ of Discord's call encryption (required)
#   VERSION            default 1.2.0
#   UPDATE_PRERELEASE  1 for a test build, which also offers GitHub pre-releases
#
# Needs clang-18, lld-18, llvm-18, python3 and zip.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export PS5_PAYLOAD_SDK="${PS5_PAYLOAD_SDK:-/opt/ps5-payload-sdk}"
export LLVM_CONFIG="${LLVM_CONFIG:-/usr/bin/llvm-config-18}"
SDK=$PS5_PAYLOAD_SDK
HB=$SDK/target/user/homebrew/lib
BP="${BOILERPLATE_DIR:-$ROOT/../ps5-native-app-boilerplate}"
SDK_SRC="${SDK_SRC:-$ROOT/../ps5-payload-sdk-src}"
VERSION="${VERSION:-1.2.0}"
TITLE=PPSA09999
N=$ROOT/native
B=$ROOT/build
OUT=$ROOT/dist
CC=$SDK/bin/prospero-clang
CXX=$SDK/bin/prospero-clang++
PKG=$SDK/bin/prospero-pkg-config
TOOL=$BP/build/host/ps5-native-tool
DAVE="${DAVE_DIR:-$ROOT/../dave-ps5}"

for need in "$CC" "$TOOL" "$BP/runtime/libc.prx" "$SDK_SRC/crt/Makefile" "$DAVE/lib/libdave.a"; do
	[ -e "$need" ] || { echo "missing: $need (see the top of build.sh)" >&2; exit 1; }
done
rm -rf "$B" && mkdir -p "$B/obj" "$B/stubs" "$OUT"

echo ">> compiling $VERSION"
DEFS=(-DAPP_VERSION="\"$VERSION\"")
[ "${UPDATE_PRERELEASE:-0}" = 1 ] && DEFS+=(-DUPDATE_PRERELEASE)
for f in main qrcodegen; do
	"$CC" -std=c11 -O2 -Wall -Wextra -I"$ROOT/src" -I"$N" -I"$DAVE/include" "${DEFS[@]}" \
		$("$PKG" --cflags sdl2 SDL2_ttf SDL2_image libcurl) -c "$ROOT/src/$f.c" -o "$B/obj/$f.o"
done
CXXFLAGS=(-std=c++20 -O2 -fno-exceptions -fno-rtti -I"$SDK/target/user/homebrew/include")
"$CXX" "${CXXFLAGS[@]}" -w -DPLATFORM_PS5_NATIVE=1 -c "$ROOT/updater/bridge.cpp" -o "$B/obj/bridge.o"
"$CXX" "${CXXFLAGS[@]}" -w -c "$BP/tooling/native/app_crt.cpp" -o "$B/obj/app_crt.o"
for f in shims console_curl ps5_modules heap posix_fixes kernel_mem; do
	"$CC" -O2 -w -I"$SDK/target/user/homebrew/include" -c "$N/$f.c" -o "$B/obj/$f.o"
done
"$CC" -shared -nostdlib -fPIC -Wl,-soname,libSceIme.sprx "$N/stubs/ime.c" -o "$B/stubs/libSceIme.so"

echo ">> linking"
DEPS=$("$PKG" --static --libs SDL2_ttf SDL2_image sdl2 libcurl | tr ' ' '\n' | grep -E '^-[lL]' | grep -vE '^(-lm|-lc)$' | tr '\n' ' ')
"$SDK/bin/prospero-lld" -T "$N/ps5-app.ld" --eh-frame-hdr --version-script "$BP/tooling/native/app-symbols.map" -e _start \
	-o "$B/pie.elf" -L "$SDK/target/lib" -L "$HB" \
	--wrap=fcntl --wrap=pthread_create --wrap=pipe --wrap=mmap --wrap=mprotect \
	--wrap=malloc --wrap=free --wrap=calloc --wrap=realloc --wrap=reallocf \
	--wrap=posix_memalign --wrap=memalign --wrap=aligned_alloc --wrap=valloc --wrap=malloc_usable_size \
	--allow-multiple-definition --defsym=__cxa_thread_atexit_impl=0 --defsym=__syscall=0 \
	"$B"/obj/*.o --start-group "$HB/libminizip.a" "$DAVE"/lib/lib{dave,mlspp,mls_ds,hpke,tls_syntax,bytes}.a "$HB/libopus.a" $DEPS -lSceImeDialog -lSceUserService \
	"$SDK/target/lib/libc++.a" "$SDK/target/lib/libc++abi.a" "$SDK/target/lib/libunwind.a" "$SDK/target/lib/libc.a" \
	/usr/lib/llvm-18/lib/clang/18/lib/linux/libclang_rt.builtins-x86_64.a --end-group \
	--as-needed "$SDK"/target/lib/*.so "$B"/stubs/*.so
python3 "$N/check_imports.py" "$B/pie.elf" "$SDK/target/lib" "$B/stubs"
"$TOOL" link --in "$B/pie.elf" --out "$B/eboot.elf" --stub-dir "$SDK/target/lib" --stub "$B/stubs/libSceIme.so" \
	--module-sdk 0x02000009 --companion-sdk 0x08050001 --file-name eboot.elf >/dev/null

echo ">> update helper"
# A payload for the loader on port 9021. Not named .elf: packers re-sign every .elf in an app folder.
PS5_PAYLOAD_SDK=$SDK make -s -C "$SDK_SRC/crt" clean crt1.o
"$CXX" "${CXXFLAGS[@]}" -w -Wl,--build-id=none -o "$B/padchat-updater.bin" \
	-nostartfiles "$SDK_SRC/crt/crt1.o" "$ROOT/updater/main.cpp" -L"$HB" -lminizip -lz

echo ">> packaging"
APP=$B/$TITLE
mkdir -p "$APP/sce_sys" "$APP/sce_module" "$APP/assets/licenses" "$APP/themes"
"$TOOL" self --sign --in "$B/eboot.elf" --out "$APP/eboot.bin" --magic 0x1D3D154F >/dev/null
cp "$BP/runtime/libc.prx" "$APP/sce_module/"
cp "$ROOT"/assets/*.{otf,pem,txt} "$APP/assets/"
cp "$B/padchat-updater.bin" "$APP/assets/"
echo ">> control center menu"
make -s -C "$ROOT/control-center" PS5_PAYLOAD_SDK="$SDK" >/dev/null
cp "$ROOT/control-center/dist/dcord-control-center.elf" "$APP/assets/padchat-control-center.bin"
cp "$ROOT"/themes/*.theme "$APP/themes/"
cp "$ROOT/sce_sys/icon0.png" "$APP/sce_sys/"
cp "$ROOT/LICENSE-GPL3" "$ROOT/CREDITS.md" "$APP/assets/licenses/"
cp "$DAVE"/licenses/*LICENSE "$APP/assets/licenses/"
cp "$ROOT/LICENSE-AGPL3" "$APP/assets/licenses/"
python3 - "$ROOT/sce_sys/param.json" "$APP/sce_sys/param.json" "$VERSION" <<'PY'
import json, sys
p = json.load(open(sys.argv[1]))
a, b, c = map(int, sys.argv[3].split("."))
p["contentVersion"] = "%02d.%03d.000" % (a, b * 100 + c)
json.dump(p, open(sys.argv[2], "w"), indent=2)
PY
bash "$BP/tools/validate-assets.sh" "$APP/sce_sys"
chmod -R 0777 "$APP"

rm -rf "${OUT:?}/$TITLE" "$OUT/$TITLE.zip" "$OUT/PadChat-$VERSION-source.zip"
cp -r "$APP" "$OUT/$TITLE"
(cd "$OUT" && zip -qr -X "$TITLE.zip" "$TITLE")
(cd "$ROOT" && zip -qr -X "$OUT/PadChat-$VERSION-source.zip" . -x 'build/*' 'dist/*' 'control-center/build/*' 'control-center/dist/*' '.git/*' '*token*')
# The same folder as one image, if MkPFS is installed (pip install mkpfs).
rm -f "$OUT/$TITLE.ffpfsc"
if command -v mkpfs >/dev/null; then
	mkpfs pack folder --no-adjust-output-file-extension --version PS5 --verify --compression-backend zlib "$APP" "$OUT/$TITLE.ffpfsc" >/dev/null
fi
(cd "$OUT" && sha256sum "$TITLE.zip")
