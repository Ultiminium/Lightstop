# Lightstop

Instant replay and recording for Linux, captured straight from the framebuffer. Website: https://lightstop.vercel.app

Lightstop keeps the last few minutes of your screen and audio in memory, all the time (you choose how long). Press
**Alt+F10** and they're saved as a clip. Press **Alt+F9** to start or stop a normal recording. It reads the image the GPU is
sending to your monitor, converts it on the GPU and encodes it with the GPU's video engine. Nothing passes through
the CPU, and capture costs a few percent of GPU time at most.

## Features

- **Framebuffer capture (KMS).** Lightstop reads what is actually on the wire to your monitor, below the
  compositor. It works the same on KDE Plasma, GNOME, Hyprland, Sway or X11, and it records fullscreen games that
  bypass the compositor. No screen-share prompt, no portal picker.
- **Native resolution and refresh rate.** By default it records at your monitor's own resolution and refresh rate,
  paced by the display's vblank, so every recorded frame is a frame your monitor showed. 144 Hz, 240 Hz and VRR
  all work.
- **Quality presets.** Performance, Balanced and Maximum, or Custom with any resolution, frame rate and bitrate.
  Balanced keeps small, distant text (nametags, chat, HUDs) readable at 1440p/120.
- **Record specific apps** (KDE Plasma). Record only the windows of the apps you choose, with or without their
  sound, also while they're covered by other windows. Lightstop follows whichever chosen app has focus. No
  screen-share prompt here either.
- **HDR.** If your desktop runs in HDR, Lightstop records 10-bit HEVC with BT.2020/PQ and the mastering-display
  metadata. It can also tone-map HDR down to SDR for sharing.
- **Any framebuffer format.** 8-bit, 10-bit, 16-bit and floating-point desktops, compressed (DCC/CCS) buffers,
  hardware cursor and overlay planes, and the display's colour pipeline (LUTs, CTM, DRM colorops) are all
  reproduced on the GPU.
- **Codecs.** H.264 by default for SDR, because it plays everywhere you share a clip. HEVC 10-bit for HDR, AV1 if
  you want it. If an encoder isn't available, Lightstop falls back to the next one.
- **Audio.** Desktop audio and, optionally, your microphone, each on its own track, kept in sync with the video.
  Captured through PipeWire, so it follows your default device when you switch headphones.
- **An app, not just a service.** Lightstop has a window with:
  - **Home:** instant replay on/off, save, record, and what is being captured.
  - **Clips:** a gallery with thumbnails, including HDR clips. Play in the app, copy into a chat, rename, show in folder,
    move to trash.
  - **Player:** clips play inside Lightstop, and so does any other video (or picture) opened from the app or
    with "Open with" in a file manager. Mark a start and end (I / O keys), then save a lossless trim or send it to
    Render. Frame stepping (, and .), speed, fullscreen.
  - **Render:** after the fact, trim a clip, change its frame rate (motion interpolation, frame blending or
    duplication), add motion blur, upscale or downscale it (Lanczos, bicubic, spline, nearest for pixel art,
    GPU), and re-encode it on the GPU or CPU. HDR clips stay HDR.
  - **Settings:** every option, nothing to edit by hand. Any number can be set to a custom value.
  - **A tray icon:** closing the window keeps the instant replay running.
- **Hotkeys you set in the app.** Click a hotkey in Settings and press the keys you want. Lightstop registers them
  with the desktop the native way, with no confirmation dialog: KDE's global shortcuts on Plasma, custom
  shortcuts on GNOME, the shortcuts portal elsewhere. If a key is already taken, Lightstop says by what.
- **Crash-safe files.** Clips are written under a hidden temporary name and renamed when complete. Recordings are
  fragmented MP4, so a crash or power loss still leaves a playable file.

## Requirements

- Linux with a KMS display driver (amdgpu, i915/xe, nouveau...).
- A GPU with **VAAPI** video encoding: AMD (Mesa radeonsi) or Intel (intel-media-driver). NVIDIA is not
  supported yet (its driver has no VAAPI encoder; an NVENC backend is planned).
- PipeWire for audio. Without it, Lightstop records video only.
- FFmpeg 6 or newer (the `ffmpeg` command too, for the Render tab), Mesa (EGL/GLES 3.1), libdrm, libva, libcap, GLib, and Qt 6.5+ (Quick, SVG, OpenGL), libmpv (the player) for the app.
  `-DLIGHTSTOP_APP=OFF` builds only the daemon and command line.

## Install

