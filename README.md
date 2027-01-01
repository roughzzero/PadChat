<div align="center">

<img src="icon0.png" width="140" alt="PadChat icon">

# PadChat

**An unofficial Discord-style chat client for jailbroken PS5 consoles**

</div>

> [!WARNING]
> Using PadChat breaks Discord's Terms of Service and can get your account
> **disabled**. Use a throwaway account. Jailbreaking has its own risks.
> Not affiliated with Discord or Sony.

## Features

- DMs and server text channels, with replies and pictures
- QR code login
- PS5 on-screen keyboard
- Custom themes ([theme guide](THEMES.md))

## Install

You need a jailbroken PS5, the homebrew launcher (websrv) and FTP.

1. Download PadChat from [Releases](https://github.com/roughzzero/PadChat/releases).
2. Copy the `PPSA09999.ffpfsc` folder to `/data/homebrew/` over FTP or USB.
3. Launch **PadChat** from the homebrew launcher.

## Login

1. Open Discord on your phone, tap **You**, the gear, then **Scan QR Code**.
2. Scan the code on your TV and approve it.

Only scan codes on your own screen. If QR login fails, press **Triangle** to
log in with a token instead (never share your token).

## Controls

| Button | Action |
|---|---|
| D-pad / left stick | Move and select |
| Cross | Open / type |
| Circle | Back |
| Triangle | Type a message |
| Square | Refresh |
| R2 | Reply |
| L2 | Newest message |
| L1 / R1 | Previous / next chat |
| Options | Settings |

## Credits

[ps5-payload-dev](https://github.com/ps5-payload-dev),
[QR Code generator](https://www.nayuki.io/page/qr-code-generator-library) by Project Nayuki (MIT),
[Inter](https://github.com/rsms/inter) font ([license](assets/FONT-LICENSE.txt))
