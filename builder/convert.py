"""From a copy of Buckshot Roulette to br3ds.cia: what the BR3DS Builder does, without its window.

It follows the Makefile's own steps (assets, dump-update, dump-table, pack-table, cia) with the same scripts from tools/,
but needs no devkitPro, no bash and no Godot installed: builder/bin holds the console's program already compiled and the
small converters, and the rest is downloaded once, in fixed versions whose checksums are listed here.

Only the standard library is used in this file. The game's folder is only ever read.
"""
import contextlib
import hashlib
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import threading
import time
import urllib.request
import zipfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
TOOLS = os.path.join(ROOT, "tools")
WINDOWS = os.name == "nt"
EXE = ".exe" if WINDOWS else ""
BIN = os.path.join(HERE, "bin", "win64" if WINDOWS else "linux64")
PROGRAM = os.path.join(HERE, "bin", "br3ds.elf")
TESTED = "v2.2.0"          # the game version all of this was made from
ROOM_GB = 7                # what the work needs on the disk while it runs (measured: a little over 4)

GODOT = "https://github.com/godotengine/godot/releases/download/4.1.4-stable/"
GDRE = "https://github.com/GDRETools/gdsdecomp/releases/download/v2.7.4/"
MAKEROM = "https://github.com/3DSGuy/Project_CTR/releases/download/makerom-v0.18.4/"
# name: (address, SHA-256, the program in it)
DOWNLOADS = {
    "godot": (GODOT + "Godot_v4.1.4-stable_win64.exe.zip", "6f38aa8298c87491c5ac4e6c88adae67001f2a0b98623bc0706b8449727f313d",
              "Godot_v4.1.4-stable_win64.exe"),
    "gdre": (GDRE + "GDRE_tools-v2.7.4-windows.zip", "af24c563eee501effb194d83595de64696c32547b2246034dbfb891a24bfa0ad", "gdre_tools.exe"),
    "makerom": (MAKEROM + "makerom-v0.18.4-win_x86_64.zip", "d743507dc66d4c6f8efcce05ff8f5f47163a60e54e0e0c57fa12ec2f54acdf2f", "makerom.exe"),
    "ffmpeg": ("https://github.com/GyanD/codexffmpeg/releases/download/7.1.1/ffmpeg-7.1.1-essentials_build.zip",
               "04861d3339c5ebe38b56c19a15cf2c0cc97f5de4fa8910e4d47e5e6404e4a2d4", "ffmpeg.exe"),
} if WINDOWS else {
    "godot": (GODOT + "Godot_v4.1.4-stable_linux.x86_64.zip", "97b143190039adc8325cb10be0dc18b33ed279fd0a45e3c23c80365ff4a7d6aa",
              "Godot_v4.1.4-stable_linux.x86_64"),
    "gdre": (GDRE + "GDRE_tools-v2.7.4-linux.zip", "3dc4f1244dda62e41e0c952ac00a69e60e07f3b0d5a211164806bf9d41a54758", "gdre_tools.x86_64"),
    "makerom": (MAKEROM + "makerom-v0.18.4-ubuntu_x86_64.zip", "dd596854718c195c6e3229286be485b122921715555af8ae5cf8e9a465d9f970", "makerom"),
    "ffmpeg": ("https://johnvansickle.com/ffmpeg/releases/ffmpeg-7.0.2-amd64-static.tar.xz",
               "abda8d77ce8309141f83ab8edf0596834087c52467f6badf376a6a2a4c87cf67", "ffmpeg"),
}

SCENES = ["res://scenes/%s.tscn" % s for s in ("main", "menu", "death", "heaven", "win")]
ITEMS = ["item_adrenaline", "item_beer can", "item_burner phone", "item_cigarettes", "item_expired medicine",
         "item_handcuffs", "item_handsaw", "item_inverter", "item_magnifying glass"]
