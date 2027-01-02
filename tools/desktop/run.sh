#!/usr/bin/env bash
# Builds PadChat for a PC and runs it against fake_discord.py with a scripted controller.
#   tools/desktop/run.sh SCRIPT [--lag 2] [--drop 4]      (needs SDL2, SDL2_ttf, SDL2_image, libcurl, OpenSSL dev files)
# Uses /app0 (a link to the repository) and /data/padchat, so run it in a throwaway machine or container.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
script=$(realpath "$1"); shift
[ -e /app0 ] || ln -s "$ROOT" /app0
[ "$(readlink -f /app0)" = "$ROOT" ] || { echo "/app0 points somewhere else" >&2; exit 1; }
mkdir -p /data/padchat && rm -f /data/padchat/padchat_token.txt
[ "${NO_TOKEN:-}" ] || echo fake-token > /data/padchat/padchat_token.txt
printf 'v3 1 0 1 0 0 1 1 0 1 Dark\n' > /data/padchat/padchat_settings.txt
: "${DAVE_DIR:?folder with include/ and lib/ from dcord tools/dave/build.sh (host)}"
gcc -std=gnu11 -g -O1 ${CFLAGS:-} -I"$ROOT/src" -I"$ROOT/native" $(sdl2-config --cflags) -I"$DAVE_DIR/include" $(pkg-config --cflags opus) -DVOICE_URL='"ws://127.0.0.1:8767"' -DGATEWAY_URL='"ws://127.0.0.1:8766"' -DAPI_BASE='"http://127.0.0.1:8765/api"' -DCDN='"http://127.0.0.1:8765/cdn"' \
	"$ROOT/src/main.c" "$ROOT/src/qrcodegen.c" "$ROOT"/tools/desktop/{driver,stubs}.c -o /tmp/padchat-test \
	-Wl,--wrap=SDL_Delay,--wrap=SDL_RenderPresent $(sdl2-config --libs) -lSDL2_ttf -lSDL2_image -lcurl -Wl,--start-group "$DAVE_DIR"/lib/lib{dave,mlspp,mls_ds,hpke,tls_syntax,bytes}.a -lcrypto -Wl,--end-group -lopus -lstdc++ -lpthread -lm -w
python3 "$ROOT/tools/desktop/fake_discord.py" "$@" > /tmp/fake-discord.log &
server=$!
trap 'kill $server' EXIT
sleep 0.5
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy PADCHAT_SCRIPT="$script" timeout 120 /tmp/padchat-test
