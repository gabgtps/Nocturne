"""Nocturne Linux preview. Run without arguments for the library window."""

import argparse
from contextlib import contextmanager
import os
from pathlib import Path
import random
import signal
import subprocess
import sys
from threading import Event

import backends

VERSION = "1.7.0-preview"


def videos(names):
    paths = []
    for name in names:
        path = Path(name).expanduser().resolve()
        if not path.is_file() or not os.access(path, os.R_OK):
            raise ValueError(f"Cannot read video: {name}")
        if path not in paths:
            paths.append(path)
    return paths


class Library:
    def __init__(self, paths):
        self.paths = paths
        self.current = None
        self.deck = []

    def next_video(self, shuffle):
        if not self.paths:
            raise ValueError("Add a local video first.")
        if not shuffle:
            self.deck.clear()
            index = self.paths.index(self.current) + 1 if self.current in self.paths else 0
            return self.paths[index % len(self.paths)]
        if not self.deck:
            self.deck.extend(self.paths)
            random.shuffle(self.deck)
            if len(self.deck) > 1 and self.deck[-1] == self.current:
                self.deck[0], self.deck[-1] = self.deck[-1], self.deck[0]
        return self.deck.pop()


@contextmanager
def session(args):
    player = backends.create(args.backend, args.output, args.fit)
    try:
        yield player
    finally:
        player.stop()


def foreground(args, path):
    with session(args) as player:
        player.play(path)
        if player.process:
            code = player.process.wait()
            if code:
                raise RuntimeError(f"Wallpaper player exited with status {code}.")
        else:
            Event().wait()


def panel(args, library):
    import tkinter as tk
    from tkinter import filedialog, ttk

    root = tk.Tk()
    root.protocol("WM_DELETE_WINDOW", root.quit)
    root.title("Nocturne · Linux Preview")
    root.minsize(480, 300)
    root.columnconfigure(0, weight=1)
    root.rowconfigure(0, weight=1)
    frame = ttk.Frame(root, padding=16)
    frame.grid(sticky="nsew")
    frame.columnconfigure(0, weight=1)
    frame.rowconfigure(1, weight=1)
    ttk.Label(frame, text="Wallpaper library", font=("Sans", 14, "bold")).grid(sticky="w", pady=(0, 10))
    items = tk.Listbox(frame, height=8, exportselection=False, activestyle="none", borderwidth=0)
    items.grid(row=1, column=0, sticky="nsew")
    bar = ttk.Scrollbar(frame, command=items.yview)
    bar.grid(row=1, column=1, sticky="ns")
    items.configure(yscrollcommand=bar.set)
    status = tk.StringVar(value="Choose a video to start.")
    shuffle = tk.BooleanVar()
    interval = tk.StringVar(value="Off")
    controls = ttk.Frame(frame)
    controls.grid(row=2, column=0, columnspan=2, sticky="ew", pady=10)
    ttk.Label(frame, textvariable=status, wraplength=460).grid(row=3, column=0, sticky="w")
    player = timer = watch = None

    def cancel():
        nonlocal timer, watch
        if timer is not None:
            root.after_cancel(timer)
            timer = None
        if watch is not None:
            root.deletefilehandler(watch)
            os.close(watch)
            watch = None

    def stop():
        nonlocal player
        cancel()
        if player:
            try:
                player.stop()
            except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
                status.set(str(error))
                return
            player = None
        status.set("Stopped")

    def exited(fd, _):
        code = player.process.wait()
        stop()
        status.set(f"Player exited ({code}). Check your desktop backend and video codec.")

    def schedule(*_):
        nonlocal timer
        if timer is not None:
            root.after_cancel(timer)
            timer = None
        if player and len(library.paths) > 1 and interval.get() != "Off":
            timer = root.after(int(interval.get()) * 60000, advance)

    def play(path):
        nonlocal player, watch
        try:
            cancel()
            if player is None:
                player = backends.create(args.backend, args.output, args.fit)
            player.play(path)
            if player.process:
                watch = os.pidfd_open(player.process.pid)
                root.createfilehandler(watch, tk.READABLE, exited)
            library.current = path
            index = library.paths.index(path)
            items.selection_clear(0, tk.END)
            items.selection_set(index)
            items.see(index)
            status.set(f"Playing · {path.name}")
            schedule()
        except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
            stop()
            status.set(str(error))

    def selected(*_):
        if library.paths:
            library.deck.clear()
            play(library.paths[(items.curselection() or (0,))[0]])

    def advance():
        if library.paths:
            play(library.next_video(shuffle.get()))

    def add():
        names = filedialog.askopenfilenames(title="Add videos", filetypes=[
            ("Videos", "*.mp4 *.mkv *.webm *.mov *.m4v *.avi"), ("All files", "*")])
        try:
            for path in videos(names):
                if path not in library.paths:
                    library.paths.append(path)
                    items.insert(tk.END, path.name)
            if names:
                library.deck.clear()
                play(Path(names[0]).resolve())
        except (OSError, ValueError) as error:
            status.set(str(error))

    for title, action in [("Add", add), ("Play", selected), ("Next", advance), ("Stop", stop)]:
        ttk.Button(controls, text=title, width=6, command=action).pack(side="left", padx=(0, 5))
    ttk.Checkbutton(controls, text="Shuffle", variable=shuffle, command=library.deck.clear).pack(side="left")
    ttk.Label(controls, text="Minutes").pack(side="left", padx=(12, 4))
    menu = ttk.Combobox(controls, textvariable=interval, width=4, state="readonly",
                        values=("Off", "1", "5", "10", "15", "30", "60"))
    menu.pack(side="left")
    menu.bind("<<ComboboxSelected>>", schedule)
    items.bind("<Double-Button-1>", selected)
    items.bind("<Return>", selected)
    for path in library.paths:
        items.insert(tk.END, path.name)
    try:
        if library.paths:
            play(library.paths[0])
        root.mainloop()
    finally:
        stop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", action="version", version=VERSION)
    parser.add_argument("--backend", choices=("auto", "kde", "gnome", "wayland", "x11"), default="auto")
    parser.add_argument("--output", default="ALL", help="mpvpaper output, e.g. DP-1")
    parser.add_argument("--fit", choices=("fill", "fit"), default="fill", help="Hanabi uses its own fit setting")
    parser.add_argument("--panel", action="store_true", help="Open the library even with a single file")
    parser.add_argument("files", nargs="*", help="Local video files")
    args = parser.parse_args()
    if sys.platform != "linux":
        parser.error("Run this preview inside a Linux desktop session.")
    if not args.output or args.output.startswith("-"):
        parser.error("Invalid output name.")
    paths = videos(args.files)
    signal.signal(signal.SIGTERM, signal.default_int_handler)
    if args.panel or len(paths) != 1:
        panel(args, Library(paths))
    else:
        foreground(args, paths[0])


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
    except ImportError as error:
        sys.exit(f"{error}. Install Python Tk for the panel or pass one local video.")
    except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired) as error:
        sys.exit(str(error))