MP = "res://multiplayer/instances/"
MP_SCENES = ["res://multiplayer/scenes/mp_main.tscn", MP + "user_instance_main_1.tscn", MP + "machine_item remover.tscn",
             MP + "single_shell_instance.tscn", MP + "main hand instances/main_hand_instance_scene.tscn"] + [
             MP + "item instances/mp_item_%s.tscn" % s for s in ("adrenaline", "beer", "burner phone", "cigarettes", "handsaw",
                                                                 "indicator remote", "inverter", "jammer", "magnifying glass")]

# the steps, with about how long each takes in seconds (for the bar)
STEPS = [("check", 2), ("download", 60), ("python", 20), ("extract", 15), ("recover", 90), ("scenes", 40), ("table", 45),
         ("view", 20), ("pack", 60), ("packtable", 240), ("cia", 15)]


class Problem(Exception):
    """Something the player can understand and do something about: a key of the window's texts, and its details."""
    def __init__(self, key, **more):
        super().__init__(key)
        self.key, self.more = key, more


class Cancelled(Exception):
    pass


# ------------------------------------------------------------------------------------------------------------- the game
class Package:
    """A Godot 4 package (.pck), or the one inside an exported game's .exe: its list of files."""
    def __init__(self, path):
        self.path = path
        with open(path, "rb") as f:
            start = 0
            if f.read(4) != b"GDPC":
                f.seek(-12, os.SEEK_END)
                size, magic = struct.unpack("<Q4s", f.read(12))
                if magic != b"GDPC":
                    raise ValueError("no Godot package in it")
                start = f.seek(-12 - size, os.SEEK_END)
                if f.read(4) != b"GDPC":
                    raise ValueError("no Godot package in it")
            kind, _major, _minor, _patch, flags, base = struct.unpack("<5IQ", f.read(28))
            if kind != 2:
                raise ValueError("a package of another kind (%d)" % kind)
            if flags & 1:
                raise ValueError("an encrypted package")
            if flags & 2:
                base += start
            f.seek(64, os.SEEK_CUR)
            self.files = {}
            for _ in range(struct.unpack("<I", f.read(4))[0]):
                name = f.read(struct.unpack("<I", f.read(4))[0]).rstrip(b"\0").decode("utf-8")
                at, size, _md5, _flags = struct.unpack("<QQ16sI", f.read(36))
                self.files[name] = (base + at, size)

    def read(self, name):
        at, size = self.files[name]
        with open(self.path, "rb") as f:
            f.seek(at)
            return f.read(size)

    @property
    def version(self):
        """The game's own number for itself, such as v2.2.0. Empty if this isn't the game."""
        name = "res://scripts/GlobalVariables.gd"
        if name not in self.files:
            return ""
        m = re.search(r'currentVersion_nr\s*=\s*"([^"]+)"', self.read(name).decode("utf-8", "replace"))
        return m.group(1) if m else ""

    @property
    def multiplayer(self):
        return any(n.startswith("res://multiplayer/scenes/mp_main.tscn") for n in self.files)


def find_game(folder):
    """The game in the folder the player chose (or the file, or one folder further in). Raises Problem."""
    if not folder or not os.path.exists(folder):
        raise Problem("no_folder")
    places = [folder]
    if os.path.isdir(folder):
        places = [os.path.join(folder, n) for n in sorted(os.listdir(folder))]
        for p in list(places):
            if os.path.isdir(p):
                with contextlib.suppress(OSError):
                    places += [os.path.join(p, n) for n in sorted(os.listdir(p))]
    old = None
    for p in places:
        if not p.lower().endswith((".exe", ".pck", ".x86_64")) or not os.path.isfile(p) or os.path.getsize(p) < 1 << 20:
            continue
        try:
            g = Package(p)
        except (ValueError, OSError, struct.error, UnicodeDecodeError):
            continue
        if g.version and g.multiplayer:
            return g
        if g.version:
            old = g.version
    if old:
        raise Problem("old_game", version=old)
    raise Problem("no_game")


def beside():
    """The folder the player started the builder from: this project's, or the one the AppImage is in."""
    image = os.environ.get("APPIMAGE")
    return os.path.dirname(os.path.abspath(image)) if image else ROOT


