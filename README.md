<p align="center">
  <img src="assets/striker.svg" width="120" height="120" alt="">
</p>

<h1 align="center">Striker</h1>

<p align="center">a wayland terminal unlike any other</p>

[Why make Striker ?](#why-bother-making-another-terminal-emulator-) · [Details](#technical-details) · [Install/build](#install) · [Configuration](#configuration)

## Why bother making another terminal emulator ?

**BOUNCING LETTER ANIMATIONS**

![Letters bouncing into place in Vim](media/typing.gif)

name another terminal that has these.

### Job system

Need a shell while your build is still running? Press **Ctrl+Shift+J**, then **P**. Striker hides that window and opens a fresh shell. Your build keeps running in the background.

![Hiding a terminal window and bringing it back from the Jobs list](media/jobs.gif)

**Ctrl+Shift+J** again to get a list and bring your parked session back.

### History search

Press **Ctrl+Shift+H** to get a history view. Works with interactive fish 4 and non-login Bash.

![Searching shell history with Ctrl+Shift+H](media/history.png)

### Benchmarks

Faster startup than Alacritty

| Terminal          | Time to first output |
| ----------------- | -------------------: |
| Striker Alpha 0.5 |                96 ms |
| Alacritty 0.17.0  |               204 ms |

*Median of five warm launches each on my machine, measured by screenshot in nested Niri.*

and more :)

## Technical details

A Linux terminal made for Wayland. Written mostly in [Goose](https://github.com/aardappel/goose).

Striker draws directly into GPU buffers with **OpenGL ES** and shares them with Wayland via **DMA-BUF**. Rendering gets its own thread, so even if the GPU stalls, your shell keeps taking input.

Every cell is exactly twice as tall as it is wide. That makes a half block `▀` a perfect square, even when you zoom. Striker draws its own blocks, box borders and Braille dots, so your choice of font won’t put gaps in a graph or break up a border.

**Transparency works inside apps, too.** Open Vim with a theme that paints its own background and you can still see through it. The text stays solid. In Alacritty, that takes [an extra setting](https://alacritty.org/config-alacritty.html); in Striker it’s the default.

## Install

Linux x86-64, Wayland and glibc 2.38+. The installer needs `curl` and `zstd`.

```sh
curl -fsSL https://raw.githubusercontent.com/D0nnieD4rk0/striker/main/install.sh | sh
```


### Build from source (it's fast, I promise)

You'll need the [Goose compiler](https://github.com/aardappel/goose) (tested with v2026.6).

```sh
make install PREFIX="$HOME/.local"
```

<details>
<summary>Build dependencies</summary>

- GNU Make, C11 and C++17 compilers, `pkg-config`, `wayland-scanner` and `wayland-protocols`.
- Development files for EGL, OpenGL ES 2, FreeType, Fontconfig, libvterm, Wayland, libxkbcommon, libsystemd, GLib and toml++.
- For Bash history: matching Bash loadable builtin headers and Readline.

</details>

## Configuration

`~/.config/striker/striker.toml`

```toml
[window]
opacity = 180
padding = { x = 12, y = 8 }
decorations = "none"

typing_animation = "bounce"
cursor_animation = "neovide"
cursor_animation_strength = "strong"
cursor_shape = "beam"

[font]
normal = { family = "JetBrains Mono", style = "Regular" }
size = 12.0

[scrolling]
history = 5000
lines_per_tick = 3

[selection]
copy_on_select = true
```

Use a font you have installed, or leave out `normal` to use the default. Changes apply on save, except `decorations`, which takes effect on the next launch.

## Keybindings

| Keys | Action |
| --- | --- |
| `Ctrl+Shift+J` | Open Jobs. `P` parks the session, `Enter` brings one back. |
| `Ctrl+Shift+H` | Search command history. `Enter` inserts the command without running it. |
| `Ctrl+Shift+F` / `Ctrl+Shift+B` | Search terminal output forward / backward |
| `Ctrl+Shift+C` / `Ctrl+Shift+V` | Copy / paste |
| `Shift+Page Up` / `Shift+Page Down` | Scroll up / down |
| `Ctrl++` / `Ctrl+-` / `Ctrl+0` | Zoom in / out / reset |

[Example config](examples/striker.toml) · [Apache 2.0](LICENSE) · [Bash integration: GPLv3](src/bash/LICENSE) · Copyright 2026 Alexander Raill