**Arch Linux, CachyOS, Manjaro, EndeavourOS:** download the package from the
[latest release](https://github.com/Ultiminium/Lightstop/releases/latest), then:

```sh
sudo pacman -U lightstop-0.1.0-1-x86_64.pkg.tar.zst
```

Or from a source checkout: `cd packaging/arch && makepkg -si`. An AUR package (`yay -S lightstop`) is coming.

Open **Lightstop** from your app menu. From then on it starts with your desktop, in the tray. Switch that off in
Lightstop's settings if you prefer.

Lightstop never asks for a password while it runs. The two things that need root happen once, during the
package install:

- The small capture helper gets the one capability needed to read the screen (see [Privileges](#privileges)).
- `/home/replay` is created as a shared clips folder. Like `/tmp`, everyone can save there, but nobody can
  delete another user's clips.

Uninstalling removes `/home/replay` only if it is empty.

**Other distributions.** Packages are not available yet. Build and install with CMake:

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr && cmake --build build
sudo cmake --install build      # also grants the helper its capability
```

Packagers: run `setcap cap_sys_admin+ep /usr/lib/lightstop/lightstop-kms` in the post-install step (file
capabilities don't survive a `DESTDIR` staging install), and create `/home/replay` as root with mode 1777
containing a `.lightstop` file that says `shared`. `packaging/arch/lightstop.install` does both.

## Use

Open **Lightstop** from your app menu. Everything is in its window and tray icon. The hotkeys work everywhere,
also in fullscreen games:

| Action | Default hotkey | Command |
|---|---|---|
| Save the instant replay | Alt+F10 | `lightstop save` (or `lightstop save 30` for the last 30 s) |
| Start / stop recording | Alt+F9 | `lightstop record` |
| Turn instant replay on / off | Alt+Shift+F10 | `lightstop replay` |
| Change a hotkey | Settings in the app | `lightstop bind save-replay Ctrl+F8` |
| See what Lightstop is doing | | `lightstop status` |
| Check your setup | | `lightstop doctor` (also "Check setup" in the app) |

With instant replay off, Lightstop captures nothing until you record. The capture side runs in the background
(`lightstop daemon`, started by the app or with your desktop), so closing the window never stops the replay. It
also responds to signals: `SIGUSR1` saves the replay, `SIGUSR2` toggles recording, `SIGHUP` reloads the config.

**Clips folder.** Clips go to `/home/replay`, which the package creates. If a `/home/replay` that isn't
Lightstop's already exists, Lightstop uses `~/.var/replay` instead and puts a `~/replay` shortcut in your home
folder. You can choose any folder in Settings.

## Configure

The app's Settings page covers everything. Underneath, settings live in `~/.config/lightstop/lightstop.conf`,
where every option is documented; after editing it by hand, run `lightstop reload`. The most
useful ones:

```ini
preset = balanced        # performance, maximum, or custom (uses resolution / fps / bitrate_mbps)
capture = screen         # or apps, with apps = Minecraft* 1.21.11:audio, firefox
monitor = auto           # or DP-1, HDMI-A-1, eDP-1 ... (lightstop monitors)
resolution = native      # or 1920x1080
fps = native             # or 60
codec = auto             # h264, hevc, av1
hdr = auto               # off = tone-map HDR to SDR
replay_seconds = 120
microphone = false
```

## How it works

```
 lightstop-kms (cap_sys_admin)          lightstop daemon (your user)
 ┌─────────────────────────┐  dmabuf   ┌────────────────────────────────────────────────────────────┐
 │ drmModeGetFB2 per vblank├──────────►│ EGL import ─► GLES shader: planes + colour pipeline ─► Y'CbCr │
 └─────────────────────────┘  (fd 3)   │                                   │ (written into VA surface) │
                                       │ VAAPI encoder (H.264/HEVC/AV1) ◄──┘                           │
 PipeWire (desktop / mic) ────────────►│ AAC ─► replay ring (RAM) ─► MP4/MKV on save / recording       │
                                       └────────────────────────────────────────────────────────────┘
```

### Privileges

Reading another program's framebuffer needs `CAP_SYS_ADMIN`. That privilege is confined to `lightstop-kms`, a
650-line helper (plus its 150-line protocol header). The package grants it as a file capability at install time,
and nothing else is ever elevated. The helper opens only `/dev/dri/cardN`, keeps no capability but
`CAP_SYS_ADMIN`, sets `no_new_privs`, never touches pixel memory, and talks only to the daemon that started it (an inherited socket).
The daemon runs as you, and its control socket accepts only your user.

## Known limitations

- One monitor at a time (choose it with `monitor =`).
- A monitor rotated by the compositor is recorded in the panel's native orientation.
- Colour pipelines set through vendor-private properties (e.g. gamescope's AMD-specific ones) aren't reproduced.
  The picture is still captured, but colours may differ from the screen.
- Recording specific apps needs KDE Plasma (GNOME offers window capture only through a permission dialog).
- It can't be packaged as a Flatpak (file capabilities don't exist inside a sandbox).

## License

Lightstop is free software under the [Mozilla Public License 2.0](LICENSE). You can use, change and redistribute
it, also commercially and inside other projects; changes to Lightstop's own files stay open under the MPL. The
name and logo are not covered by the license: see [TRADEMARKS.md](TRADEMARKS.md). Contributions are welcome under
the terms in [CONTRIBUTING.md](CONTRIBUTING.md).

Copyright (c) 2026 Ultiminium.