def likely_games():
    """Where the game may be already: beside the builder, and in Steam's libraries."""
    found = []
    with contextlib.suppress(OSError):
        found += [os.path.join(beside(), n) for n in sorted(os.listdir(beside())) if n.lower().startswith("buckshot")]
    steam = ["C:/Program Files (x86)/Steam", "C:/Program Files/Steam"] if WINDOWS else [
        os.path.expanduser(p) for p in ("~/.steam/steam", "~/.local/share/Steam", "~/.var/app/com.valvesoftware.Steam/.local/share/Steam")]
    if WINDOWS:
        with contextlib.suppress(OSError, ImportError):
            import winreg
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as k:
                steam.insert(0, winreg.QueryValueEx(k, "SteamPath")[0])
    for s in steam:
        with contextlib.suppress(OSError):
            with open(os.path.join(s, "steamapps", "libraryfolders.vdf"), encoding="utf-8", errors="replace") as f:
                libraries = [p.replace("\\\\", "\\") for p in re.findall(r'"path"\s+"([^"]+)"', f.read())]
            found += [os.path.join(p, "steamapps", "common", "Buckshot Roulette") for p in [s] + libraries]
    return [p for p in dict.fromkeys(os.path.normpath(p) for p in found) if os.path.isdir(p)]


def home():
    """Where the downloads and the work go. Short, and plain letters only: some of the tools can't read others."""
    base = os.environ.get("BR3DS_BUILDER_HOME")
    if base:
        return os.path.abspath(base)
    if WINDOWS:
        base = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
        if not base.isascii() or len(base) > 60:   # (and the game's own names are long: Windows stops at 260)
            base = os.environ.get("PROGRAMDATA") or "C:\\ProgramData"
        return os.path.join(base, "BR3DS")
    return os.path.join(os.environ.get("XDG_CACHE_HOME") or os.path.expanduser("~/.cache"), "br3ds-builder")


def leftovers():
    """What the builder has put on this computer, all of it under home(). Only its own names: whatever else may lie in that
    folder (a CIA saved there) isn't the builder's to delete."""
    here = home()
    with contextlib.suppress(OSError):
        return [os.path.join(here, n) for n in sorted(os.listdir(here)) if n in ("tools", "work", "log.txt") or re.fullmatch(r"python-3\.\d+", n)]
    return []


def used():
    """The bytes they take."""
    total, todo = 0, []
    for p in leftovers():
        if os.path.isdir(p):
            todo.append(p)
        else:
            total += os.path.getsize(p)
    while todo:
        with contextlib.suppress(OSError), os.scandir(todo.pop()) as entries:
            for e in entries:   # (Windows gives the sizes along with the names: thousands of files in a moment)
                if e.is_dir(follow_symlinks=False):
                    todo.append(e.path)
                else:
                    total += e.stat(follow_symlinks=False).st_size
    return total


def clean():
    """Deletes them. How many bytes are left (0, unless something still holds a file)."""
    for p in leftovers():
        if os.path.isdir(p):
            clear(p)
        else:
            with contextlib.suppress(OSError):
                os.remove(p)
    with contextlib.suppress(OSError):
        os.rmdir(home())   # only if nothing else is in it
    return used()


def clear(folder):
    def again(function, path, _error):   # a file marked read-only, or one just let go
        with contextlib.suppress(OSError):
            os.chmod(path, 0o700)
            function(path)
    for wait in (0, .5, 2):              # Windows lets go of a stopped program's files a moment later
        if not os.path.isdir(folder):
            return
        time.sleep(wait)
        shutil.rmtree(folder, **{"onexc" if sys.version_info >= (3, 12) else "onerror": again})


