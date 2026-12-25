#!/usr/bin/env python3
"""BR3DS Builder: choose the folder of your copy of Buckshot Roulette, get br3ds.cia for your 3DS.

    python builder/br3ds_builder.py                                     the window
    python builder/br3ds_builder.py --game <folder> --out br3ds.cia     without one

Python 3.9 or later; everything else is fetched by itself (see convert.py).
"""
import argparse
import locale
import os
import queue
import subprocess
import sys
import threading

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import convert  # noqa: E402

TEXT = {
    "en": {
        "title": "BR3DS Builder", "lead": "Turns your copy of Buckshot Roulette into a CIA for your 3DS.",
        "game": "Folder of the game", "out": "Save the CIA as", "browse": "Browse…", "build": "Create the CIA", "cancel": "Cancel",
        "open": "Show the CIA", "log": "Details", "other": "Français",
        "clean": "Clean up ({size})", "clean_none": "Nothing to clean up", "measuring": "Measuring…", "cleaning": "Cleaning up…",
        "clean_ask": "Delete the builder's files ({size})?\n\n{where}\n\nYour game and your CIA stay. The tools (about 200 MB) are downloaded again if you make another CIA.",
        "cleaned": "Cleaned up: {size} freed.", "clean_left": "{size} couldn't be deleted: a program still uses it. Try again in a moment.",
        "own": "The CIA holds your game's files: keep it for yourself, don't share it.",
        "ready": "Buckshot Roulette {version} found.",
        "untested": "Buckshot Roulette {version} found. Only {tested} was tested: it may not work.",
        "first": "The first time takes 10 to 20 minutes and downloads about 200 MB.",
        "check": "Checking the game…", "download": "Downloading the tools (first time only)…", "python": "Preparing Python (first time only)…",
        "extract": "Unpacking the game…", "recover": "Reading the game's project…", "scenes": "Reading the scenes…",
        "table": "Reading the multiplayer table…", "view": "Drawing the results screen (a window may open for a moment)…",
        "pack": "Converting models, textures and sounds…", "packtable": "Converting the multiplayer table (the longest step)…",
        "cia": "Putting the CIA together…",
        "done": "Done! Copy the CIA to the SD card and install it with FBI.", "stopped": "Cancelled.", "stopping": "Cancelling…",
        "error": "It didn't work", "see_log": "The whole log is in {path}",
        "leave": "The CIA isn't finished. Stop and close?",
        "no_folder": "Choose the folder Buckshot Roulette is in.",
        "no_game": "Buckshot Roulette isn't in this folder. Choose the one with “Buckshot Roulette.exe” in it.",
        "old_game": "This is Buckshot Roulette {version}, without multiplayer. Update the game (v2.2.0) and try again.",
        "no_room": "Not enough room: {need} GB are needed in {where}, {free} GB are free.",
        "not_64": "A 64-bit Windows or Linux and a 64-bit Python are needed.",
        "no_download": "{name} couldn't be downloaded. Check your internet connection.\n({why})",
        "bad_download": "{name} arrived damaged, or isn't the file expected. Try again.",
        "no_modules": "NumPy and Pillow couldn't be installed for Python {version}. Check your internet connection, or install a current Python from python.org (Debian, Ubuntu: sudo apt install python3-pip).",
        "cant_run": "{name} couldn't be started. An antivirus may be blocking it.\n({why})",
        "failed": "{name} stopped with an error ({code}).", "missing": "{name} didn't deliver {file}.",
        "cant_save": "The CIA couldn't be saved as {file}.\n({why})", "unknown": "Something unexpected happened: {why}",
    },
    "fr": {
        "title": "BR3DS Builder", "lead": "Transforme ta copie de Buckshot Roulette en CIA pour ta 3DS.",
        "game": "Dossier du jeu", "out": "Enregistrer le CIA sous", "browse": "Parcourir…", "build": "Créer le CIA", "cancel": "Annuler",
        "open": "Afficher le CIA", "log": "Détails", "other": "English",
        "clean": "Faire le ménage ({size})", "clean_none": "Rien à nettoyer", "measuring": "Calcul…", "cleaning": "Ménage en cours…",
        "clean_ask": "Effacer les fichiers de l'outil ({size}) ?\n\n{where}\n\nTon jeu et ton CIA restent. Les outils (environ 200 Mo) seront retéléchargés si tu refais un CIA.",
        "cleaned": "Ménage fait : {size} libérés.", "clean_left": "{size} n'ont pas pu être effacés : un programme s'en sert encore. Réessaie dans un instant.",
        "own": "Le CIA contient les fichiers de ton jeu : garde-le pour toi, ne le partage pas.",
        "ready": "Buckshot Roulette {version} trouvé.",
        "untested": "Buckshot Roulette {version} trouvé. Seule la {tested} a été testée : ça peut ne pas marcher.",
        "first": "La première fois prend 10 à 20 minutes et télécharge environ 200 Mo.",
        "check": "Vérification du jeu…", "download": "Téléchargement des outils (première fois seulement)…",
        "python": "Préparation de Python (première fois seulement)…",
        "extract": "Extraction du jeu…", "recover": "Lecture du projet du jeu…", "scenes": "Lecture des scènes…",
        "table": "Lecture de la table multijoueur…", "view": "Dessin de l'écran des résultats (une fenêtre peut s'ouvrir un instant)…",
        "pack": "Conversion des modèles, textures et sons…", "packtable": "Conversion de la table multijoueur (le plus long)…",
        "cia": "Assemblage du CIA…",
        "done": "Terminé ! Copie le CIA sur la carte SD et installe-le avec FBI.", "stopped": "Annulé.", "stopping": "Annulation…",
        "error": "Ça n'a pas marché", "see_log": "Le journal complet est dans {path}",
        "leave": "Le CIA n'est pas terminé. Arrêter et fermer ?",
        "no_folder": "Choisis le dossier où se trouve Buckshot Roulette.",
        "no_game": "Buckshot Roulette n'est pas dans ce dossier. Choisis celui qui contient « Buckshot Roulette.exe ».",
        "old_game": "C'est Buckshot Roulette {version}, sans multijoueur. Mets le jeu à jour (v2.2.0) et réessaie.",
        "no_room": "Pas assez de place : il faut {need} Go dans {where}, il reste {free} Go.",
        "not_64": "Il faut un Windows ou un Linux 64 bits, et un Python 64 bits.",
        "no_download": "Impossible de télécharger {name}. Vérifie ta connexion Internet.\n({why})",
        "bad_download": "{name} est arrivé abîmé, ou n'est pas le fichier attendu. Réessaie.",
        "no_modules": "Impossible d'installer NumPy et Pillow pour Python {version}. Vérifie ta connexion, ou installe un Python récent depuis python.org (Debian, Ubuntu : sudo apt install python3-pip).",
        "cant_run": "Impossible de lancer {name}. Un antivirus le bloque peut-être.\n({why})",
        "failed": "{name} s'est arrêté sur une erreur ({code}).", "missing": "{name} n'a pas produit {file}.",
        "cant_save": "Impossible d'enregistrer le CIA sous {file}.\n({why})", "unknown": "Erreur inattendue : {why}",
    },
}


