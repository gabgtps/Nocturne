# Nocturne

Shared instructions for Codex and Claude Code. Maintain project guidance here.
Keep CLAUDE.md as a single import of this file.

## Development guidelines

- Use English for identifiers, comments and technical documentation.
- Start with `git status --short`. Preserve uncommitted work. Never commit, push, tag, publish or deploy without an explicit request.
- Check callers before changing shared interfaces. Avoid unrelated refactoring.
- Prefer the smallest complete fix. Follow existing C++20 and Win32 patterns. Reuse helpers and Windows APIs before adding dependencies.
- Report changed files, checks performed and any unverified behavior.

## Where to work

Nocturne is a lightweight Windows x64 live wallpaper app. See [README.md](README.md) for user behavior and [CONTRIBUTING.md](CONTRIBUTING.md) for the source map and manual checks.

- Start at `src/main.cpp` for the single-instance message loop, tray commands, settings, pause decisions and display targeting. Check `src/app.h` for shared interfaces and message IDs.
- Trace UI actions through `src/panel.cpp` and `src/app.rc`. Keep keyboard access, DPI scaling and the existing visual style.
- Trace playback through `src/player.cpp` (Media Foundation, Direct3D 11, DirectComposition). Check `src/desktop.cpp` for Explorer integration and `src/monitor.cpp` for coverage detection.
- Use `src/playlist.h` for rotation and shuffle. Use `src/automation.cpp` and its header for schedules, foreground app rules and global hotkeys.
- Windows sign-in startup lives in `src/main.cpp` and `Nocturne.iss`. The decoder in `src/startup.h` handles initial video playback.
- Check `src/update.cpp` for standalone executable updates and rollback. Keep release asset names consistent with `.github/workflows/release.yml`.

## Behavior to preserve

- Keep blocking work off the UI thread. Reuse the coalesced timer for automation. Avoid extra polling, unbounded frame queues and stale media callbacks. Release handles, COM resources and registered hotkeys on shutdown.
- Keep manual pause independent of battery, lock, display sleep, app rules and desktop coverage. Clearing one reason must respect the others.
- Keep rotation bound to its chosen display while browsing. While covered, defer at most one change. Share shuffle state between automatic and manual advances.
- Evaluate daily schedules in local time across midnight and resume. Apply the latest slot once to all displays. Keep schedule and playlist indices aligned when removing library items.
- Preserve existing UTF-16 `nocturne.ini` settings beside the executable. Keep private paths, media, local settings, keys and generated binaries out of Git.
- Preserve disabled Windows startup. Keep enabled entries pointed at the installed executable with `--background`. Prevent dev and portable launches from taking over an installation. Preserve legacy Latar migration.
- Preserve update integrity checks, startup acknowledgement and rollback. Test registry, installer and replacement behavior in isolation from the user's live installation.

## Build and validate

- Run the smallest relevant check first. For source changes, run `.\build.bat` from the repo root in PowerShell and review warnings. See the README for MSVC, SDK and Inno Setup prerequisites.
- For version-sensitive tests, set `$env:NOCTURNE_VERSION` to the intended numeric version before building. The local fallback is `1.0.0`. Do not edit generated `obj/version.h`.
- For installer changes, compile `Nocturne.iss` after the EXE. Use a disposable Windows profile for install and uninstall tests.
- Follow the relevant manual checks in CONTRIBUTING.md. Distinguish build success, simulated tests and actual desktop testing. Review `git diff --stat`, targeted diffs, untracked files and `git diff --check`.
- Use Conventional Commits for release versioning. Pushes to main can trigger a release. Check `.github/release.py` and the release workflow before changing versioning.
