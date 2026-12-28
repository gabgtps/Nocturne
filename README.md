<p align="center"><img src="assets/frames.svg" width="64" alt=""></p>
<h1 align="center">Nocturne</h1>
<p align="center">Turn local videos into live wallpapers on Windows.</p>
<p align="center"><strong>Windows 10 &amp; 11 · x64 · C++20 · MIT</strong></p>

<p align="center"><img src="assets/twilight.png" width="640" alt="Nocturne’s default artwork showing the Tokyo skyline at dusk"></p>

Nocturne plays a muted, looping video behind your desktop icons. Drop a video into the panel, switch between wallpapers in your library, and control playback from the system tray.

- Choose **All displays** or a specific display before selecting a video. The first wallpaper initializes all displays. Screens sharing a video use one decoder.
- Choose **Fill** (crop), **Fit** (letterbox), **Stretch**, or **Center** (original size). This setting applies to all displays.
- Keep **Original FPS** for native playback or limit presentation to 24, 30 or 60 FPS across displays. The limit does not change playback speed or guarantee lower decoder usage.
- Pause automatically on battery power or when apps cover all monitors.
- Preview the wallpaper in the panel using the same video surface as the desktop.
- Create a smaller H.264 copy of an oversized video while keeping the original.
- Start with Windows and keep the wallpaper running when the panel closes.

**Linux users** can try the [v1.7.0 preview](linux/README.md) for KDE Plasma 6, GNOME, Sway, Hyprland and X11.

## Get started

1. Build the app using the instructions below, or run the setup executable if you have a packaged release.
2. Open **Nocturne** and choose **Add video**, or drag a video onto the panel.
3. Open **Settings** to adjust playback and startup. To stop Nocturne completely, choose **Quit** from the tray menu.

Playback uses Windows Media Foundation and Direct3D 11. Codec availability depends on your Windows installation and graphics hardware. If a video does not play, try an H.264 MP4.

## Build from source

Use Windows x64 with Visual Studio 2022 or Build Tools, the **Desktop development with C++** workload, and a Windows 11 SDK. Run these commands from the repository root in PowerShell.

~~~powershell
.\build.bat
.\Nocturne.exe
~~~

The build produces a standalone executable in the repository root. Quit any copy running from that location before rebuilding.

### Build the installer

Install Inno Setup 6.7.3 and run the following command after building the executable.

~~~powershell
& "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe" .\Nocturne.iss
~~~

The installer is written to `dist/`. It installs per user and offers an optional desktop shortcut.

### Command line

| Command | Behavior |
| --- | --- |
| `Nocturne.exe` | Show the panel |
| `Nocturne.exe --background` | Start in the tray |
| `Nocturne.exe "D:\Videos\night.mp4"` | Open a local video on startup |

If Nocturne is already running, launching it again brings up the existing panel.

## Playlists

- Right-click a thumbnail and choose **Schedule daily** to show it at a set hour (24-hour local clock). Choose the same hour again to remove it. The latest scheduled wallpaper applies to all displays on startup or resume, including yesterday's last slot before the first change of the day. Auto change continues from each scheduled switch.
- Turn on **Settings → Global hotkeys** to use **Ctrl+Alt+P** for manual pause and **Ctrl+Alt+N** for the next wallpaper. Both shortcuts work from the tray and use the same playlist as the panel.
- Open **Settings → Pause for specific apps** to pause playback and the rotation timer while a chosen app has focus. Pick from **Running apps** or enter names such as `game.exe;obs64.exe`. Other pause conditions still apply.

Open **Playlist** to play the library in order or turn on **Shuffle** to play each available item once per cycle without consecutive repeats. Right-click thumbnails and choose **Add to playlist** to make a selection in that order. A check mark identifies selected videos. **Use full library** clears the selection without deleting videos.

Select a display or **All displays**, then enable **Auto change** with at least two videos. The target stays fixed when you browse other displays. Choose an interval of 1, 5, 10, 15, 30 or 60 minutes. The countdown pauses on manual pause, battery pause, lock and display sleep. When other windows cover the desktop, the countdown continues and one pending change runs when the desktop becomes visible. **Next wallpaper** advances immediately.

## Updates

Nocturne checks [GitHub Releases](https://github.com/gabgtps/Nocturne/releases) in the background once a day by default. Turn off **Check daily for updates** in Settings to use manual checks only. Checks send the app version in the user agent, without video paths or settings.

Select **Download** in Settings to fetch the standalone Windows executable from GitHub Releases. Nocturne verifies its size, SHA-256, product name and version. **Update and reopen** replaces only Nocturne.exe in its current writable folder. Windows may ask for confirmation. GitHub checksums verify file integrity. Publisher verification requires a digital signature.

The previous process checks startup for up to 30 seconds, then watches for early exits for three seconds. If launch is blocked or startup fails, it restores the previous executable and tries to reopen it. This protects the executable only. If a file lock prevents restoration, the error shows the backup path. Use the installer for first installs and upgrades from versions that only support Setup.

## Storage and privacy

The application stores video paths, titles and preferences in `nocturne.ini` beside the executable. Optimized copies go into the adjacent `Library/` folder. Use a writable folder for portable builds. Do not share your INI file in bug reports.

The startup toggle uses the current user's Windows Run registry key. On a normal launch, Nocturne also checks for the legacy Latar application and migrates its startup entry if present.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for a source map, smoke tests and reporting guidelines. The Windows build workflow checks compilation on pushes to main and pull requests.

## License and assets

The source code is available under the [MIT License](LICENSE). Cormorant Garamond is distributed under the [SIL Open Font License 1.1](assets/Cormorant-OFL.txt). See [NOTICE.md](NOTICE.md) for asset origins.
