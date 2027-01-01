# Make your own PadChat theme

A theme is 10 colors and a name. You don't need to know how to code.

- [Option A: make it on your PS5](#option-a-make-it-on-your-ps5) (easiest)
- [Option B: write a theme file](#option-b-write-a-theme-file)
- [What each color changes](#what-each-color-changes)
- [Share your theme](#share-your-theme)
- [Troubleshooting](#troubleshooting)
- [For developers](#for-developers)

## Option A: make it on your PS5

1. Press **Options** to open settings and go to **Appearance**.
2. Pick the theme closest to what you want. Your new theme starts as a copy of it.
3. Choose **New theme**.
4. Select **Name** and type one with the PS5 keyboard.
5. Select a color, for example **Chat background**:
   - **Up / Down** picks Hue, Saturation or Brightness.
   - **Left / Right** changes it. **L1 / R1** takes bigger steps.
   - **Square** lets you type an exact hex code such as `#1a2b3c`.
   - **Circle** when you're done.
6. Choose **Save theme** (or press **Options**).

The preview on the right changes as you edit. To change or delete a theme later,
select it in Appearance and choose **Edit theme**.

Your theme is saved as a text file in `/data/padchat/themes/` (or in the app's
`themes/` folder if `/data` can't be written).

## Option B: write a theme file

1. Copy [`themes/example.theme`](themes/example.theme) and rename it, for example
   `ocean.theme`. It must end in `.theme` (some editors secretly add `.txt`).
2. Edit the colors. Each line is `key = #RRGGBB`:

```
name      = Ocean
rail      = #0b1f2a
sidebar   = #102b39
chat      = #143444
input     = #1c4457
highlight = #24556c
border    = #24556c
text      = #eef7fb
muted     = #8fb0c0
accent    = #2bb3c0
danger    = #ff7070
```

3. Copy it to `/data/padchat/themes/` on the PS5 with FTP.
4. Open settings, go to **Appearance**, and press Left / Right on **Theme**.
   Theme files are re-read every time settings opens, so no restart is needed.

Any web "color picker" will give you hex codes.

### A light theme to start from

```
name      = Daylight
rail      = #e3e5e8
sidebar   = #f2f3f5
chat      = #ffffff
input     = #ebedef
highlight = #d9dce1
border    = #d4d7dc
text      = #202225
muted     = #5c5e66
accent    = #4752c4
danger    = #c62f33
```

## What each color changes

| Key | In the editor | What it colors |
|---|---|---|
| `name` | Name | Name shown in settings (defaults to the file name) |
| `rail` | Server column | Server icons column and top bar |
| `sidebar` | Sidebar | Channel list, settings menu, link cards |
| `chat` | Chat background | Message area and settings page |
| `input` | Message box | Message box, your name box, setting controls |
| `highlight` | Selection | Selected channel, message or setting |
| `border` | Divider lines | Thin lines between areas |
| `text` | Main text | Names and messages |
| `muted` | Muted text | Times, channel names, help text |
| `accent` | Accent | Links, selection bar, switches, buttons |
| `danger` | Danger | Errors, Log out, Delete |

**Keeping it readable:** make `text` very different from `chat`, `sidebar` and
`input` (light on dark, or dark on light), and make `highlight` a little
different from `sidebar` and `chat` so you can see what's selected.

## Share your theme

**Send the file.** Anyone can drop your `.theme` into `/data/padchat/themes/`.

**Add it to PadChat with a pull request**, all in the browser:

1. Open the PadChat repository on GitHub and go to the `themes` folder.
2. Choose **Add file > Create new file** (GitHub forks the repo for you).
3. Name it `yourtheme.theme` and paste your colors.
4. Choose **Propose new file**, then **Create pull request**. A screenshot helps.

Once merged, the theme ships with the next build.

## Troubleshooting

| Problem | Cause |
|---|---|
| Theme isn't in the list | File doesn't end in `.theme`, or it's in the wrong folder |
| One color didn't change | That line needs `#` followed by exactly 6 hex digits, with the key in lowercase |
| Theme is missing but the file is there | It uses a built-in name (Dark, Black, Midnight) or another file has the same name |

If two files have the same name, the one in `/data/padchat/themes/` wins.
PadChat loads up to 40 themes. Lines it doesn't understand are ignored.

## For developers

To add a built-in theme or a new color slot, follow the guide in the comment at
the top of [`src/theme.h`](src/theme.h).
