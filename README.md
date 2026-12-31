# PadChat (unofficial Discord-style client for jailbroken PS5)

**Use a throwaway Discord account.** This logs in with your account's own
user token and talks to Discord's API the way no approved app does — that
breaks Discord's Terms of Service and the account can get disabled. Jailbreaking
the console is its own separate risk (bricking, bans, losing online play) —
you already know that part.

## What's here

- `src/main.c` — the whole app: QR-code login, server/channel/chat screens,
  DualSense navigation, PS5 system keyboard, Discord REST calls.
- `src/qrcodegen.*` — a small public-domain QR generator (Project Nayuki).
- `src/theme.h` — colors, theme files and saved settings.
- `assets/` — bundled UI fonts.
- `themes/` — theme files that ship with the app.
- `pkg/` — the PPSA-style package folder. `pkg/sce_sys/param.json` already
  has a title ID (`PPSA09999`) and icons; `pkg/eboot.bin` appears once you
  build it (below).
- `Makefile` — builds against `ps5-payload-sdk`.

This was written and syntax/logic-checked on a desktop Linux box (compiles
clean, runs its full event loop without crashing). It has **not** been run
on an actual PS5, because the real cross-compiler only exists inside a
Docker toolchain image I don't have access to from here. You'll need to do
the actual PS5 build yourself — one command, below.

## Build and install

Push to GitHub; the Actions workflow produces a `PadChat` artifact. Copy the
`PadChat` folder inside it to `/data/homebrew/` over FTP and launch it from the
homebrew launcher (websrv).

## 3. First run — logging in

1. Launch PadChat. It shows a QR code and a URL like `http://192.168.x.x:8090/`.
2. On your phone, **on the same Wi-Fi**, scan the code (or type the URL).
3. Get your token: log into discord.com in a browser, open dev tools
   (F12) → Network tab, refresh, find any request to `discord.com/api`,
   and copy the `Authorization` request header's value.
4. Paste it into the page on your phone and submit. The PS5 saves it to
   `padchat_token.txt` next to the binary and logs straight in.

## Controls

D-pad / left stick moves, left/right switches column, Cross opens, Circle goes
back, Options opens settings, Triangle opens the PS5 keyboard, Square refreshes.

In a chat, Up/Down selects a message, R2 replies, L2 jumps to the newest and
L1/R1 switches chat.

## Themes

Make your own on the console (Options → Appearance → New theme) or as a small
text file. Full guide: [THEMES.md](THEMES.md).

## Known gaps

No live updates, emoji, inline images or member list. Times are UTC. Channels
you cannot access still show in the list. Not yet run on a console.

## Releases

PadChat checks the latest GitHub release on start. For a new version, raise
`VERSION` in the Makefile and tag the release to match (for example `v1.2.0`)
with the `.ffpfsc` attached.
