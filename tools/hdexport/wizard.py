"""Half Luck installer window. Windows, macOS, Linux.

    python tools/hdexport/wizard.py      (or double-click Install.bat)

A step-by-step window: one question per page, each with a short explanation and
a Next button. You supply the game files yourself: your N64 ROM, your remaster
download (.zip) and an unencrypted copy of its default.xex. Then pick the SD
card or USB stick and press Install. Everything happens on this
computer; nothing is downloaded or sent anywhere. Choices are remembered in
~/.halfluck-installer.json.
"""
import hashlib
import json
import os
import queue
import re
import shutil
import subprocess
import sys
import threading
import time
import tkinter as tk
import webbrowser
from pathlib import Path
from tkinter import filedialog, ttk

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))
import export  # noqa: E402
import gamecode  # noqa: E402

SETTINGS = Path(os.environ.get('HALFLUCK_SETTINGS') or Path.home() / '.halfluck-installer.json')
APP = 'halfluck'
GREEN, RED, GREY = '#5cc77a', '#ff6b6b', '#9aa3ad'
BG, PANEL, FIELD, TEXT, GOLD, EDGE = '#111820', '#19232e', '#243240', '#edf2f7', '#efc46a', '#344454'
MUTED = '#a9b8c8'


def check(key, value):
    """(ok, note) for one input."""
    if not value:
        if key == 'xex':
            return False, 'required (see the note)'
        return False, 'required'
    p = Path(value)
    if key == 'rom':
        if not p.is_file():
            return False, 'file not found'
        ok = hashlib.sha1(p.read_bytes()).hexdigest() == export.ROM_SHA1
        return ok, 'checksum ok' if ok else 'not the supported (USA) ROM'
    if key == 'source':
        if p.is_file():
            return package_note(p)
        if p.is_dir() and (p / 'files').is_dir():
            return True, 'extracted folder'
        return False, 'not found'
    if key == 'dest':
        if not p.is_dir():
            return True, 'folder is created on Install'
        return True, f'installs in apps/{APP}'
    if key == 'xex':
        if not value:
            return True, 'not set: props and weapons stay N64'
        if not p.is_file():
            return False, 'file not found'
        try:
            return (False, 'encrypted, pick an unencrypted one') if export.xex_encrypted(p) else (True, 'unencrypted, ok')
        except SystemExit:
            return False, 'not an executable of the supported title'
    if key == 'work':
        return True, 'created if needed, about 6 GB'
    if key == 'decomp':
        if gamecode.decomp_ready(REPO, p):
            return True, 'built'
        return True, 'built from your ROM on Install'
    return True, 'ok' if p.is_dir() else 'created on Install'


TITLE_ID = bytes.fromhex('584108A9')     # the supported title

# Programs the build runs; the installer does not ship them (devkitPPC and
# ffmpeg have their own licenses and download pages).
TOOLS = (('git', 'Git', 'https://git-scm.com/downloads'),
         ('devkitppc', 'devkitPPC (devkitPro)', gamecode.DEVKITPRO_URL),
         ('ffmpeg', 'FFmpeg', gamecode.FFMPEG_URL))


def find_ffmpeg():
    """ffmpeg on PATH, or where winget put it (a PATH change only reaches new programs)."""
    if shutil.which('ffmpeg'):
        return shutil.which('ffmpeg')
    local = Path(os.environ.get('LOCALAPPDATA', ''))
    for hit in [local / 'Microsoft/WinGet/Links/ffmpeg.exe',
                *sorted(local.glob('Microsoft/WinGet/Packages/Gyan.FFmpeg*/*/bin/ffmpeg.exe'))]:
        if hit.exists():
            os.environ['PATH'] = str(hit.parent) + os.pathsep + os.environ.get('PATH', '')  # for export.py
            return str(hit)
    return None


# One-click installs with winget (Windows 10 and 11); otherwise the download page.
WINGET = {'git': 'Git.Git', 'ffmpeg': 'Gyan.FFmpeg'}


def have_tool(key):
    if key == 'devkitppc':
        return bool(gamecode.devkitpro_bash() or os.environ.get('DEVKITPPC'))
    if key == 'ffmpeg':
        return bool(find_ffmpeg())
    return bool(shutil.which(key))


