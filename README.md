<div align="center">

<img src="docs/icon.png" width="140" alt="PadChat icon">

# PadChat

**An unofficial, Discord-style chat client for jailbroken PS5 consoles**

![Platform](https://img.shields.io/badge/platform-PS5%20homebrew-0070d1)
![Language](https://img.shields.io/badge/language-C-555555)
![UI](https://img.shields.io/badge/UI-SDL2-173354)
![Release](https://img.shields.io/github/v/release/roughzzero/PadChat?color=5865f2)

[✨ Features](#-features) · [📸 Screenshots](#-screenshots) · [📦 Install](#-install) · [🎮 Controls](#-controls) · [🎨 Themes](#-themes) · [🔧 Build](#-build-from-source)

</div>

---

> [!WARNING]
> **Use a throwaway Discord account.** PadChat logs in with your account's user
> token. That breaks Discord's Terms of Service and **the account can be
> disabled**. Jailbreaking has its own risks (bans, losing online play, bricking).
> PadChat is not affiliated with Discord or Sony.

## ✨ Features

| | |
|---|---|
| 💬 **Chat** | Direct messages and server text channels, replies, link cards, older history |
| 🖼️ **Pictures** | Images in chat, plus user and server pictures (toggle for user pictures) |
| 📱 **Easy login** | Scan a QR code and paste your token from your phone |
| ⌨️ **PS5 keyboard** | Type with the console's own on-screen keyboard |
| 🎨 **Custom themes** | Create them on the console or in a text file |
| ⚙️ **Settings** | Text size, clock, time zone, buttons, stick, scroll speed, vibration |
| 🔄 **Updates** | Checks GitHub for new releases and can download them |

## 📸 Screenshots

*Rendered on a desktop with sample data.*

![Chat screen](docs/chat.png)

| Settings | Theme creator |
|---|---|
| ![Settings](docs/settings.png) | ![Theme creator](docs/theme-editor.png) |

## 📦 Install

**You need:** a jailbroken PS5, the homebrew launcher (websrv) and FTP access.

1. Get the `PadChat` folder (see [Build from source](#-build-from-source)).
2. Copy it to `/data/homebrew/` over FTP.
3. Launch **PadChat** from the homebrew launcher.

[Releases](https://github.com/roughzzero/PadChat/releases) also include a
`.ffpfsc` package, if you prefer to mount that the way you usually do.

## 🔑 First login

1. PadChat shows a QR code and an address like `http://192.168.x.x:8090/`.
2. Scan it with a phone on the **same Wi-Fi**.
3. In a computer browser, log in at discord.com, open developer tools (`F12`),
   go to **Network**, refresh, click a request to `discord.com/api` and copy the
   `Authorization` request header.
4. Paste it into the page on your phone and send it.

> [!CAUTION]
> Your token is as powerful as your password. **Never share it.** The login page
> uses plain HTTP, so only log in on a network you trust. The token is saved
> unencrypted in `padchat_token.txt` on the console. **Log out** in settings
> removes it.

## 🎮 Controls

| Button | Action |
|---|---|
| 🕹️ D-pad / left stick | Move, switch column, select a message (Up at the top loads older ones) |
| ✖️ Cross | Open / type |
| ⭕ Circle | Back |
| 🔺 Triangle | Type a message |
| 🟪 Square | Refresh messages |
| `R2` | Reply to the selected message |
| `L2` | Jump to the newest message |
| `L1` / `R1` | Previous / next chat |
| ☰ Options | Settings |

Cross and Circle can be swapped in **Settings > Controller**.

## 🎨 Themes

Open **Settings > Appearance > New theme**, pick your colors and save. You can
also write a small `.theme` file by hand.

📖 **[Read the theme guide](THEMES.md)** to make and share your own.

## 🔧 Build from source

**The easy way:** fork the repo and run the **Build PadChat** workflow in the
Actions tab. Download the `PadChat` artifact when it finishes.

**Locally:** install [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk)
with the pacbrew SDL2, SDL2_ttf, SDL2_image and curl libraries, then run:

```sh
make PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
```

This creates `pkg/eboot.bin`. The workflow file
[`build.yml`](.github/workflows/build.yml) shows how to assemble the app folder.

<details>
<summary>📁 <b>Project layout</b></summary>

| Path | What it is |
|---|---|
| `src/main.c` | Screens, controls and Discord requests |
| `src/theme.h` | Colors, theme files and saved settings |
| `src/ime.h` | PS5 system keyboard |
| `src/update.h` | Release check and download |
| `src/json.h` | Small JSON parser |
| `src/qrcodegen.*` | QR code generator |
| `assets/` | Fonts and certificates |
| `themes/` | Themes that ship with the app |
| `pkg/` | Package files and icons |

</details>

## 🚧 Known limits

- No true live updates: the open chat refreshes every 5 seconds (Square
  refreshes right away); the channel list doesn't
- No emoji or member list; GIFs show as a still picture
- Group chats don't show their custom icon
- Channels you can't access still appear in the list

## 🚀 Releasing (maintainer)

Raise `VERSION` in the `Makefile`, tag the release to match (for example
`v1.2.0`) and attach the `.ffpfsc`. PadChat looks for that file when it checks
for updates.

## 🙏 Credits

- [ps5-payload-dev](https://github.com/ps5-payload-dev) for the SDK and libraries
- [QR Code generator](https://www.nayuki.io/page/qr-code-generator-library) by Project Nayuki (MIT)
- [Inter](https://github.com/rsms/inter) font ([license](assets/FONT-LICENSE.txt))