def language():
    name = ""
    if os.name == "nt":
        import ctypes
        name = locale.windows_locale.get(ctypes.windll.kernel32.GetUserDefaultUILanguage(), "")
    name = name or os.environ.get("LC_ALL") or os.environ.get("LANG") or ""
    return "fr" if name.lower().startswith("fr") else "en"


def size_of(n, lang):
    unit = ("GB", "MB") if lang == "en" else ("Go", "Mo")
    return "%.1f %s" % (n / 1e9, unit[0]) if n >= 1e9 else "%d %s" % (round(n / 1e6), unit[1])


def explain(e, lang):
    if isinstance(e, convert.Problem):
        return TEXT[lang][e.key].format(**e.more)
    return TEXT[lang]["unknown"].format(why="%s: %s" % (type(e).__name__, e))


def window(folder, out):
    import tkinter as tk
    from tkinter import filedialog, messagebox, ttk

    BG, PANEL, INK, DIM, GREEN, RED = "#141414", "#1f1f1f", "#ececec", "#9a9a9a", "#58c070", "#e0605a"
    SANS, MONO = ("Segoe UI", "Consolas") if os.name == "nt" else ("sans-serif", "monospace")

    class App(tk.Tk):
        def __init__(self):
            super().__init__()
            self.lang = language()
            self.job = self.thread = None
            self.state_now, self.closing = ("", {}), False   # the line under the bar: a key of TEXT and its details
            self.events = queue.Queue()
            self.progress = None
            self.configure(bg=BG, padx=22, pady=18)
            self.minsize(640, 0)
            style = ttk.Style(self)
            style.theme_use("clam")
            style.configure(".", background=BG, foreground=INK, fieldbackground=PANEL, bordercolor="#333333", lightcolor=PANEL, darkcolor=PANEL,
                            troughcolor=PANEL, font=(SANS, 10))
            style.configure("Title.TLabel", font=(SANS, 18, "bold"))
            style.configure("Dim.TLabel", foreground=DIM)
            style.configure("TButton", background="#2c2c2c", padding=(12, 6), borderwidth=0)
            style.map("TButton", background=[("disabled", "#1c1c1c"), ("active", "#3a3a3a")], foreground=[("disabled", "#666666")])
            style.configure("Go.TButton", background="#8c2f2b", font=(SANS, 11, "bold"), padding=(18, 9))
            style.map("Go.TButton", background=[("disabled", "#3a2221"), ("active", "#a83c37")], foreground=[("disabled", "#8a7472")])
            style.configure("Horizontal.TProgressbar", background=GREEN, borderwidth=0)
            self.columnconfigure(0, weight=1)
            self.label = {}

            def text(key, row, kind="TLabel", **grid):
                w = self.label[key] = ttk.Label(self, style=kind, wraplength=600, justify="left")
                w.grid(row=row, column=0, sticky="w", **grid)
                return w
            text("title", 0, "Title.TLabel")
            ttk.Button(self, command=self.other_language).grid(row=0, column=1, sticky="e")
            self.label["other"] = self.grid_slaves(row=0, column=1)[0]
            text("lead", 1, "Dim.TLabel", columnspan=2, pady=(0, 14))
            self.game, self.out = tk.StringVar(value=folder), tk.StringVar(value=out)
            self.fields = []
            for key, row, var, ask in (("game", 2, self.game, self.ask_game), ("out", 5, self.out, self.ask_out)):
                text(key, row)
                entry = ttk.Entry(self, textvariable=var)
                entry.grid(row=row + 1, column=0, sticky="ew", ipady=4, pady=(3, 0))
                button = ttk.Button(self, command=ask)
                button.grid(row=row + 1, column=1, padx=(8, 0), pady=(3, 0), sticky="ew")
                self.label["browse%d" % row] = button
                self.fields += [entry, button]
            self.found = ttk.Label(self, wraplength=600, justify="left")
            self.found.grid(row=4, column=0, columnspan=2, sticky="w", pady=(4, 12))
            row = ttk.Frame(self)
            row.grid(row=7, column=0, columnspan=2, sticky="w", pady=(18, 10))
            self.go = ttk.Button(row, style="Go.TButton", command=self.press)
            self.go.pack(side="left")
            self.show = ttk.Button(row, command=self.show_cia)
            self.label["open"] = self.show
            self.tidy = ttk.Button(self, command=self.clean)
            self.tidy.grid(row=7, column=0, columnspan=2, sticky="e", pady=(18, 10))
            self.taken, self.tidying = None, False   # bytes the builder's own files take; None: not known yet
            self.bar = ttk.Progressbar(self, maximum=1000)
            self.bar.grid(row=8, column=0, columnspan=2, sticky="ew")
            self.now = ttk.Label(self, wraplength=600, justify="left")
            self.now.grid(row=9, column=0, columnspan=2, sticky="w", pady=(6, 10))
            text("own", 10, "Dim.TLabel", columnspan=2, pady=(0, 10))
            text("log", 11, "Dim.TLabel")
            self.lines = tk.Text(self, height=9, bg=PANEL, fg=DIM, relief="flat", highlightthickness=0, font=(MONO, 9), wrap="none", state="disabled", padx=8, pady=6)
            self.lines.grid(row=12, column=0, columnspan=2, sticky="nsew", pady=(3, 0))
            self.rowconfigure(12, weight=1)
            self.game.trace_add("write", lambda *_: self.look_soon())
            self.looking = None
            self.protocol("WM_DELETE_WINDOW", self.close)
            self.say("first")
            self.words()
            self.look()
            self.measure()
            self.after(80, self.tick)

        # ------------------------------------------------------------------------------------------ words
        def t(self, key, **more):
            return TEXT[self.lang][key].format(**more)

        def words(self):
            self.title(self.t("title"))
            for key, w in self.label.items():
                w.configure(text=self.t("browse" if key.startswith("browse") else key))
            self.go.configure(text=self.t("cancel" if self.job else "build"))
            key, more = self.state_now
            self.now.configure(text=self.t(key, **more) if key else "")
            self.tidy_words()

        def say(self, key, **more):
            self.state_now = (key, more)
            self.now.configure(text=self.t(key, **more), foreground=GREEN if key == "done" else INK)

        def other_language(self):
            self.lang = "en" if self.lang == "fr" else "fr"
            self.words()
            self.look()

        # ------------------------------------------------------------------------------------------ the game's folder
        def ask_game(self):
            d = filedialog.askdirectory(parent=self, title=self.t("game"), initialdir=self.game.get() or None)
            if d:
                self.game.set(os.path.normpath(d))

        def ask_out(self):
            f = filedialog.asksaveasfilename(parent=self, title=self.t("out"), defaultextension=".cia", filetypes=[("CIA", "*.cia")],
                                             initialdir=os.path.dirname(self.out.get()) or None, initialfile=os.path.basename(self.out.get()))
            if f:
                self.out.set(os.path.normpath(f))

        def look_soon(self):
            if self.looking:
                self.after_cancel(self.looking)
            self.looking = self.after(250, self.look)

        def look(self):
            self.looking = None
            try:
                version = convert.find_game(self.game.get().strip()).version
                good, words = True, self.t("ready" if version == convert.TESTED else "untested", version=version, tested=convert.TESTED)
            except convert.Problem as e:
                good, words = False, explain(e, self.lang)
            except OSError as e:
                good, words = False, str(e)
            self.found.configure(text=words, foreground=GREEN if good else DIM if not self.game.get().strip() else RED)
            if not self.job and not self.tidying:
                self.go.state(["!disabled" if good else "disabled"])

        # ------------------------------------------------------------------------------------------ cleaning up
        def tidy_words(self):
            some = (self.taken or 0) >= 1e6
            self.tidy.configure(text=self.t("clean", size=size_of(self.taken, self.lang)) if some else
                                self.t("measuring" if self.taken is None else "clean_none"))
            self.tidy.state(["!disabled" if some and not self.job and not self.tidying else "disabled"])

        def measure(self):
            self.taken = None
            self.tidy_words()
            threading.Thread(target=lambda: self.events.put(("used", convert.used())), daemon=True).start()

        def clean(self):
            if self.job or not messagebox.askyesno(self.t("title"), self.t("clean_ask", size=size_of(self.taken, self.lang), where=convert.home()),
                                                   parent=self):
                return
            self.tidying = True
            self.tidy_words()
            self.go.state(["disabled"])
            self.say("cleaning")
            threading.Thread(target=lambda: self.events.put(("clean", convert.clean())), daemon=True).start()

        # ------------------------------------------------------------------------------------------ the work
        def press(self):
            if self.job:
                self.say("stopping")
                self.go.state(["disabled"])
                threading.Thread(target=self.job.cancel, daemon=True).start()
                return
            out = self.out.get().strip() or default_out()
            self.out.set(out if out.lower().endswith(".cia") else out + ".cia")
            self.lines.configure(state="normal")
            self.lines.delete("1.0", "end")
            self.lines.configure(state="disabled")
            self.show.pack_forget()
            self.progress = convert.Progress()
            put = self.events.put
            job = self.job = convert.Converter(self.game.get().strip(), self.out.get(), lambda l: put(("line", l)), lambda s: put(("step", s)))
            self.go.configure(text=self.t("cancel"))
            self.tidy_words()
            for f in self.fields:
                f.state(["disabled"])

            def work():
                try:
                    job.run()
                    put(("end", None))
                except BaseException as e:   # shown in the window
                    put(("end", e))
            self.thread = threading.Thread(target=work, daemon=True)
            self.thread.start()

        def tick(self):
            new = []
            while True:
                try:
                    kind, what = self.events.get_nowait()
                except queue.Empty:
                    break
                if kind == "line":
                    new.append(what)
                elif kind == "step":
                    self.progress.step(what)
                    if not self.job.stop.is_set():
                        self.say(what)
                elif kind == "used":
                    self.taken = what
                    self.tidy_words()
                elif kind == "clean":
                    freed, self.taken, self.tidying = self.taken - what, what, False
                    left = what >= 1e6
                    self.bar["value"] = 0
                    self.say("clean_left" if left else "cleaned", size=size_of(what if left else freed, self.lang))
                    self.look()
                    self.tidy_words()
                else:
                    self.ended(what)
            if new:
                self.lines.configure(state="normal")
                self.lines.insert("end", "\n".join(new) + "\n")
                self.lines.see("end")
                self.lines.configure(state="disabled")
            if self.job:
                self.bar["value"] = 1000 * self.progress.value()
            self.after(80, self.tick)

        def ended(self, e):
            log = os.path.join(self.job.home, "log.txt")
            self.job = None
            if self.closing:
                self.destroy()
                return
            for f in self.fields:
                f.state(["!disabled"])
            self.go.configure(text=self.t("build"))
            self.look()
            self.measure()
            self.bar["value"] = 0 if e else 1000
            if e is None:
                self.say("done")
                self.show.pack(side="left", padx=(10, 0))
            elif isinstance(e, convert.Cancelled):
                self.say("stopped")
            else:
                self.say("error")
                messagebox.showerror(self.t("error"), explain(e, self.lang) + "\n\n" + self.t("see_log", path=log), parent=self)

        def show_cia(self):
            path = self.out.get()
            if os.name == "nt":
                subprocess.Popen('explorer /select,"%s"' % path)
            else:
                subprocess.Popen(["xdg-open", os.path.dirname(path)])

        def close(self):
            if not self.job:
                self.destroy()
            elif not self.closing and messagebox.askyesno(self.t("title"), self.t("leave"), parent=self):
                self.closing = True
                self.say("stopping")
                threading.Thread(target=self.job.cancel, daemon=True).start()

    if os.name == "nt":   # sharp letters on large screens
        import contextlib
        import ctypes
        with contextlib.suppress(Exception):
            ctypes.windll.shcore.SetProcessDpiAwareness(1)
    App().mainloop()


