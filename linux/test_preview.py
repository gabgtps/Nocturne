"""Run with python3 -B -m unittest discover -s linux."""

from pathlib import Path
import json
import os
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import Mock, patch
import xml.etree.ElementTree as ET

import backends
import nocturne

ROOT = Path(__file__).resolve().parent


class PreviewTests(unittest.TestCase):
    def test_desktops(self):
        for name, expected in [("ubuntu:GNOME", "gnome"), ("KDE", "kde"),
                               ("Hyprland", "wayland"), ("sway", "wayland")]:
            env = {"XDG_CURRENT_DESKTOP": name, "WAYLAND_DISPLAY": "wayland-0", "DISPLAY": ":0"}
            self.assertEqual(backends.detect(env), expected)
        for desktop in ("XFCE", "MATE", "X-Cinnamon"):
            self.assertEqual(backends.detect({"DISPLAY": ":0", "XDG_CURRENT_DESKTOP": desktop}), "x11")
        with self.assertRaises(RuntimeError):
            backends.detect({"WAYLAND_DISPLAY": "wayland-1", "DISPLAY": ":0"})
        with self.assertRaises(RuntimeError):
            backends.detect({})

    def test_local_files_and_rotation(self):
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "night sky & café.mp4"
            path.touch()
            self.assertEqual(nocturne.videos([path, path]), [path.resolve()])
            for bad in (tmp, "https://example.invalid/video.mp4", path.with_suffix(".missing")):
                with self.assertRaises(ValueError):
                    nocturne.videos([bad])
        lib = nocturne.Library(list(range(6)))
        for _ in range(20):
            cycle = []
            for _ in lib.paths:
                video = lib.next_video(True)
                self.assertNotEqual(lib.current, video)
                lib.current = video
                cycle.append(video)
            self.assertEqual(sorted(cycle), lib.paths)
        lib.current = 5
        self.assertEqual(lib.next_video(False), 0)

    def test_commands(self):
        video = Path("a's video; $HOME.mp4").resolve()
        for name in ("wayland", "x11"):
            args = backends.Player(name, "DP-1", "fit").args(video)
            self.assertEqual(args[-1], str(video))
            self.assertIn("no-audio", " ".join(args))
            self.assertIn("loop-file=inf", " ".join(args))
            if name == "wayland":
                self.assertEqual(args[-2], "DP-1")
            else:
                self.assertEqual(args[args.index("-wid") + 1], "WID")
        with self.assertRaises(RuntimeError):
            backends.create("x11", "DP-1", "fill")
        with patch("backends.shutil.which", return_value=None), self.assertRaises(RuntimeError):
            backends.create("wayland", "ALL", "fill")

    @patch("backends.command")
    @patch("backends.shutil.which", return_value="qdbus6")
    def test_plasma(self, which, run):
        package = ROOT / "plasma"
        meta = json.loads((package / "metadata.json").read_text(encoding="utf-8"))
        self.assertEqual(meta["KPlugin"]["Id"], backends.Plasma.plugin)
        names = {e.get("name") for e in ET.parse(package / "contents/config/main.xml").iter() if e.get("name")}
        self.assertTrue({"Video", "Fit", "PreviousPlugin"} <= names)
        run.return_value = backends.Plasma.plugin
        player = backends.create("kde", "ALL", "fill")
        path = Path("example #1 ' & %.mp4").resolve()
        player.play(path)
        self.assertIn(path.as_uri(), run.call_args.args[-1])
        player.stop()
        self.assertIn("PreviousPlugin", run.call_args.args[-1])

    def test_gnome_preserves_external_changes(self):
        values = {"mute": "false", "video-path": "'old.mp4'"}

        def fake(*args):
            if args[0] == "gnome-extensions":
                return backends.Hanabi.uuid
            if "list-keys" in args:
                return "\n".join(values)
            if "get" in args:
                return values[args[-1]]
            values[args[-2]] = args[-1]
            return ""

        with patch("backends.command", side_effect=fake):
            player = backends.Hanabi()
            player.play(Path("sample.mp4"))
            self.assertEqual(values["mute"], "true")
            player.play(Path("next.mp4"))
            player.stop()
            self.assertEqual(values, {"mute": "false", "video-path": "'old.mp4'"})
            player.play(Path("sample.mp4"))
            values["video-path"] = "'manual.mp4'"
            player.stop()
            self.assertEqual(values["video-path"], "'manual.mp4'")

    @unittest.skipUnless(sys.platform == "linux", "Linux process groups")
    def test_process_cleanup(self):
        player = backends.Player("wayland", "ALL", "fill")
        with patch.object(player, "args", return_value=[sys.executable, "-c", "import time; time.sleep(30)"]):
            player.play(Path("one"))
            first = player.process
            player.play(Path("two"))
            self.assertIsNotNone(first.returncode)
            player.stop()
            player.stop()
            self.assertIsNone(player.process)

    @unittest.skipUnless(sys.platform == "win32" or os.getenv("DISPLAY"), "Requires Xvfb")
    def test_panel(self):
        import tkinter as tk
        root = tk.Tk()
        root.withdraw()
        player = Mock(process=None)

        def exercise():
            controls = root.winfo_children()[0].winfo_children()
            buttons = {w.cget("text"): w for row in controls for w in row.winfo_children()
                       if w.winfo_class() == "TButton"}
            buttons["Next"].invoke()
            buttons["Stop"].invoke()
            root.quit()

        root.after(50, exercise)
        root.after(3000, root.quit)
        with patch("tkinter.Tk", return_value=root), patch("backends.create", return_value=player):
            nocturne.panel(Mock(), nocturne.Library([Path("first"), Path("second")]))
        root.destroy()
        self.assertEqual(player.play.call_count, 2)
        player.stop.assert_called_once()


if __name__ == "__main__":
    unittest.main()