# --------------------------------------------------------------------------------------------------------- the conversion
class Converter:
    """say(line) gets the log, step(name) the step that begins, both from the thread run() is called in."""
    def __init__(self, folder, out, say=print, step=lambda name: None, keep=False):
        self.folder, self.out, self.keep = folder, os.path.abspath(out), keep
        self.say, self.step = say, step
        self.home = home()
        self.work = os.path.join(self.home, "work")
        self.programs = {}
        self.stop = threading.Event()
        self.child = None
        self.log = None

    def cancel(self):
        self.stop.set()
        p = self.child
        if p and p.poll() is None:
            if WINDOWS:   # with whatever it has started itself
                with contextlib.suppress(OSError, subprocess.TimeoutExpired):
                    subprocess.run(["taskkill", "/F", "/T", "/PID", str(p.pid)], capture_output=True, timeout=10, creationflags=0x08000000)
                p.kill()   # (does nothing if it is gone)
            else:
                import signal
                with contextlib.suppress(OSError):
                    os.killpg(p.pid, signal.SIGKILL)

    def note(self, line):
        if self.log:
            self.log.write(line + "\n")
            self.log.flush()
        self.say(line)

    def path(self, *parts):
        return os.path.join(self.work, *parts)

    def run(self):
        begun = time.time()
        try:
            for name, _ in STEPS:
                if self.stop.is_set():
                    raise Cancelled
                self.step(name)
                getattr(self, "do_" + name)()
            self.note("done in %d s: %s" % (time.time() - begun, self.out))
        except Exception:
            if self.stop.is_set():
                raise Cancelled from None
            raise
        finally:
            if self.log:
                self.log.close()
                self.log = None
            if not self.keep:   # finished, failed or cancelled: it is gigabytes
                clear(self.work)

    def command(self, args, name, cwd=None, env=None, quiet=False, most=1800):
        """Runs a program without a window of its own, its words into the log. Its exit code."""
        if self.stop.is_set():
            raise Cancelled
        self.log.write("> %s\n" % " ".join(str(a) for a in args))
        more = {"creationflags": 0x08000000} if WINDOWS else {"start_new_session": True}   # CREATE_NO_WINDOW
        try:
            p = self.child = subprocess.Popen(args, cwd=cwd or self.work, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                              stderr=subprocess.STDOUT, **more)
        except OSError as e:
            raise Problem("cant_run", name=name, why=str(e)) from e
        late = threading.Timer(most, p.kill)
        late.start()
        try:
            for raw in p.stdout:
                line = raw.decode("utf-8", "replace").rstrip().rsplit("\r", 1)[-1].rstrip()
                if line:
                    self.log.write(line + "\n") if quiet else self.note(line)
            p.wait()
        finally:
            late.cancel()
            self.child = None
        if self.stop.is_set():
            raise Cancelled
        self.log.write("(%s ended with %d)\n" % (name, p.returncode))
        return p.returncode

    def must(self, args, name, **more):
        code = self.command(args, name, **more)
        if code:
            raise Problem("failed", name=name, code=code)

    @staticmethod
    def need(name, *files):
        for f in files:
            if not os.path.isfile(f) or not os.path.getsize(f):
                raise Problem("missing", name=name, file=os.path.basename(f))

    # ---------------------------------------------------------------------------------------------------- the steps
    def do_check(self):
        if sys.maxsize < 1 << 32 or not WINDOWS and os.uname().machine != "x86_64":
            raise Problem("not_64")
        self.game = find_game(self.folder)
        self.need("BR3DS", PROGRAM, *(os.path.join(BIN, n + EXE) for n in ("tex3ds", "mkbcfnt", "bannertool")))
        os.makedirs(self.home, exist_ok=True)
        clear(self.work)
        os.makedirs(self.work, exist_ok=True)
        os.makedirs(os.path.dirname(self.out), exist_ok=True)
        self.log = open(os.path.join(self.home, "log.txt"), "w", encoding="utf-8")
        self.note("Buckshot Roulette %s: %s" % (self.game.version, self.game.path))
        free = shutil.disk_usage(self.work).free / 1e9
        if free < ROOM_GB:
            raise Problem("no_room", need=ROOM_GB, free=round(free, 1), where=self.home)

    def do_download(self):
        for name, (address, digest, program) in DOWNLOADS.items():
            if name == "ffmpeg" and not WINDOWS and shutil.which("ffmpeg") and shutil.which("ffprobe"):
                self.programs[name] = shutil.which("ffmpeg")
                continue
            folder = os.path.join(self.home, "tools", name + "-" + digest[:8])
            if not os.path.isfile(os.path.join(folder, "ready")):
                clear(folder)
                os.makedirs(folder)
                packed = self.fetch(address, digest, folder)
                if packed.endswith(".zip"):
                    with zipfile.ZipFile(packed) as z:
                        z.extractall(folder)
                else:
                    with tarfile.open(packed) as t:
                        t.extractall(folder, **({"filter": "data"} if hasattr(tarfile, "data_filter") else {}))
                os.remove(packed)
                with open(os.path.join(folder, "ready"), "w"):
                    pass
            hits = [os.path.join(d, program) for d, _, files in os.walk(folder) if program in files]
            if not hits:
                raise Problem("missing", name=name, file=program)
            if not WINDOWS:
                os.chmod(hits[0], 0o755)
            self.programs[name] = hits[0]
        if not WINDOWS:
            for n in os.listdir(BIN):   # a zip of the project loses these marks
                with contextlib.suppress(OSError):
                    os.chmod(os.path.join(BIN, n), 0o755)

    def fetch(self, address, digest, folder):
        name = address.rsplit("/", 1)[1]
        self.note("downloading " + name)
        path = os.path.join(folder, name)
        h = hashlib.sha256()
        try:
            with urllib.request.urlopen(urllib.request.Request(address, headers={"User-Agent": "BR3DS-Builder"}), timeout=60) as r, \
                    open(path, "wb") as f:
                while block := r.read(1 << 18):
                    if self.stop.is_set():
                        raise Cancelled
                    f.write(block)
                    h.update(block)
        except OSError as e:
            older = address.replace("/ffmpeg/releases/", "/ffmpeg/old-releases/")   # where that site moves it once there is a newer one
            if older != address and getattr(e, "code", 0) == 404:
                return self.fetch(older, digest, folder)
            raise Problem("no_download", name=name, why=str(e)) from e
        if h.hexdigest() != digest:
            os.remove(path)
            raise Problem("bad_download", name=name)
        return path

    def do_python(self):
        """NumPy and Pillow for the packers, in a folder of ours: the player's Python stays as it is."""
        self.python = sys.executable
        if os.path.basename(self.python).lower() == "pythonw.exe":
            self.python = os.path.join(os.path.dirname(self.python), "python.exe")
        # (the AppImage brings them along: linux/make-appimage.sh)
        deps = os.environ.get("BR3DS_BUILDER_DEPS") or os.path.join(self.home, "python-%d.%d" % sys.version_info[:2])
        if not os.path.isfile(os.path.join(deps, "ready")):
            clear(deps)
            pip = [self.python, "-m", "pip"]
            if self.command(pip + ["--version"], "pip", quiet=True):
                self.command([self.python, "-m", "ensurepip", "--user"], "pip", quiet=True)
            if self.command(pip + ["install", "--disable-pip-version-check", "--no-input", "--no-cache-dir", "--only-binary", ":all:", "--target", deps,
                                   "numpy>=1.26", "pillow>=11"], "pip"):
                raise Problem("no_modules", version="%d.%d" % sys.version_info[:2])
            with open(os.path.join(deps, "ready"), "w"):
                pass
        self.env = dict(os.environ, PYTHONPATH=os.pathsep.join((deps, os.path.join(HERE, "lib"))), PYTHONNOUSERSITE="1", PYTHONUTF8="1",
                        PYTHONDONTWRITEBYTECODE="1", PYTHONUNBUFFERED="1", FFMPEG=self.programs["ffmpeg"],
                        PATH=os.pathsep.join((BIN, os.path.dirname(self.programs["ffmpeg"]), os.environ.get("PATH", ""))))
        self.must([self.python, "-c", "import numpy, PIL, meshoptimizer; print('numpy', numpy.__version__, 'pillow', PIL.__version__)"],
                  "Python", env=self.env)

    def do_extract(self):
        """The package as it is: Godot can open its scenes like this."""
        raw = self.path("raw")
        with open(self.game.path, "rb") as f:
            for name, (at, size) in self.game.files.items():
                if self.stop.is_set():
                    raise Cancelled
                parts = name.removeprefix("res://").split("/")
                if ".." in parts or any(":" in p or "\\" in p for p in parts):
                    raise Problem("no_game")
                path = os.path.join(raw, *parts)
                os.makedirs(os.path.dirname(path), exist_ok=True)
                f.seek(at)
                with open(path, "wb") as g:
                    g.write(f.read(size))
        self.note("%d files" % len(self.game.files))

    def do_recover(self):
        """The same as a project: scenes as text, pictures and sounds as files."""
        project = self.path("project")
        self.command([self.programs["gdre"], "--headless", "--recover=" + self.game.path, "--output=" + project], "GDRE Tools", quiet=True)
        self.need("GDRE Tools", *(os.path.join(project, *p.split("/")) for p in (
            "project.godot", "scenes/main.tscn", "scenes/menu.tscn", "multiplayer/scenes/mp_main.tscn", "fonts/fake receipt.otf")))
        settings = os.path.join(project, "project.godot")
        with open(settings, encoding="utf-8") as f:
            lines = f.read().split("\n")
        # neither needs Steam's extension, which isn't here
        with open(settings, "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(l for l in lines if not re.match(r"\w*Steam\w*=.*res://", l)))
        with open(os.path.join(project, ".godot", "extension_list.cfg"), "w"):
            pass
        words, inside = [], False
        for l in lines:
            if l.startswith("["):
                inside = l.startswith("[internationalization]")
            if inside:
                words.append(l)
        raw = self.path("raw")
        for gone in ("project.binary", os.path.join(".godot", "extension_list.cfg")):
            with contextlib.suppress(OSError):
                os.remove(os.path.join(raw, gone))
        with open(os.path.join(raw, "project.godot"), "w", encoding="utf-8", newline="\n") as f:
            f.write('config_version=5\n\n[application]\nconfig/name="update"\nconfig/features=PackedStringArray("4.1")\n\n[display]\n'
                    "window/size/viewport_width=960\nwindow/size/viewport_height=540\n\n" + "\n".join(words) + "\n")
        for folder in (project, raw):
            for n in ("dump", "strings", "lobby_noise", "table_outro"):
                shutil.copy(os.path.join(TOOLS, "godot", n + ".gd"), folder)

    def godot(self, project, script, *args, options=("--headless",), most=1800):
        """(What it complains about is mostly the game's scripts missing Steam: whether the files came is what counts.)"""
        return self.command([self.programs["godot"], *options, "--path", self.path(project), "--script", "res://%s.gd" % script, "--", *args],
                            "Godot", quiet=True, most=most)

    def do_scenes(self):
        out = self.path("dump", "scenes")
        os.makedirs(self.path("dump", "data"))
        os.makedirs(out)
        self.godot("project", "dump", out, *SCENES, *("res://instances/%s.tscn" % s for s in ["shell", "shell ejection_player"] + ITEMS))
        self.godot("project", "strings", self.path("dump", "data", "text_EN.txt"), "EN")
        self.need("Godot", self.path("dump", "data", "text_EN.txt"),
                  *(os.path.join(out, s + ".json") for s in ["main", "menu", "heaven", "shell", "shell ejection_player"] + ITEMS))

    def do_table(self):
        up, mp = self.path("dump220", "scenes"), self.path("dumpmp", "scenes")
        os.makedirs(up)
        os.makedirs(os.path.join(mp, "embedded"))
        self.godot("raw", "dump", up, *("res://scenes/%s.tscn" % s for s in ("heaven", "menu", "main")))
        self.godot("raw", "dump", mp, *MP_SCENES)
        self.godot("raw", "strings", self.path("dumpmp", "text_EN.txt"), "EN", "table", self.path("project").replace("\\", "/"))
        self.godot("raw", "lobby_noise", self.path("dumpmp", "lobby_noise.bin"))
        names = [s.rsplit("/", 1)[1].removesuffix(".tscn") for s in MP_SCENES]
        self.need("Godot", *(os.path.join(up, s + ".json") for s in ("heaven", "menu", "main")), *(os.path.join(mp, s + ".json") for s in names),
                  self.path("dumpmp", "text_EN.txt"), self.path("dumpmp", "lobby_noise.bin"))

    def do_view(self):
        """The picture behind the match's results. Only this needs a graphics card: a window shows it for a moment."""
        picture = self.path("dumpmp", "scenes", "embedded", "outro_view.png")
        for method in ("forward_plus", "gl_compatibility"):
            self.godot("raw", "table_outro", picture, options=("--rendering-method", method, "--audio-driver", "Dummy", "--resolution", "1536x1024"),
                       most=240)
            if os.path.isfile(picture) and os.path.getsize(picture) > 100000:
                return
        self.note("! the picture behind the results couldn't be drawn on this computer: a plain sky takes its place")
        plain_sky(picture, 1536, 1024)

    def pack(self, script, *args):
        self.must([self.python, os.path.join(TOOLS, script), *args], script, env=self.env)

    def do_pack(self):
        self.pack("pack.py", self.path("dump", "scenes"), self.path("project"), self.path("romfs"), "main", "menu", "heaven", "shell",
                  "shell ejection_player", *ITEMS)
        self.pack("make_banner.py", self.path("dump", "scenes"), self.path("project"), self.path("meta"))

    def do_packtable(self):
        self.pack("pack_table.py", self.path("dumpmp", "scenes"), self.path("project"), self.path("romfs"))

    def do_cia(self):
        meta, tool = self.path("meta"), os.path.join(BIN, "bannertool" + EXE)
        icon, banner, made = os.path.join(meta, "icon.icn"), os.path.join(meta, "banner.bnr"), self.path("br3ds.cia")
        self.must([tool, "makesmdh", "-s", "Buckshot Roulette", "-l", "Buckshot Roulette", "-p", "br3ds", "-i", os.path.join(meta, "icon.png"),
                   "-o", icon], "bannertool")
        with open(icon, "r+b") as f:   # its settings as devkitPro's smdhtool writes them: no age limit, any region, counted in the activity log
            f.seek(0x2008)
            f.write(bytes.fromhex("a0a000a0a000a0a0a0a0a00000000000ffffffff" + "00" * 12 + "41010000"))
        self.must([tool, "makebanner", "-i", os.path.join(meta, "banner.png"), "-a", os.path.join(meta, "banner.wav"), "-o", banner], "bannertool")
        # (the same names and numbers as the Makefile's: a CIA made there and one made here replace each other)
        self.must([self.programs["makerom"], "-f", "cia", "-o", made, "-elf", PROGRAM, "-rsf", os.path.join(ROOT, "meta", "br3ds.rsf"),
                   "-icon", icon, "-banner", banner, "-exefslogo", "-target", "t", "-DAPP_TITLE=BR3DS", "-DAPP_PRODUCT_CODE=CTR-H-BRDS",
                   "-DAPP_UNIQUE_ID=0xB7D53"], "makerom")
        self.need("makerom", made)
        try:
            shutil.copyfile(made, self.out + ".part")
            os.replace(self.out + ".part", self.out)
        except OSError as e:
            raise Problem("cant_save", file=self.out, why=str(e)) from e


def plain_sky(path, w, h):
    rows = bytearray()
    for y in range(h):
        k = y / (h - 1)
        rows += b"\0" + bytes(round(a + (b - a) * k) for a, b in ((74, 118), (106, 128), (136, 126))) * w

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(bytes(rows), 6))
                + chunk(b"IEND", b""))


class Progress:
    """0 to 1 over the steps: by each one's usual time, slowing down where it takes longer."""
    def __init__(self):
        self.whole = sum(s for _, s in STEPS)
        self.before, self.usual, self.at = 0, 1, time.time()

    def step(self, name):
        names = [n for n, _ in STEPS]
        i = names.index(name)
        self.before, self.usual, self.at = sum(s for _, s in STEPS[:i]), STEPS[i][1], time.time()

    def value(self):
        return (self.before + self.usual * (1 - math.exp(-1.5 * (time.time() - self.at) / self.usual))) / self.whole
