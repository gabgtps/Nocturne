"""Desktop-specific playback for Nocturne Linux Preview."""

import json
import os
from pathlib import Path
import shutil
import signal
import subprocess


def detect(env):
    desktop = env.get("XDG_CURRENT_DESKTOP", "").lower().split(":")
    if "kde" in desktop or "plasma" in desktop:
        return "kde"
    if "gnome" in desktop:
        return "gnome"
    if env.get("XDG_SESSION_TYPE") == "wayland" or env.get("WAYLAND_DISPLAY"):
        if {"sway", "hyprland"}.intersection(desktop) or env.get("SWAYSOCK") or env.get("HYPRLAND_INSTANCE_SIGNATURE"):
            return "wayland"
        raise RuntimeError("Unknown Wayland compositor. Use --backend wayland if it supports mpvpaper.")
    if env.get("DISPLAY"):
        return "x11"
    raise RuntimeError("Start Nocturne inside your graphical desktop session.")


def command(*args):
    # The first wallpaper load can block Plasma while it starts Qt Multimedia.
    try:
        result = subprocess.run(args, text=True, capture_output=True, timeout=30)
    except subprocess.TimeoutExpired:
        raise RuntimeError(f"{Path(args[0]).name} timed out. Your desktop may be busy. Try again.") from None
    if result.returncode:
        raise RuntimeError(result.stderr.strip() or f"{args[0]} failed ({result.returncode})")
    return result.stdout.strip()


class Player:
    def __init__(self, backend, output, fit):
        self.backend = backend
        self.output = output
        self.fit = fit
        self.process = None

    def args(self, path):
        options = ["--no-config", "--no-audio", "--loop-file=inf", "--hwdec=auto-safe",
                   "--no-osc", "--no-osd-bar", "--panscan=" + ("1" if self.fit == "fill" else "0")]
        if self.backend == "wayland":
            return ["mpvpaper", "-o", " ".join(opt[2:] for opt in options[1:]), self.output, str(path)]
        return ["xwinwrap", "-ni", "-fs", "-s", "-st", "-sp", "-nf", "-b", "-ov", "-fdt",
                "--", "mpv", "-wid", "WID", *options, "--", str(path)]

    def play(self, path):
        self.stop()
        self.process = subprocess.Popen(self.args(path), start_new_session=True)

    def stop(self):
        child = self.process
        if child is None:
            return
        # xwinwrap starts mpv as a child. Target only our private process group.
        try:
            os.killpg(child.pid, signal.SIGTERM)
            try:
                child.wait(timeout=2)
            except subprocess.TimeoutExpired:
                os.killpg(child.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        child.wait()
        self.process = None


class Plasma:
    plugin = "org.nocturne.video"
    process = None

    def __init__(self, fit):
        self.bus = shutil.which("qdbus6") or shutil.which("qdbus-qt6") or shutil.which("qdbus")
        if not self.bus:
            raise RuntimeError("Install Qt D-Bus tools (qdbus6).")
        if self.plugin not in command("kpackagetool6", "--type", "Plasma/Wallpaper", "--list"):
            raise RuntimeError("Install the bundled Plasma wallpaper plugin first. See linux/README.md.")
        self.fit = fit
        self.uri = None

    def evaluate(self, body):
        script = f"""
            var plugin = "{self.plugin}";
            desktops().forEach(function(d) {{
                var previous = d.wallpaperPlugin;
                {body}
            }});
        """
        command(self.bus, "org.kde.plasmashell", "/PlasmaShell",
                "org.kde.PlasmaShell.evaluateScript", script)

    def play(self, path):
        self.uri = path.as_uri()
        self.evaluate(f"""
            d.wallpaperPlugin = plugin;
            d.currentConfigGroup = ["Wallpaper", plugin, "General"];
            if (previous !== plugin) d.writeConfig("PreviousPlugin", previous);
            d.writeConfig("Fit", {json.dumps(self.fit)});
            d.writeConfig("Video", {json.dumps(self.uri)});
        """)

    def stop(self):
        if self.uri:
            self.evaluate(f"""
                if (previous !== plugin) return;
                d.currentConfigGroup = ["Wallpaper", plugin, "General"];
                if (d.readConfig("Video", "") !== {json.dumps(self.uri)}) return;
                d.wallpaperPlugin = d.readConfig("PreviousPlugin", "") || "org.kde.image";
            """)
            self.uri = None


class Hanabi:
    schema = "io.github.jeffshee.hanabi-extension"
    uuid = "hanabi-extension@jeffshee.github.io"
    process = None

    def __init__(self):
        if self.uuid not in command("gnome-extensions", "list", "--enabled").splitlines():
            raise RuntimeError("Install and enable Hanabi for your GNOME Shell version first.")
        self.tool = ["gsettings"]
        local = Path(os.environ.get("XDG_DATA_HOME") or Path.home() / ".local/share")
        schemas = local / "gnome-shell/extensions" / self.uuid / "schemas"
        if (schemas / "gschemas.compiled").is_file():
            self.tool.extend(["--schemadir", str(schemas)])
        keys = self.settings("list-keys").splitlines()
        self.audio = next((k for k in ("mute", "muted", "volume") if k in keys), None)
        if "video-path" not in keys or not self.audio:
            raise RuntimeError("Hanabi needs video-path and a mute or volume setting.")
        self.original = {}
        self.written = {}

    def settings(self, action, *args):
        return command(*self.tool, action, self.schema, *args)

    def set(self, key, value):
        if key not in self.original:
            self.original[key] = self.settings("get", key)
        self.settings("set", key, value)
        self.written[key] = self.settings("get", key)

    def play(self, path):
        if not self.written:
            self.set(self.audio, "0" if self.audio == "volume" else "true")
        self.set("video-path", json.dumps(str(path), ensure_ascii=False))

    def stop(self):
        for key in reversed(self.written):
            if self.settings("get", key) == self.written[key]:
                self.settings("set", key, self.original[key])
        self.written.clear()
        self.original.clear()


def create(backend, output, fit):
    if backend == "auto":
        backend = detect(os.environ)
    if output != "ALL" and backend != "wayland":
        raise RuntimeError("--output requires mpvpaper on Wayland.")
    if backend == "kde":
        return Plasma(fit)
    if backend == "gnome":
        return Hanabi()
    for name in (["mpvpaper"] if backend == "wayland" else ["xwinwrap", "mpv"]):
        if not shutil.which(name):
            raise RuntimeError(f"Missing {name}. See linux/README.md.")
    return Player(backend, output, fit)
