# Nocturne 1.7.0 · Linux preview

Play a local video behind your desktop icons. The controller selects one backend for the current session. It uses Python's standard library and delegates decoding to the desktop or an external player. There is no background service. The optional library window loads Tk only when opened.

## Quick start

Use a graphical Linux session with Python 3.10+ and a backend from the table below. The library window needs Python Tk and Linux 5.3+ with pidfd support for external players. Install dependencies as a regular desktop user through your distribution where possible.

From the repository root:

```sh
python3 -B linux/nocturne.py
python3 -B linux/nocturne.py "$HOME/Videos/night sky.mp4"
python3 -B linux/nocturne.py --panel "$HOME/Videos/morning.mp4" "$HOME/Videos/dusk.mp4"
```

Run one command at a time. No arguments opens the library. **Add** selects one or more local videos and starts the first one. Double-click a title or press Enter to play. **Next** follows library order. **Shuffle** plays each entry once per cycle and avoids repeats at cycle boundaries. Choose **Minutes** to rotate automatically. **Stop** ends playback. Closing the panel ends the session. The library lasts for the current session.

A single file starts foreground playback without the library. Keep the terminal open and press Ctrl+C to stop. Use one Nocturne instance per session. The preview accepts local paths only.

## Desktop setup

| Desktop | Requirements | Target |
| --- | --- | --- |
| KDE Plasma 6 | Bundled wallpaper plugin, Qt 6 Multimedia QML module, kpackagetool6 and qdbus6 | All Plasma desktops |
| GNOME | Enabled [Hanabi](https://github.com/jeffshee/gnome-ext-hanabi) extension compatible with your Shell version, gsettings and gnome-extensions | Hanabi's configured displays |
| Sway, Hyprland | [mpvpaper](https://github.com/GhostNaN/mpvpaper) and libmpv | All outputs or one named output |
| X11, including Xfce, MATE and Cinnamon | [xwinwrap](https://github.com/mmhobi7/xwinwrap) and mpv | One window across the X screen |

On Debian or Ubuntu the optional panel package is `python3-tk`. For example, on X11 with xwinwrap already installed, install `mpv` and `python3-tk` and run the first command above. X11 desktop managers can cover the wallpaper or its icons. Use a test session to check layering.

### KDE Plasma 6

Install the user-local plugin once before starting Nocturne. The Qt module is commonly packaged as `qml6-module-qtmultimedia` on Debian-based systems. Run these commands from the repository root.

```sh
kpackagetool6 --type Plasma/Wallpaper --install ./linux/plasma
python3 -B linux/nocturne.py --backend kde --fit fit "$HOME/Videos/sky.mp4"
```

For subsequent plugin updates, replace `--install` with `--upgrade`. Each desktop runs a Qt Multimedia player. Stop restores the previous wallpaper plugin on desktops still showing the session video. After a forced shutdown, select your preferred wallpaper in Plasma settings. To uninstall after switching away, run `kpackagetool6 --type Plasma/Wallpaper --remove org.nocturne.video`.

### GNOME

Install and enable Hanabi separately. Confirm that it can play the file in its own preferences. Nocturne uses Hanabi's GSettings schema to mute playback and set the video. Stop restores the prior settings for keys still matching the values Nocturne set. Hanabi controls scaling and pause rules. Disable its own video rotation when using Nocturne's timer. After a forced shutdown, restore your video and audio preferences in Hanabi.

### Wayland and X11

```sh
python3 -B linux/nocturne.py --backend wayland --output DP-1 "$HOME/Videos/sky.mp4"
python3 -B linux/nocturne.py --backend x11 --fit fill "$HOME/Videos/sky.mp4"
```

Use the output name from your compositor, such as `DP-1`. Avoid running a second wallpaper renderer on the same output. The player runs in its own process group and stops when you close Nocturne. Fit preserves the full frame with borders. Fill crops to cover the display. Both modes preserve aspect ratio. The mpv backends request hardware decoding when available. Codec support and resource use depend on the driver and desktop.

## Preview scope and verification

The Windows build, installer, settings and updater are independent. This preview covers local playback, library controls and timed rotation. Windows scheduling, global shortcuts, per-app rules, startup and optimization are outside this preview.

Run `python3 -B -m unittest discover -s linux -v` from the repo root. The workflow uses Xvfb for Tk and a disposable child process for lifecycle checks. Desktop services are simulated. For a live smoke test, use a disposable desktop session and two local files. Verify silent looping, Next, Shuffle, a timed switch, Stop, desktop icons and restoration. Test the chosen output on a second display. Measure idle CPU, GPU and memory with the same 1080p clip on each backend.
