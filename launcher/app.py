"""The Healthy RPG Adventure launcher window: python -m launcher [--game DIR]

Edits ringfit.ini next to ringfit.exe (screen, controls, key bindings, Ring-Con), shows the Joy-Cons and the Ring-Con
live (ringview.py), builds the game from the player's copy in a release (setupwin.py) and starts the game. Settings are
read from the file when the window opens and written back, line by line, by Save and by Begin Adventure; a setting left
at the game's default is not written. Decisions about the ini live in settings.py, the choices in options.py.
"""
import argparse
import ctypes
import os
import subprocess
import sys
from pathlib import Path

try:
    ctypes.windll.shcore.SetProcessDpiAwareness(1)   # before the first Tk window, so Windows does not stretch it
except (AttributeError, OSError):         # not Windows, or a manifest set it
    pass

import tkinter as tk                       # noqa: E402
from tkinter import filedialog, messagebox, ttk   # noqa: E402
from tkinter import font as tkfont         # noqa: E402

from . import options as opt               # noqa: E402
from . import paths, prepare, ringview, settings    # noqa: E402
from .setupwin import SetupWindow          # noqa: E402

TITLE = 'Healthy RPG Adventure'
# Forest and parchment with a gold ring: the adventure's colours.
BG, PANEL, INK, MUTED = '#16342a', '#f5ebd0', '#3b2c18', '#7a6a4c'
GOLD, GOLD_HI, LEAF, LEAF_DK, SKY_TOP, SKY_BOT = '#e3a82a', '#f4c34f', '#5aa845', '#2f6f3a', '#5fb4d9', '#d7f0e4'


# Tk replaces a font family the system lacks with its default, a small bitmap one on some Linux systems.
SERIF, SANS = ('Georgia', 'Segoe UI') if os.name == 'nt' else ('DejaVu Serif', 'DejaVu Sans')
RING_POLL_MS = 50


class Banner(tk.Canvas):
    """The header: sky, hills, the sun and a gold ring, drawn again at each size."""

    def __init__(self, master):
        super().__init__(master, height=110, highlightthickness=0, bd=0, bg=BG)
        self.title_font = tkfont.Font(family=SERIF, size=24, weight='bold')
        self.sub_font = tkfont.Font(family=SERIF, size=11, slant='italic')
        self.bind('<Configure>', self.draw)

    @staticmethod
    def blend(a, b, t):
        pa = [int(a[i:i + 2], 16) for i in (1, 3, 5)]
        pb = [int(b[i:i + 2], 16) for i in (1, 3, 5)]
        return '#%02x%02x%02x' % tuple(round(x + (y - x) * t) for x, y in zip(pa, pb))

    def draw(self, event=None):
        w, h = self.winfo_width(), self.winfo_height()
        self.delete('all')
        for y in range(h):
            self.create_line(0, y, w, y, fill=self.blend(SKY_TOP, SKY_BOT, y / h))
        self.create_oval(w - 150, 14, w - 94, 70, fill='#fff1b0', outline='#ffe27a', width=3)
        self.create_polygon(0, h, 0, h * 0.62, w * 0.18, h * 0.38, w * 0.36, h * 0.66, w * 0.55, h * 0.42,
                            w * 0.78, h * 0.7, w, h * 0.5, w, h, fill=LEAF)
        self.create_polygon(0, h, 0, h * 0.82, w * 0.25, h * 0.66, w * 0.5, h * 0.86, w * 0.72, h * 0.72, w, h * 0.88,
                            w, h, fill=LEAF_DK)
        # The ring: a gold circle with a darker inner edge, the Ring-Con's shape.
        cx, cy, r = 62, 56, 34
        self.create_oval(cx - r, cy - r, cx + r, cy + r, outline=GOLD, width=10)
        self.create_oval(cx - r + 6, cy - r + 6, cx + r - 6, cy + r - 6, outline='#b9801a', width=2)
        self.create_text(122, 44, text=TITLE.upper(), anchor='w', font=self.title_font, fill='#fffaf0')
        self.create_text(124, 80, text='Train hard. Level up. Save the world.', anchor='w', font=self.sub_font,
                         fill='#fff6d6')


