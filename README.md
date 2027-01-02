<div align="center">

<img src="icon0.png" width="140" alt="PadChat icon">

# PadChat

**An unofficial Discord-style chat client for jailbroken PS5 consoles**

![Platform](https://img.shields.io/badge/platform-PS5%20homebrew-0070d1)
![Language](https://img.shields.io/badge/language-C%20%2F%20SDL2-555555)
![License](https://img.shields.io/badge/license-GPL--3.0-blue)

[✨ Features](#-features) · [📦 Install](#-install) · [🔑 Log in](#-log-in) · [🎮 Controls](#-controls) · [🔄 Updates](#-updates)

</div>

> ⚠️ **Warning:** using PadChat breaks Discord's Terms of Service and can get your
> account disabled. Use a throwaway account. Jailbreaking has its own risks.
> Not affiliated with Discord or Sony.

## ✨ Features

| | |
|---|---|
| 💬 **Chat** | DMs and server text channels, with replies, mentions and pictures |
| 👥 **Friends** | Send, accept and ignore friend requests |
| 📱 **Login** | Scan a QR code, or paste a token |
| ⌨️ **Keyboard** | The PS5's own on-screen keyboard |
| 🎨 **Themes** | Make your own ([theme guide](THEMES.md)) |
| 🔄 **Updates** | From GitHub releases, after asking |

## 🧰 Requirements

- A jailbroken PS5 with fake-signed app support (such as kstuff)
- ShadowMount+ (1.7beta4 or newer to update without the helper)
- A payload loader on port 9021 for updates the app cannot do itself,
  including the first update of a `.ffpfsc` install

## 📦 Install

1. Copy `PPSA09999.ffpfsc` to `/data/homebrew/` by FTP. Do not unzip or rename it.
2. Start **PadChat** from the home screen.

Or unzip `PPSA09999.zip` and copy the `PPSA09999` folder instead. Keep only one of the two.

## 🔑 Log in

On your phone open Discord, then **Scan QR Code** in the settings, and scan the code
on the TV. If Discord asks for a CAPTCHA, the TV shows a second code: scan that one with
your phone's camera (same Wi-Fi) and solve it. Only scan codes on your own screen. Or open the address shown on the TV
from a device on the same Wi-Fi and paste your token. Never share your token.

## 🎮 Controls

Everything is reached with the D-pad or left stick: left and right move between the
server column, channel list, chat and people panel; up and down move inside one.

| Button | Action |
|---|---|
| 🕹️ D-pad / left stick | Move between columns and items |
| ✖️ Cross | Open. In chat: type, or actions on the selected message |
| ⭕ Circle | Back |
| 🔺 Triangle | Type a message |
| 🟪 Square | Refresh or retry |
| R2 | Reply |
| L2 | Newest message |
| R1 | In chat: send a file from the PS5 or a USB drive |
| L1 | In a DM or voice channel: start or join a call, then move to its buttons |
| ☰ Options | Settings |

## 👥 Friends and mentions

Open **Direct Messages > Friends** to see friends, accept or ignore requests, or add
someone by username. Select a person in the people panel for their profile card.
The panel lists who wrote in the loaded messages, not every server member.

Type `@username` or `#channel-name` and PadChat sends a real mention. Discord may
demand a CAPTCHA for friend requests; PadChat cannot solve that one.

## 📎 Files

Press **R1** in a chat to pick a file and send it. To save files someone sent, select the
message, press **Cross** and choose **Save files**. They go to `/data/padchat/downloads/`.
Discord limits upload size by account.

## 🔄 Updates

PadChat asks before installing. A `.ffpfsc` install becomes a `PPSA09999` folder on
its first update. The previous version is kept in `/data/padchat-update/`.

Your login, settings, themes and log are in `/data/padchat/` (in the app's own
storage if `/data` cannot be written), so updates keep them.

## 🛠️ Problems

Send `/data/padchat/padchat.log` and `/data/padchat-update.log`, your firmware and
your ShadowMount+ version. Check logs before sharing them.

## 🔧 For developers

See the top of `build.sh`. `tools/test_updater.sh` tests the updater on a PC.
`tools/desktop/run.sh` runs the app on a PC against a fake Discord.
A release needs a `vX.Y.Z` tag, `PPSA09999.zip` (the updater downloads this one),
the source zip, and optionally `PPSA09999.ffpfsc`.

## 📄 License

GPL-3.0. See `LICENSE-GPL3` and [CREDITS.md](CREDITS.md).