def default_out():
    here = convert.beside()
    return os.path.join(here if os.access(here, os.W_OK) else os.path.expanduser("~"), "br3ds.cia")


def main():
    a = argparse.ArgumentParser(description="Turns your copy of Buckshot Roulette into br3ds.cia. Without --game: a window.")
    a.add_argument("--game", help="the folder Buckshot Roulette is in")
    a.add_argument("--out", default=default_out(), help="the CIA to write (default: %(default)s)")
    a.add_argument("--keep", action="store_true", help="keep the work folder")
    a.add_argument("--clean", action="store_true", help="delete the builder's own files (tools, work folder) and stop")
    a = a.parse_args()
    if a.clean:
        before = convert.used()
        left = convert.clean()
        print(TEXT[language()]["clean_left" if left else "cleaned"].format(size=size_of(left or before, language())))
        return
    if not a.game:
        try:
            import tkinter  # noqa: F401
        except ImportError:
            sys.exit("This Python has no tkinter (Debian, Ubuntu: sudo apt install python3-tk). Or use --game <folder>.")
        window(next(iter(convert.likely_games()), ""), a.out)
        return
    lang = language()
    job = convert.Converter(a.game, a.out, step=lambda s: print("== " + TEXT[lang][s], flush=True), keep=a.keep)
    try:
        job.run()
    except KeyboardInterrupt:
        job.cancel()
        sys.exit(1)
    except convert.Problem as e:
        sys.exit(explain(e, lang))
    print(TEXT[lang]["done"])


if __name__ == "__main__":
    main()