class GoldButton(tk.Label):
    """A flat gold button that lights up under the pointer."""

    def __init__(self, master, text, command, big=False, **kw):
        font = tkfont.Font(family=SERIF, size=15 if big else 10, weight='bold')
        super().__init__(master, text=text, font=font, bg=GOLD, fg='#3a2606', cursor='hand2', relief='raised', bd=3,
                         padx=22 if big else 12, pady=8 if big else 4, **kw)
        self.command = command
        self.bind('<Enter>', lambda e: self.config(bg=GOLD_HI))
        self.bind('<Leave>', lambda e: self.config(bg=GOLD))
        self.bind('<ButtonRelease-1>', lambda e: self.command())


class Launcher(tk.Tk):
    def __init__(self, game_dir):
        super().__init__()
        self.title(TITLE)
        self.configure(bg=BG)
        self.minsize(780, 660)
        self.geometry('860x760')
        self.set_icon()
        self.monitor = ringview.Monitor()
        self.watching = None    # the settings the running monitor was started with
        self.game_dir = Path(game_dir) if game_dir else None
        self.ini = None
        self.vars = {}
        self.bind_labels = {}
        self.bind_pads = {}
        self.style_widgets()
        Banner(self).pack(fill='x')
        self.status = tk.StringVar()
        self.build_tabs()
        self.build_footer()
        self.load(self.game_dir)
        self.protocol('WM_DELETE_WINDOW', self.close)
        self.watch_ring()

    def set_icon(self):
        try:
            if os.name == 'nt':
                here = paths.root()
                ico = next(p for p in (Path(getattr(sys, '_MEIPASS', here)) / 'ringfit.ico',
                                       here / 'runtime' / 'ringfit.ico') if p.is_file())
                self.iconbitmap(default=str(ico))
            else:
                png = next(p for p in (Path(__file__).with_name('icon.png'),
                                       paths.root() / 'docs' / 'images' / 'icon.png') if p.is_file())
                self.icon_image = tk.PhotoImage(file=str(png))
                self.iconphoto(True, self.icon_image)
        except (StopIteration, tk.TclError):
            pass    # the window works without it

    # ---- the Ring-Con --------------------------------------------------------------------------------------------
    def ring_env(self):
        """The Ring-Con tab's switches as they stand, so the picture follows them before Save."""
        return {'RFA_' + k.upper(): str(int(self.vars[k][1].get())) for k in ('joycon', 'ringcon', 'ringcon_invert')}

    def watch_ring(self):
        """Keep the monitor in step with the game folder and the switches, and draw its last status."""
        wanted = (self.game_dir, tuple(self.ring_env().values()))
        if wanted != self.watching:
            self.watching = wanted
            self.monitor.start(self.game_dir / settings.GAME_EXE if self.game_dir else None, self.ring_env())
        status = self.monitor.status
        self.ring_view.show(status)
        self.ring_badge.show(status)
        self.after(RING_POLL_MS, self.watch_ring)

    def close(self):
        self.monitor.stop()     # the Joy-Cons are free for the game again
        self.destroy()

    # ---- styling ------------------------------------------------------------------------------------------------
    def style_widgets(self):
        s = ttk.Style(self)
        s.theme_use('clam')
        body = tkfont.Font(family=SANS, size=10)
        self.option_add('*Font', body)
        self.option_add('*TCombobox*Listbox.font', body)
        s.configure('.', background=PANEL, foreground=INK, font=body)
        s.configure('TFrame', background=PANEL)
        s.configure('TLabel', background=PANEL, foreground=INK)
        s.configure('Hint.TLabel', foreground=MUTED, font=(SANS, 9, 'italic'))
        s.configure('Head.TLabel', font=(SERIF, 13, 'bold'), foreground=LEAF_DK)
        s.configure('TCheckbutton', background=PANEL, foreground=INK, focuscolor=PANEL)
        s.map('TCheckbutton', background=[('active', PANEL)])
        s.configure('TCombobox', fieldbackground='#fffaf0', background=GOLD, arrowcolor=INK, padding=3)
        s.map('TCombobox', fieldbackground=[('readonly', '#fffaf0')], selectbackground=[('readonly', '#fffaf0')],
              selectforeground=[('readonly', INK)])
        s.configure('TEntry', fieldbackground='#fffaf0', padding=3)
        s.configure('Horizontal.TScale', background=PANEL, troughcolor='#d9c89b')
        s.configure('TNotebook', background=BG, borderwidth=0, tabmargins=(8, 8, 8, 0))
        s.configure('TNotebook.Tab', background='#2d5a43', foreground='#e8dfc0', padding=(18, 8),
                    font=(SERIF, 11, 'bold'), borderwidth=0)
        s.map('TNotebook.Tab', background=[('selected', PANEL)], foreground=[('selected', LEAF_DK)])
        s.configure('Horizontal.TProgressbar', background=LEAF, troughcolor='#d9c89b', bordercolor='#d9c89b')
        s.configure('Key.TButton', background=GOLD, foreground='#3a2606', padding=(10, 2))
        s.map('Key.TButton', background=[('active', GOLD_HI)])

    # ---- tabs ----------------------------------------------------------------------------------------------------
    def build_tabs(self):
        self.tabs = ttk.Notebook(self)
        self.tabs.pack(fill='both', expand=True, padx=14, pady=(10, 0))
        self.screen_tab = self.page('Screen')
        self.controls_tab = self.page('Controls')
        self.keys_tab = self.page('Key Bindings')
        self.ring_tab = self.page('Ring-Con')
        self.build_screen()
        self.build_controls()
        self.build_keys()
        self.build_ring()

    def page(self, name):
        frame = ttk.Frame(self.tabs, padding=18)
        frame.columnconfigure(1, weight=1)
        self.tabs.add(frame, text=name)
        return frame

    def row(self, parent, r, label, hint=None):
        ttk.Label(parent, text=label).grid(row=r, column=0, sticky='w', pady=6, padx=(0, 16))
        if hint:
            ttk.Label(parent, text=hint, style='Hint.TLabel').grid(row=r, column=2, sticky='w', padx=(12, 0))

    def heading(self, parent, r, text):
        ttk.Label(parent, text=text, style='Head.TLabel').grid(row=r, column=0, columnspan=3, sticky='w', pady=(14, 2))

    def choice(self, parent, r, label, key, mapping, default, hint=None):
        """A drop-down over mapping (ini value -> text) bound to the ini key."""
        self.row(parent, r, label, hint)
        var = tk.StringVar()
        box = ttk.Combobox(parent, textvariable=var, state='readonly', width=30,
                           values=list(mapping.values()) if isinstance(mapping, dict) else list(mapping))
        box.grid(row=r, column=1, sticky='w')
        self.vars[key] = ('choice', var, mapping, default)
        return box

    def toggle(self, parent, r, label, key, default, hint=None):
        self.row(parent, r, label, hint)
        var = tk.BooleanVar()
        ttk.Checkbutton(parent, variable=var).grid(row=r, column=1, sticky='w')
        self.vars[key] = ('bool', var, None, default)

    def slider(self, parent, r, label, key, lo, hi, default, unit='', hint=None):
        self.row(parent, r, label, hint)
        var = tk.DoubleVar()
        cell = ttk.Frame(parent)
        cell.grid(row=r, column=1, sticky='w')
        ttk.Scale(cell, from_=lo, to=hi, variable=var, length=220).pack(side='left')
        shown = ttk.Label(cell, width=7)
        shown.pack(side='left', padx=8)
        var.trace_add('write', lambda *_: shown.config(text=f'{var.get():.0f}{unit}' if hi > 10 else f'{var.get():.2f}'))
        self.vars[key] = ('num', var, (lo, hi), default)

    def build_screen(self):
        p = self.screen_tab
        self.heading(p, 0, 'Window and picture')
        self.row(p, 1, 'Aspect ratio')
        self.aspect_var = tk.StringVar()
        self.aspect_box = ttk.Combobox(p, textvariable=self.aspect_var, state='readonly', width=12,
                                       values=opt.ASPECTS + ['custom'])
        self.aspect_box.grid(row=1, column=1, sticky='w')
        self.aspect_box.bind('<<ComboboxSelected>>', lambda e: self.aspect_changed())
        self.row(p, 2, 'Resolution', 'The size the game draws at (window size follows it)')
        self.res_var = tk.StringVar()
        self.res_box = ttk.Combobox(p, textvariable=self.res_var, width=14)
        self.res_box.grid(row=2, column=1, sticky='w')
        self.res_box.bind('<<ComboboxSelected>>', lambda e: self.res_changed())
        self.toggle(p, 3, 'Fullscreen', 'fullscreen', False, 'Borderless; F11 switches in game')
        self.choice(p, 4, 'Picture shape', 'aspect', opt.PICTURE_SHAPES, 'fit',
                    'When the window is a different shape')
        self.choice(p, 5, 'Movie shape', 'movie_aspect', opt.MOVIE_SHAPES, 'keep')
        self.choice(p, 6, 'HUD width', 'hud_width', opt.HUD_WIDTHS, 'full', 'On screens wider than 16:9')
        self.heading(p, 7, 'Performance')
        self.choice(p, 8, 'Frame rate limit', 'fps_limit', opt.FPS_LIMITS, '60', "'display' matches your monitor")
        self.choice(p, 9, 'Presentation', 'vk_present', opt.PRESENT_MODES, 'mailbox')
        self.choice(p, 10, 'Render scale', 'render_scale', opt.RENDER_SCALES, 'game', "'game' is the game's own 5/6")
        self.slider(p, 11, 'Field of view', 'fov', 70, 140, 100, '%', '100 is the game\'s own')

    def build_controls(self):
        p = self.controls_tab
        self.heading(p, 0, 'Gamepad')
        self.choice(p, 1, 'Button layout', 'pad_layout', opt.PAD_LAYOUTS, 'auto', 'Which face button is A')
        self.choice(p, 2, 'Button prompts', 'prompts', opt.PROMPTS, 'nintendo', 'The icons the game shows')
        self.toggle(p, 3, 'Motion controls', 'motion', True)
        self.toggle(p, 4, 'Move ring with gyro', 'ring_gyro', False, 'Instead of the right stick, without a real ring')
        self.toggle(p, 5, 'Vibration', 'rumble', True)
        self.slider(p, 6, 'Vibration strength', 'rumble_strength', 0, 300, 130, '%')
        self.slider(p, 7, 'Stick dead zone', 'stick_deadzone', 0, 50, 8, '%', 'Raise it if a stick drifts')
        self.slider(p, 8, 'Camera speed', 'stick_sens', 0.1, 3.0, 1.0)
        self.heading(p, 9, 'Mouse')
        self.choice(p, 10, 'Mouse camera', 'mouse_mode', opt.MOUSE_MODES, 'direct')

    def build_ring(self):
        p = self.ring_tab
        self.heading(p, 0, 'Your controllers, live')
        self.ring_view = ringview.RingView(p, (SERIF, SANS))
        self.ring_view.grid(row=1, column=0, columnspan=3, pady=(6, 8))
        self.toggle(p, 2, 'Ring-Con attached', 'ringcon', True,
                    'Without a ring the game stops at the Suit-Up Guide')
        self.toggle(p, 3, 'Read Joy-Cons directly', 'joycon', True,
                    'Right Joy-Con = Ring-Con, left = leg strap')
        self.toggle(p, 4, 'Invert squeeze and pull', 'ringcon_invert', False, 'For a real Ring-Con reading backwards')
        self.toggle(p, 5, 'Heart-rate camera', 'ir', True, 'Right Joy-Con IR camera')
        ttk.Label(p, style='Hint.TLabel', wraplength=700, justify='left',
                  text='Without Joy-Cons, the right stick or mouse moves the ring, ZR squeezes and ZL pulls.').grid(
            row=6, column=0, columnspan=3, sticky='w', pady=(8, 0))

    def build_keys(self):
        p = self.keys_tab
        ttk.Label(p, style='Hint.TLabel',
                  text='Press Set, then the key or mouse button. The list picks the controller\'s button, trigger or '
                       'stick direction; Default follows the button layout.', wraplength=700).grid(row=0, column=0, columnspan=4, sticky='w')
        canvas = tk.Canvas(p, bg=PANEL, highlightthickness=0, height=330)
        bar = ttk.Scrollbar(p, orient='vertical', command=canvas.yview)
        inner = ttk.Frame(canvas)
        inner.bind('<Configure>', lambda e: canvas.configure(scrollregion=canvas.bbox('all')))
        canvas.create_window((0, 0), window=inner, anchor='nw')
        canvas.configure(yscrollcommand=bar.set)
        canvas.grid(row=1, column=0, columnspan=3, sticky='nsew', pady=(8, 0))
        bar.grid(row=1, column=3, sticky='ns', pady=(8, 0))
        p.rowconfigure(1, weight=1)
        # X11 reports the wheel as buttons 4 and 5
        wheel = {'<MouseWheel>': lambda e: canvas.yview_scroll(-e.delta // 120, 'units')} if os.name == 'nt' else {
            '<Button-4>': lambda e: canvas.yview_scroll(-1, 'units'),
            '<Button-5>': lambda e: canvas.yview_scroll(1, 'units')}
        canvas.bind('<Enter>', lambda e: [canvas.bind_all(k, f) for k, f in wheel.items()])
        canvas.bind('<Leave>', lambda e: [canvas.unbind_all(k) for k in wheel])
        for i, (name, label) in enumerate(opt.BINDABLE):
            ttk.Label(inner, text=label, width=18).grid(row=i, column=0, sticky='w', pady=3)
            value = ttk.Label(inner, width=15, foreground=LEAF_DK)
            value.grid(row=i, column=1, sticky='w')
            self.bind_labels[name] = value
            ttk.Button(inner, text='Set', style='Key.TButton', width=6,
                       command=lambda n=name, lb=label: self.capture(n, lb)).grid(row=i, column=2, padx=4)
            ttk.Button(inner, text='Reset', style='Key.TButton', width=6,
                       command=lambda n=name: self.reset_bind(n)).grid(row=i, column=4, padx=4)
            box = ttk.Combobox(inner, state='readonly', width=19, values=list(opt.PAD_INPUTS.values()))
            box.grid(row=i, column=3, padx=4)
            box.bind('<<ComboboxSelected>>', lambda e, n=name: self.bind_pad(n))
            # The wheel scrolls the page; over a list it would change the binding
            for event in ('<MouseWheel>', '<Button-4>', '<Button-5>'):
                box.bind(event, lambda e: [wheel[k](e) for k in wheel if k == '<MouseWheel>' or k[-2] == str(e.num)]
                         and 'break')
            self.bind_pads[name] = box
        ttk.Button(p, text='Reset all bindings', style='Key.TButton', command=self.reset_all_binds).grid(
            row=2, column=0, sticky='w', pady=(10, 0))

    def build_footer(self):
        foot = tk.Frame(self, bg=BG)
        foot.pack(fill='x', padx=14, pady=12)
        self.ring_badge = ringview.Badge(foot, lambda: self.tabs.select(self.ring_tab), BG, (SERIF, SANS))
        self.ring_badge.pack(side='left', padx=(0, 10))
        # Packed from the right, the main button first, so a long status text gives way and never the buttons
        GoldButton(foot, '⚔  BEGIN ADVENTURE', self.play, big=True).pack(side='right', padx=(10, 0))
        GoldButton(foot, 'Save', self.save).pack(side='right', padx=4)
        if paths.is_release():
            GoldButton(foot, 'Set up game', self.set_up).pack(side='right', padx=4)
        else:
            GoldButton(foot, 'Choose game folder', self.pick_folder).pack(side='right', padx=4)
        tk.Label(foot, textvariable=self.status, bg=BG, fg='#cfe3c8', anchor='w', justify='left', wraplength=190,
                 font=(SANS, 9)).pack(side='left', fill='x', expand=True)

    # ---- screen tab behaviour -------------------------------------------------------------------------------------
    def aspect_changed(self):
        shape = self.aspect_var.get()
        if shape == 'custom':
            self.res_box.config(values=[])
            return
        sizes = opt.RESOLUTIONS[shape]
        self.res_box.config(values=sizes)
        if self.res_var.get() not in sizes:
            self.res_var.set(sizes[min(2, len(sizes) - 1)] if shape == '16:9' else sizes[0])

    def res_changed(self):
        self.aspect_var.set(opt.aspect_of(self.res_var.get()))

    # ---- loading and saving ----------------------------------------------------------------------------------------
    def load(self, game_dir):
        self.game_dir = Path(game_dir) if game_dir else None
        if self.game_dir:
            # A onefile exe unpacks ringfit.ini.example into sys._MEIPASS; from source it is in the repository root.
            self.ini = settings.Ini.load(self.game_dir, example_dirs=(getattr(sys, '_MEIPASS', paths.root()),))
        else:
            self.ini = None      # the controls show the game's defaults until a folder is chosen
        source = self.ini or settings.Ini('', '')
        for key, (kind, var, extra, default) in self.vars.items():
            value = source.get(key)
            if kind == 'bool':
                var.set((value if value is not None else str(int(default))).strip() not in ('0', 'false', 'off', 'no'))
            elif kind == 'num':
                try:
                    var.set(float(value) if value is not None else float(default))
                except ValueError:
                    var.set(float(default))
            else:
                mapping = extra
                raw = value if value is not None else default
                if isinstance(mapping, dict):
                    var.set(mapping.get(raw.lower(), mapping[default]))
                else:
                    var.set(raw if raw in mapping else default)
        res = source.get('output_res') or '1920x1080'
        self.res_var.set(res)
        self.aspect_var.set(opt.aspect_of(res))
        self.res_box.config(values=opt.RESOLUTIONS.get(self.aspect_var.get(), []))
        for name, _ in opt.BINDABLE:
            self.show_bind(name, source.get('bind_' + name))
        self.status.set(f'Game: {self.game_dir}' if self.game_dir else
                        'Set the game up with your own copy to begin.' if paths.is_release() else
                        f'{settings.GAME_EXE} not found: choose the game folder.')

    def collect(self):
        """Write every control into the Ini; returns an error text, or None."""
        res = opt.parse_resolution(self.res_var.get())
        if not res:
            return (f'Resolution must be WxH between {opt.MIN_RES[0]}x{opt.MIN_RES[1]} and '
                    f'{opt.MAX_RES[0]}x{opt.MAX_RES[1]}.')
        size = f'{res[0]}x{res[1]}'
        self.ini.set('output_res', size)
        self.ini.set('window_size', size)
        # The game draws at output_res only with this patch switched on (runtime/resolution.c res_init_ringfit)
        self.ini.set('patch_output', int(size != opt.GAME_RES))
        for key, (kind, var, extra, default) in self.vars.items():
            if kind == 'bool':
                self.ini.set(key, int(var.get()))
            elif kind == 'num':
                num = var.get()
                self.ini.set(key, f'{num:.0f}' if extra[1] > 10 else f'{num:.2f}'.rstrip('0').rstrip('.'))
            else:
                text = var.get()
                if isinstance(extra, dict):
                    text = next((k for k, v in extra.items() if v == text), default)
                self.ini.set(key, text)
        return None

    def save(self):
        if not self.ini:
            messagebox.showinfo(TITLE, self.no_game_text())
            return False
        error = self.collect()
        if error:
            messagebox.showwarning(TITLE, error)
            return False
        try:
            self.ini.save()
        except OSError as e:
            messagebox.showerror(TITLE, f'Could not write {self.ini.path}:\n{e}')
            return False
        self.status.set(f'Saved {self.ini.path.name}')
        return True

    @staticmethod
    def no_game_text():
        return 'Set up the game first.' if paths.is_release() else 'Choose the game folder first.'

    def set_up(self):
        """The setup window. The monitor stops meanwhile: Windows cannot replace a ringfit.exe that runs."""
        self.monitor.stop()
        have = paths.is_release() and (paths.game_dir() / 'romfs' / 'index.json').is_file()

        def done():
            self.load(paths.game_dir())
            self.watching = None
            self.status.set('The game is ready. Begin your adventure!')

        win = SetupWindow(self, have, done, (PANEL,))
        win.geometry(f'+{self.winfo_rootx() + 40}+{self.winfo_rooty() + 140}')
        win.bind('<Destroy>', lambda e: setattr(self, 'watching', None) if e.widget is win else None)
        win.grab_set()

    def play(self):
        if paths.is_release() and not self.game_dir:
            return self.set_up()
        if not self.save():
            return
        exe = self.game_dir / settings.GAME_EXE
        if not exe.is_file():
            messagebox.showerror(TITLE, f'{exe} not found.')
            return
        self.monitor.stop()     # before the game starts: only one program can hold a Joy-Con
        subprocess.Popen([str(exe)], cwd=str(self.game_dir))
        self.destroy()

    def pick_folder(self):
        chosen = filedialog.askdirectory(title=f'Folder with {settings.GAME_EXE}')
        if not chosen:
            return
        if not (Path(chosen) / settings.GAME_EXE).is_file():
            messagebox.showwarning(TITLE, f'No {settings.GAME_EXE} in that folder.')
            return
        self.load(chosen)

    # ---- key bindings ----------------------------------------------------------------------------------------------
    def capture(self, name, label):
        if not self.ini:
            messagebox.showinfo(TITLE, self.no_game_text())
            return
        win = tk.Toplevel(self, bg=PANEL)
        win.title(label)
        win.transient(self)
        win.resizable(False, False)
        ttk.Label(win, text=f'Press a key or mouse button for\n{label}', justify='center',
                  font=(SERIF, 13, 'bold'), padding=30).pack()
        ttk.Label(win, text='Esc cancels. F1, F8, F10 and F11 belong to the game.', style='Hint.TLabel').pack(
            pady=(0, 18))
        win.update_idletasks()
        win.geometry(f'+{self.winfo_rootx() + 160}+{self.winfo_rooty() + 220}')
        win.grab_set()
        win.focus_force()

        def done(key):
            win.destroy()
            if key:
                self.bind_key(name, key)

        def on_key(event):
            if event.keysym == 'Escape':
                return done(None)
            key = opt.key_name(event.keysym)
            if key is None:
                return None
            return done(key)

        win.bind('<KeyPress>', on_key)
        win.bind('<Button>', lambda e: done(opt.MOUSE_BUTTONS.get(e.num)))

    def bind_key(self, name, key):
        self.write_bind(name, [key], opt.split_bind(name, self.ini.get('bind_' + name))[1])

    def bind_pad(self, name):
        chosen = self.bind_pads[name].get()
        if not self.ini:
            self.show_bind(name, None)
            messagebox.showinfo(TITLE, self.no_game_text())
            return
        pad = next(k for k, v in opt.PAD_INPUTS.items() if v == chosen)
        pads = {'default': None, 'none': []}.get(pad, [pad])
        self.write_bind(name, opt.split_bind(name, self.ini.get('bind_' + name))[0], pads)

    def write_bind(self, name, keys, pads):
        line = opt.join_bind(name, keys, pads)
        if line is None:
            self.ini.unset('bind_' + name)
        else:
            self.ini.set('bind_' + name, line)
        self.show_bind(name, line)

    def show_bind(self, name, line):
        self.bind_labels[name].config(text=opt.describe_keys(name, line))
        self.bind_pads[name].set(opt.describe_pads(name, line))

    def reset_bind(self, name):
        if self.ini:
            self.ini.unset('bind_' + name)
            self.show_bind(name, None)

    def reset_all_binds(self):
        for name, _ in opt.BINDABLE:
            self.reset_bind(name)


def first_game_dir(hint=None):
    """The game folder to open with, or None when Start has to set the game up first. In a release that is the folder the
    setup built, and only when this release built it: an updated AppImage finds the last release's game in the same data
    folder, and starting that one would leave every fix of the update out."""
    if hint or not paths.is_release():
        return settings.find_game_dir(hint, paths.root())
    game = paths.game_dir()
    return game if prepare.built(game, paths.release()) else None


def main(argv=None):
    ap = argparse.ArgumentParser(description=TITLE)
    ap.add_argument('--game', help=f'folder with {settings.GAME_EXE} (default: the one the setup built, the launcher\'s '
                                   'own folder, or the newest build/<version>)')
    ap.add_argument('--selftest', action='store_true', help='open the window, build every tab and close')
    args = ap.parse_args(argv)
    app = Launcher(first_game_dir(args.game))
    if args.selftest:
        app.update()
        for i in range(len(app.tabs.tabs())):
            app.tabs.select(i)
            app.update()
        app.close()
        print('launcher selftest ok')
        return 0
    app.mainloop()
    return 0