def package_note(p):
    """The download zip, or the package file itself (LIVE, title 584108A9)."""
    import zipfile
    try:
        if zipfile.is_zipfile(p):
            with zipfile.ZipFile(p) as z:
                big = max(z.infolist(), key=lambda i: i.file_size)
                head = z.open(big).read(0x400)
        else:
            head = p.open('rb').read(0x400)
    except OSError:
        return False, 'cannot be read'
    if head[:4] not in (b'LIVE', b'PIRS', b'CON '):
        return False, 'no supported package inside'
    if head[0x360:0x364] != TITLE_ID:
        return False, 'a different game'
    if head[0x32C:0x340].hex().upper() != export.PACKAGE_ID:
        return False, 'not the supported package'
    return True, 'supported package'


class Wizard(tk.Tk):
    """One question per page: Next moves on once the answer checks out."""
    FIELDS = (('rom', 'N64 ROM (.z64)', 'file'),
              ('source', 'Remaster download (.zip)', 'file'),
              ('xex', 'Unencrypted default.xex', 'file'),
              ('dest', 'Install to (SD card / USB stick)', 'dir'))
    # not shown: build folders inside this one, created when needed
    HIDDEN = {'decomp': 'decomp', 'work': 'work'}
    OPTIONS = (('cheats', 'Unlock all cheats', 'Every cheat of the cheat menu is available from the start.'),
               ('levels', 'Unlock all levels', 'Every mission, difficulty and the custom mode is open from the start.'),
               ('fps', 'Show the FPS counter', 'Shows the frames per second on screen while you play.'),
               ('n64pad', 'N64 controller layout',
                'For an N64 pad on the GameCube port, such as the Switch Online N64 controller behind an adapter: '
                'Z fires, R aims and L is L, as on the N64.'))
    # (key, title, description); key None is a page without a field
    PAGES = (
        (None, 'Rights and responsible use',
         'Read this notice before starting setup. Then click Continue in the lower-right corner.'),
        (None, 'Welcome',
         'This installer builds Half Luck for the Wii and copies it to your SD card or USB stick.\n\n'
         'You must supply the game files yourself. Half Luck comes with no game data: '
         'the installer builds everything from files you already own. You need:\n\n'
         '  1.  Your own dump of the N64 cartridge (USA), as a .z64 file\n'
         '  2.  Your own copy of the 2021 console re-release download (.zip)\n'
         '  3.  An unencrypted copy of the default.xex from that download\n'
         '  4.  A FAT32 SD card or USB stick for the Wii\n\n'
         'Nothing is sent anywhere. The only download is the open-source decomp source code, '
         'fetched with git. Press Next to start.'),
        ('tools', 'Build tools',
         'The installer builds the game on this computer with three free programs. They are not '
         'included: press Install (or Download page) next to any that is missing.'),
        ('rom', 'Step 1: N64 ROM',
         'Pick your own dump of the N64 cartridge (USA version), a .z64 file. '
         'It is checked by its checksum; any other ROM is refused.'),
        ('source', 'Step 2: Remaster download',
         'Pick your own copy of the 2021 console re-release: the .zip as you downloaded it, '
         'or the package file inside it. The HD textures, models and music come from here.'),
        ('xex', 'Step 3: Unencrypted default.xex',
         'The default.xex inside the download is encrypted, and this installer does not decrypt it. '
         'Pick an unencrypted copy of that file. How to get one from your own copy is up to you '
         'and is not covered here.'),
        ('dest', 'Step 4: Install to',
         'Pick the root of the Wii\'s SD card or USB stick (FAT32). '
         f'The game is put in apps/{APP}. A missing folder is created.'),
        ('options', 'Options',
         'Tick what you want; leave them empty for the game as it was. You can change this later by '
         f'running the installer again, or by adding or deleting the files cheats, alllevels, fps and n64layout in apps/{APP}.'),
        (None, 'Ready to install',
         'Check your choices below and press Install. The first install takes about half an hour, '
         'later ones a few minutes. You can leave this window open and do something else.'),
    )

    def __init__(self, shots=None, autostart=False):
        super().__init__()
        self.title('Half Luck installer')
        k = self.k = self.winfo_fpixels('1i') / 96
        self.minsize(int(800 * k), int(610 * k))
        width, height = int(880 * k), int(670 * k)
        self.update_idletasks()
        x = max(0, (self.winfo_screenwidth() - width) // 2)
        y = max(0, (self.winfo_screenheight() - height) // 2)
        self.geometry(f'{width}x{height}+{x}+{y}')
        self.resizable(True, True)
        self.shots, self.shot_n = shots, 0
        self.lines, self.proc, self.current = queue.Queue(), None, None
        style = ttk.Style(self)
        style.theme_use('clam')
        self.configure(bg=BG)
        base = ('Segoe UI' if sys.platform == 'win32' else 'TkDefaultFont',)
        style.configure('.', background=BG, foreground=TEXT, fieldbackground=FIELD,
                        bordercolor=EDGE, lightcolor=EDGE, darkcolor=EDGE, font=(*base, 10))
        style.configure('TFrame', background=BG)
        style.configure('Panel.TFrame', background=PANEL)
        style.configure('TLabel', background=BG, foreground=TEXT)
        style.configure('Panel.TLabel', background=PANEL)
        style.configure('Head.TLabel', background=PANEL, foreground=TEXT, font=(*base, 20, 'bold'))
        style.configure('Step.TLabel', background=BG, foreground=MUTED)
        style.configure('Note.TLabel', background=PANEL, foreground=MUTED)
        style.configure('NoticeTitle.TLabel', background=PANEL, foreground=GOLD, font=(*base, 11, 'bold'))
        style.configure('NoticeBody.TLabel', background=PANEL, foreground=TEXT, font=(*base, 10))
        style.configure('Ok.TLabel', background=PANEL, foreground=GREEN)
        style.configure('Bad.TLabel', background=PANEL, foreground=RED)
        style.configure('Status.TLabel', background=BG, foreground=GREY)
        style.configure('TEntry', fieldbackground=FIELD, foreground=TEXT, insertcolor=TEXT, padding=4)
        style.configure('Bar.TCheckbutton', background=BG, foreground=GREY, indicatorbackground=FIELD,
                        indicatorforeground=GOLD)
        style.map('Bar.TCheckbutton', background=[('active', BG)])
        style.configure('TButton', background=FIELD, foreground=TEXT, padding=(10, 4), borderwidth=1)
        style.map('TButton', background=[('active', EDGE), ('disabled', PANEL)],
                  foreground=[('disabled', '#5f666e')])
        style.configure('Go.TButton', background=GOLD, foreground='#15181c', font=(*base, 11, 'bold'),
                        padding=(26, 7))
        style.map('Go.TButton', background=[('active', '#e6bb57'), ('disabled', EDGE)],
                  foreground=[('disabled', '#7d848c')])
        style.configure('Horizontal.TProgressbar', troughcolor=FIELD, background=GOLD,
                        bordercolor=EDGE, lightcolor=GOLD, darkcolor=GOLD)

        saved = json.loads(SETTINGS.read_text()) if SETTINGS.exists() else {}
        self.vars = {key: tk.StringVar(value='') for key, *_ in self.FIELDS}
        self.opts = {key: tk.BooleanVar(value=False) for key, *_ in self.OPTIONS}
        self.hidden = {key: Path(saved.get(key) or REPO / sub) for key, sub in self.HIDDEN.items()}
        self.kinds = {key: kind for key, _, kind in self.FIELDS}
        self.labels = {key: label for key, label, _ in self.FIELDS}
        self.checked = {}                   # key -> (value, (ok, note)): checks are not free

        banner = tk.Canvas(self, height=int(92 * k), bg=BG, highlightthickness=0)
        self.banner = banner
        banner.pack(fill='x')
        self.after(10, lambda: self.draw_banner(banner, k))
        root = ttk.Frame(self, padding=(int(24*k), int(16*k), int(24*k), int(18*k)))
        root.pack(fill='both', expand=True)

        # buttons first, so they keep their place when the page grows
        nav = ttk.Frame(root)
        nav.pack(fill='x', side='bottom', pady=(12, 0))
        self.step = ttk.Label(nav, text='', style='Step.TLabel')
        self.step.pack(side='left')
        self.go = ttk.Button(nav, text='Next', command=self.next, style='Go.TButton')
        self.go.pack(side='right')
        self.back = ttk.Button(nav, text='Back', command=self.prev)
        self.back.pack(side='right', padx=8)

        self.page = ttk.Frame(root, style='Panel.TFrame', padding=(int(24*k), int(20*k), int(24*k), int(20*k)))
        self.page.pack(fill='both', expand=True)
        self.head = ttk.Label(self.page, text='', style='Head.TLabel')
        self.head.pack(anchor='w')
        self.desc = ttk.Label(self.page, text='', style='Panel.TLabel', wraplength=int(700 * k),
                              justify='left')
        self.desc.pack(anchor='w', fill='x', pady=(8, 12))
        self.notice = ttk.Frame(self.page, style='Panel.TFrame')
        notices = (
            ('Rights holders', 'The original game, its re-release, the characters and the consoles belong to their respective owners. All names and trademarks belong to their respective owners.'),
            ('Independent project', 'Half Luck is an unofficial, non-commercial hobby project without endorsement from the rights holders. It contains no ROM and no game assets.'),
            ('Your responsibility', 'Use only files from copies you own and are entitled to use. Check the rules that apply where you live. Do not redistribute generated game files.'),
        )
        for heading, body in notices:
            item = ttk.Frame(self.notice, style='Panel.TFrame')
            item.pack(fill='x', pady=(0, int(10*k)))
            ttk.Label(item, text=heading, style='NoticeTitle.TLabel').pack(anchor='w')
            label = ttk.Label(item, text=body, style='NoticeBody.TLabel', justify='left', wraplength=int(710*k))
            label.pack(anchor='w', fill='x', pady=(2, 0))
        self.notice_labels = [child for item in self.notice.winfo_children() for child in item.winfo_children()
                              if child.cget('style') == 'NoticeBody.TLabel']
        self.page.bind('<Configure>', lambda e: self.resize_notice(e.width), add='+')

        self.row = ttk.Frame(self.page, style='Panel.TFrame')        # the one field of a step
        self.entry = ttk.Entry(self.row)
        self.entry.pack(side='left', fill='x', expand=True)
        ttk.Button(self.row, text='Browse…', command=lambda: self.browse(self.key)).pack(side='left', padx=(6, 0))
        self.note = ttk.Label(self.page, text='', style='Note.TLabel')

        self.tools = ttk.Frame(self.page, style='Panel.TFrame')      # the tools page
        self.tool_notes = {}
        for r, (key, label, url) in enumerate(TOOLS):
            ttk.Label(self.tools, text=label, style='Panel.TLabel').grid(row=r, column=0, sticky='w',
                                                                       padx=(0, 16), pady=3)
            note = ttk.Label(self.tools, text='', style='Note.TLabel')
            note.grid(row=r, column=1, sticky='w', padx=(0, 16))
            if key in WINGET and shutil.which('winget'):
                btn = ttk.Button(self.tools, text='Install', command=lambda k=key: self.winget(k))
            else:
                btn = ttk.Button(self.tools, text='Download page', command=lambda u=url: webbrowser.open(u))
            btn.grid(row=r, column=2, sticky='w')
            self.tool_notes[key] = (note, btn)
        ttk.Button(self.tools, text='Check again', command=self.validate).grid(
            row=len(TOOLS), column=0, sticky='w', pady=(12, 0))

        self.options = ttk.Frame(self.page, style='Panel.TFrame')    # the options page
        style.configure('Opt.TCheckbutton', background=PANEL, foreground=TEXT, indicatorbackground=FIELD,
                        indicatorforeground=GOLD, font=(*base, 11))
        style.map('Opt.TCheckbutton', background=[('active', PANEL)])
        for key, label, note in self.OPTIONS:
            ttk.Checkbutton(self.options, text=label, variable=self.opts[key],
                            style='Opt.TCheckbutton').pack(anchor='w', pady=(6, 0))
            ttk.Label(self.options, text=note, style='Note.TLabel').pack(anchor='w', padx=(26, 0))

        self.summary = ttk.Frame(self.page, style='Panel.TFrame')    # last page
        self.sum_rows = {}
        for r, (key, label, _) in enumerate(self.FIELDS):
            ttk.Label(self.summary, text=label, style='Note.TLabel').grid(row=r, column=0, sticky='nw',
                                                                         padx=(0, 12), pady=2)
            v = ttk.Label(self.summary, text='', style='Panel.TLabel', wraplength=int(480 * k))
            v.grid(row=r, column=1, sticky='w', pady=2)
            self.sum_rows[key] = v
        ttk.Label(self.summary, text='Options', style='Note.TLabel').grid(row=len(self.FIELDS), column=0,
                                                                    sticky='nw', padx=(0, 12), pady=2)
        self.sum_opts = ttk.Label(self.summary, text='', style='Panel.TLabel')
        self.sum_opts.grid(row=len(self.FIELDS), column=1, sticky='w', pady=2)
        self.summary.columnconfigure(1, weight=1)

        self.run = ttk.Frame(self.page, style='Panel.TFrame')        # progress, on the last page
        self.progress = ttk.Progressbar(self.run, maximum=1000)    # shown once Install is pressed
        line = self.line = ttk.Frame(self.run, style='Panel.TFrame')
        line.pack(fill='x', pady=(14, 0))
        self.status = ttk.Label(line, text='', style='Note.TLabel', wraplength=int(520 * k), justify='left')
        self.status.pack(side='left')
        self.clock = ttk.Label(line, text='', style='Note.TLabel')
        self.clock.pack(side='right')
        self.log_open = tk.BooleanVar(value=False)
        ttk.Checkbutton(nav, text='Details', variable=self.log_open, command=self.toggle_log,
                        style='Bar.TCheckbutton').pack(side='right', padx=10)
        self.log = tk.Text(self.run, height=8, font=('TkFixedFont', 9), wrap='none', relief='flat',
                           bg=FIELD, fg=GREY, insertbackground=TEXT)

        for v in self.vars.values():
            v.trace_add('write', lambda *_: self.validate())
        self.at, self.key = 0, None
        self.show(0)
        self.after(100, self.pump)
        if autostart:
            self.after(1500, self.start)
        if shots and not autostart:
            self.after(1200, self.tour)

    def resize_notice(self, width):
        for label in self.notice_labels:
            label.configure(wraplength=max(200, width - int(52 * self.k)))
        self.desc.configure(wraplength=max(200, width - int(52 * self.k)))

    def draw_banner(self, c, k):
        """Draw the brand header and a segmented page indicator."""
        w, h = max(c.winfo_width(), int(800 * k)), int(92 * k)
        c.delete('all')
        for i in range(h):
            t = i / h
            c.create_line(0, i, w, i, fill='#%02x%02x%02x' % (int(0x23 - 0x12 * t), int(0x34 - 0x1c * t),
                                                               int(0x45 - 0x28 * t)))
        icon = REPO / 'meta' / 'icon.png'
        x = int(24 * k)
        if icon.exists():
            try:
                self.icon_img = tk.PhotoImage(file=str(icon))
                if k >= 1.8:
                    self.icon_img = self.icon_img.zoom(2, 2)
                c.create_image(x, h // 2, image=self.icon_img, anchor='w')
                x += self.icon_img.width() + int(16 * k)
            except tk.TclError:
                pass
        font = 'Segoe UI' if sys.platform == 'win32' else 'TkDefaultFont'
        c.create_text(x, h // 2 - int(11 * k), anchor='w', text='Half Luck',
                      fill=TEXT, font=(font, 20, 'bold'))
        c.create_text(x, h // 2 + int(16 * k), anchor='w', fill=MUTED, font=(font, 10),
                      text='Wii installation assistant')
        c.create_text(w - int(24*k), h // 2, anchor='e', text='SETUP', fill=GOLD, font=(font, 10, 'bold'))
        count = len(self.PAGES)
        for n in range(count):
            left = int(n * w / count)
            right = int((n + 1) * w / count) - 2
            c.create_rectangle(left, h-int(4*k), right, h, outline='',
                               fill=GOLD if n <= getattr(self, 'at', 0) else EDGE)
        c.bind('<Configure>', lambda e: self.draw_banner(c, k) if e.width != w else None)

    # ------------------------------------------------------------- pages
    def show(self, i):
        self.at = i
        key, title, text = self.PAGES[i]
        self.key = key if key not in ('tools', 'options') else None
        self.head.configure(text=title)
        self.desc.configure(text=text)
        for w in (self.row, self.note, self.notice, self.tools, self.options, self.summary, self.run):
            w.pack_forget()
        if i == 0:
            self.notice.pack(fill='x', pady=(4, 0))
        if key == 'tools':
            self.tools.pack(fill='x')
        elif key == 'options':
            self.options.pack(fill='x')
        elif key:
            self.entry.configure(textvariable=self.vars[key])
            self.row.pack(fill='x')
            self.note.pack(anchor='w', pady=(8, 0))
            self.entry.focus_set()
            self.entry.icursor('end')
        last = i == len(self.PAGES) - 1
        if last:
            for k, lab in self.sum_rows.items():
                lab.configure(text=self.vars[k].get().strip() or '(not set)')
            on = [label for key, label, _ in self.OPTIONS if self.opts[key].get()]
            self.sum_opts.configure(text=', '.join(on) or 'none')
            self.summary.pack(fill='x')
            self.run.pack(fill='both', expand=True)
        self.step.configure(text=f'Page {i + 1} of {len(self.PAGES)}')
        self.back.configure(state='normal' if i and not self.proc else 'disabled')
        self.go.configure(text='Install' if last else ('Continue' if i == 0 else 'Next'),
                          command=self.start if last else self.next)
        self.draw_banner(self.banner, self.k)
        self.validate()

    def next(self):
        if self.at < len(self.PAGES) - 1 and self.page_ok():
            self.show(self.at + 1)

    def prev(self):
        if self.at and not self.proc:
            self.show(self.at - 1)

    def check(self, key):
        value = self.vars[key].get().strip()
        hit = self.checked.get(key)
        if not hit or hit[0] != value:
            hit = self.checked[key] = (value, check(key, value))
        return hit[1]

    def winget(self, key):
        """Install a tool with winget in its own window, then check again when it closes."""
        note, btn = self.tool_notes[key]
        note.configure(text='installing… (see the other window)', style='Note.TLabel')
        btn.configure(state='disabled')
        # in its own window, which stays open when winget fails so the reason can be read
        proc = subprocess.Popen(f'cmd /c "winget install -e --id {WINGET[key]} --source winget '
                                '--accept-source-agreements --accept-package-agreements || pause"',
                                creationflags=getattr(subprocess, 'CREATE_NEW_CONSOLE', 0))

        def wait():
            if proc.poll() is None:
                self.after(1000, wait)
                return
            btn.configure(state='normal')
            if key == 'git' and not shutil.which('git'):          # Git for Windows' usual place
                for d in (Path(os.environ.get('ProgramFiles', 'C:/Program Files')) / 'Git/cmd',):
                    if (d / 'git.exe').exists():
                        os.environ['PATH'] = str(d) + os.pathsep + os.environ['PATH']
            self.validate()
            if not have_tool(key):
                note.configure(text='✖ not installed: try the download page', style='Bad.TLabel')
        wait()

    def tools_ok(self):
        ok = True
        for key, (note, btn) in self.tool_notes.items():
            have = have_tool(key)
            note.configure(text='✔ installed' if have else '✖ missing',
                           style='Ok.TLabel' if have else 'Bad.TLabel')
            btn.grid() if not have else btn.grid_remove()
            ok &= have
        return ok

    def page_ok(self):
        if self.PAGES[self.at][0] == 'tools':
            return self.tools_ok()
        return self.check(self.key)[0] if self.key else True

    # ------------------------------------------------------------------ ui
    def toggle_log(self):
        if self.log_open.get():
            self.log.pack(fill='both', expand=True, pady=(8, 0))
        else:
            self.log.pack_forget()

    def browse(self, key):
        if self.kinds[key] == 'file':
            types = {'rom': [('N64 ROM', '*.z64')], 'source': [('Zip', '*.zip')],
                     'xex': [('Executable', '*.xex')]}[key]
            v = filedialog.askopenfilename(filetypes=types + [('All files', '*')])
        else:
            v = filedialog.askdirectory()
        if v:
            self.vars[key].set(v)

    def validate(self):
        """Updates the current page; True when every field checks out."""
        bad = [k for k, *_ in self.FIELDS if not self.check(k)[0]]
        if not all(have_tool(k) for k, *_ in TOOLS):
            bad.append('tools')
        if self.key:
            value = self.vars[self.key].get().strip()
            ok, msg = self.check(self.key)
            self.note.configure(text=('✔ ' if ok else '✖ ') + msg,
                                style='Ok.TLabel' if ok and value else ('Note.TLabel' if ok else 'Bad.TLabel'))
            if not self.proc:
                self.go.configure(state='normal' if ok else 'disabled')
        elif self.PAGES[self.at][0] == 'tools' and not self.proc:
            self.go.configure(state='normal' if self.tools_ok() else 'disabled')
        elif getattr(self, 'complete', False):
            self.go.configure(state='normal')
        elif self.at == len(self.PAGES) - 1 and not self.proc:
            self.go.configure(state='disabled' if bad else 'normal')
            if not self.current:
                self.status.configure(
                    text='Ready.' if not bad else
                    'Go back and fix: ' + ', '.join(self.labels.get(k, 'Build tools') for k in bad),
                    style='Note.TLabel' if not bad else 'Bad.TLabel')
        elif not self.proc:
            self.go.configure(state='normal')
        return not bad


    def remember(self):
        v = {k: x.get().strip() for k, x in self.vars.items()}
        v.update({k: x.get() for k, x in self.opts.items()})
        SETTINGS.write_text(json.dumps(v, indent=1))

    def say(self, text, tag=None):
        self.log.insert('end', text + '\n', tag)
        self.log.see('end')

    def tour(self):
        """Screenshot mode: one picture per page, then stop at Install."""
        self.shot(f'page{self.at + 1}')
        if self.at < len(self.PAGES) - 1:
            self.show(self.at + 1)
            self.after(800, self.tour)
        elif os.environ.get('HALFLUCK_WIZARD_CLOSE'):
            self.after(500, self.destroy)

    def shot(self, name=None):
        if not self.shots:
            return
        try:
            from PIL import ImageGrab
            self.attributes('-topmost', True)
            self.lift()
            self.update()
            x, y = self.winfo_rootx(), self.winfo_rooty()
            img = ImageGrab.grab(bbox=(x, y, x + self.winfo_width(), y + self.winfo_height()))
            self.shot_n += 1
            img.save(Path(self.shots) / f'wizard-{self.shot_n:02}{"-" + name if name else ""}.png')
            self.attributes('-topmost', False)
        except Exception as exc:  # screenshots are only for documentation
            self.say(f'screenshot failed: {exc}')

    # ----------------------------------------------------------------- run
    def start(self):
        if self.at != len(self.PAGES) - 1:
            self.show(len(self.PAGES) - 1)
        if not self.validate():
            return
        self.remember()
        v = {k: x.get().strip() for k, x in self.vars.items()}
        v.update({k: str(p) for k, p in self.hidden.items()})
        args = [sys.executable, '-u', str(HERE / 'export.py'), '--fresh']
        for key in ('rom', 'source', 'dest', 'decomp', 'xex', 'work'):
            if v[key]:
                args += [f'--{key}', v[key]]
        args += [f'--{key}' for key, x in self.opts.items() if x.get()]
        self.log.delete('1.0', 'end')
        self.progress.pack(fill='x', pady=(14, 4), before=self.line)
        self.line.pack_configure(pady=0)
        self.progress['value'] = 0
        self.current = None
        self.weights = self.estimate(v)
        self.t0 = self.ts = time.time()
        self.stage_i = 0
        self.proc = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                     encoding='utf-8', errors='replace',
                                     env=dict(os.environ, PYTHONIOENCODING='utf-8'),
                                     creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
        self.go.configure(state='disabled')
        self.back.configure(state='disabled')
        self.tick()                         # needs self.proc
        threading.Thread(target=self.read, daemon=True).start()

    TYPICAL = {'prepare': 10, 'textures': 30, 'worlds': 80, 'models': 20, 'paired': 5,
               'runway': 8, 'bunker': 15, 'coverage': 10, 'complete': 6, 'fixes': 8,
               'multiplayer': 3, 'intro': 50, 'audio': 15, 'finish': 2, 'install': 2}

    def estimate(self, v):
        """Typical seconds per stage on this machine's inputs (first runs take longer)."""
        w = dict(self.TYPICAL)
        decomp = Path(v['decomp'])
        try:
            ready = gamecode.decomp_ready(REPO, decomp)
        except OSError:          # build files missing: the build itself says so
            ready = False
        w['gamecode'] = (1200 if not ready else 0) + (
            240 if not (REPO / 'port/halfluck.dol').exists() else 5)
        work = Path(v['work'])
        w['source'] = 10 if ((work / 'remaster-files/.done').exists()
                             and (work / 'prepared-assets/.done').exists()) else 300
        return [w[name] for name in export.STAGES]

    def tick(self):
        if not self.proc:
            return
        now = time.time()
        done = sum(self.weights[:self.stage_i])
        cur = self.weights[self.stage_i] if self.stage_i < len(self.weights) else 0
        spent = now - self.ts
        part = min(spent, cur * 0.95) if cur else 0
        total = sum(self.weights)
        self.progress['value'] = int(1000 * (done + part) / total)
        left = sum(self.weights[self.stage_i + 1:]) + max(cur - spent, 5)

        def mmss(t):
            t = int(t)
            return f'{t // 3600}:{t // 60 % 60:02d}:{t % 60:02d}' if t >= 3600 else f'{t // 60}:{t % 60:02d}'
        self.clock.configure(text=f'Elapsed {mmss(now - self.t0)}   ·   about {mmss(left)} left')
        self.after(1000, self.tick)

    def read(self):
        for line in self.proc.stdout:
            self.lines.put(line.rstrip('\n'))
        self.lines.put(None)

    def pump(self):
        try:
            while True:
                line = self.lines.get_nowait()
                if line is None:
                    self.done()
                    break
                self.handle(line)
        except queue.Empty:
            pass
        self.after(100, self.pump)

    def handle(self, line):
        self.say(line)
        m = re.match(r'\[(\d+)/(\d+)\] (.*)', line)
        if m:
            self.current = m[3]
            self.stage_i, self.ts = int(m[1]) - 1, time.time()
            self.status.configure(text=f'Step {m[1]} of {m[2]}: {m[3]}', style='Note.TLabel')
            if self.shots and int(m[1]) in (2, 6, 12, 15):
                self.after(400, self.shot)

    def finished(self):
        """The last page after a good install: what to do next, and Close."""
        dest = Path(self.vars['dest'].get().strip()) / 'apps' / APP
        on = [label for key, label, _ in self.OPTIONS if self.opts[key].get()]
        self.head.configure(text='Installation complete')
        self.desc.configure(text=f'The game is installed in {dest}.\n\n'
                                 '1.  Put the SD card or USB stick in the Wii.\n'
                                 '2.  Start the Homebrew Channel and pick the game.\n\n'
                                 'Options: ' + (', '.join(on) if on else 'none') + '. '
                                 'Run the installer again to change them.')
        self.summary.pack_forget()
        self.progress.pack_forget()
        self.go.configure(text='Close', command=self.destroy, state='normal')
        self.step.configure(text='Done')
        self.complete = True

    def done(self):
        rc = self.proc.wait()
        self.proc = None
        t = int(time.time() - self.t0)
        self.clock.configure(text=f'Total time {t // 60}:{t % 60:02d}')
        text = self.log.get('1.0', 'end')
        if rc == 0:
            self.progress['value'] = 1000
            m = re.search(r'release check: (\d+) of (\d+)', text)
            msg = 'Installed. Put the card or stick in the Wii and start it from the Homebrew Channel.'
            if m:
                bad = sorted(set(re.findall(r'^\s+(?:different|missing): (\S+)', text.split('release check:')[1].split('\ncompare:')[0], re.M)))
                msg = f'Installed. Check: {m[1]} of {m[2]} HD files as expected' + (
                    f' (differs: {", ".join(bad)})' if bad else '.')
            self.status.configure(text=msg, style='Ok.TLabel' if not m or m[1] == m[2] else 'Bad.TLabel')
            self.finished()
        else:
            self.status.configure(text=f'Stopped at: {self.current}. Tick Details to see why.', style='Bad.TLabel')
        self.back.configure(state='disabled' if getattr(self, 'complete', False) else 'normal')
        self.validate()
        if self.shots:
            self.after(600, lambda: self.shot('result'))
            if os.environ.get('HALFLUCK_WIZARD_CLOSE'):
                self.after(2500, self.destroy)


if __name__ == '__main__':
    if os.name == 'nt':
        try:
            import ctypes
            ctypes.windll.shcore.SetProcessDpiAwareness(1)
        except (AttributeError, OSError):
            pass
    shots = None
    if '--screenshots' in sys.argv:          # documentation only
        shots = sys.argv[sys.argv.index('--screenshots') + 1]
        Path(shots).mkdir(parents=True, exist_ok=True)
    Wizard(shots, autostart='--autostart' in sys.argv).mainloop()
