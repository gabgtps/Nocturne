# Contributing to Nocturne

Build from the repository root using the [README](README.md). Keep each pull request focused on one change. Describe the user-visible effect and include the checks you ran.

## Source map

| File | Responsibility |
| --- | --- |
| `src/main.cpp` | Application lifecycle, tray menu, file picker and preferences |
| `src/panel.cpp` | Win32 panel, menus, thumbnails and drag-and-drop |
| `src/player.cpp` | Media Foundation playback, Direct3D and DirectComposition |
| `src/startup.h` | Temporary startup decoder for compatible local videos |
| `src/desktop.cpp`, `src/monitor.cpp` | Desktop integration, monitor coverage and power state |
| `src/transcode.cpp` | Background video optimization |
| `Nocturne.iss` | Per-user Windows installer |

## Check your change

- Run `build.bat` and review compiler warnings.
- For UI changes, check an empty library, keyboard navigation, and display scaling at 100% and 125%.
- For playback changes, test Open, drag-and-drop, switching videos, pause, resume and Quit. Confirm that quitting restores the desktop.
- For performance changes, report the codec, resolution, frame rate, hardware and sample count. Measure the first visible frame and first motion separately.
- For packaging changes, test installation and removal in a disposable Windows profile.

## Report a problem

Include the Windows build, GPU, scaling, monitor refresh rate, steps to reproduce, and expected and actual behavior. For video issues, include the codec and dimensions. Remove personal paths, account names and private media from screenshots and logs.

Keep local videos, generated binaries, signing keys and settings out of pull requests. If you contribute an asset, document its origin and license.
