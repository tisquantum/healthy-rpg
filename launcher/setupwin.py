"""The launcher's setup window: choose your copy of the game, watch it being built.

The work is done by a second process, `--prepare` of start.py, the same command RecompLauncher runs; this window only
passes the chosen files on and shows the lines that come back.
"""
import os
import queue
import subprocess
import sys
import threading
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

from . import paths

FILES = [   # option, label, hint, file types
    ('game', 'Your game', '.nup, or .xci / .nsp with the files below',
     [('Game file', '*.nup *.xci *.nsp *.xcz *.nsz'), ('All files', '*')]),
    ('update', '1.2.0 update', 'Not needed for a .nup', [('Update', '*.nsp *.nsz *.xci *.xcz'), ('All files', '*')]),
    ('prod-keys', 'prod.keys', 'Not needed for a .nup', [('Keys', '*.keys'), ('All files', '*')]),
    ('title-keys', 'title.keys', 'Only when the setup asks for it', [('Keys', '*.keys'), ('All files', '*')]),
]


def command(files):
    """The --prepare command for {option: path}; a file that was not chosen gives no argument."""
    return [sys.executable, '-m', 'launcher', '--prepare', *(f'--{k}={v}' for k, v in files.items() if v)]


def read_line(line):
    """('progress', fraction, text), ('error', input id or None, text) or ('text', None, line) for a --prepare line."""
    word, _, rest = line.strip().partition(' ')
    first, _, text = rest.partition(' ')
    if word == 'progress':
        try:
            return 'progress', float(first), text
        except ValueError:
            pass
    if word == 'wrong-input':
        return 'error', first, text
    return 'text', None, line.strip()


def stop(process):
    """End the setup and the compiler it started."""
    if process.poll() is not None:
        return
    if os.name == 'nt':
        subprocess.run(['taskkill', '/PID', str(process.pid), '/T', '/F'], capture_output=True,
                       creationflags=subprocess.CREATE_NO_WINDOW)
    else:
        process.terminate()   # prepare.py ends its tools on SIGTERM
    try:
        process.wait(10)
    except subprocess.TimeoutExpired:
        process.kill()


class SetupWindow(tk.Toplevel):
    def __init__(self, master, have_game, on_done, colours):
        """have_game: the game data of an earlier setup is there, so no file is needed. on_done() after a good build."""
        super().__init__(master, bg=colours[0])
        self.on_done, self.process, self.lines, self.last = on_done, None, queue.Queue(), ''
        self.title('Set up the game')
        self.transient(master)
        self.resizable(False, False)
        body = ttk.Frame(self, padding=20)
        body.pack(fill='both', expand=True)
        ttk.Label(body, text='Build the game from your own copy', style='Head.TLabel').grid(
            row=0, column=0, columnspan=4, sticky='w')
        text = ('This release was updated. Your game data is still here, so just press Start.' if have_game else
                'Choose your dump of Ring Fit Adventure 1.2.0. It is read once and stays where it is. The build needs '
                'about 5 GB of free space and takes a few minutes.')
        ttk.Label(body, text=text, wraplength=560, justify='left').grid(row=1, column=0, columnspan=4, sticky='w', pady=8)
        self.vars, self.widgets = {}, []
        for i, (option, label, hint, types) in enumerate(() if have_game else FILES):
            var = self.vars[option] = tk.StringVar()
            ttk.Label(body, text=label).grid(row=2 + i, column=0, sticky='w', pady=4, padx=(0, 10))
            entry = ttk.Entry(body, textvariable=var, width=44)
            entry.grid(row=2 + i, column=1)
            button = ttk.Button(body, text='Browse', style='Key.TButton',
                                command=lambda v=var, lb=label, t=types: self.browse(v, lb, t))
            button.grid(row=2 + i, column=2, padx=6)
            ttk.Label(body, text=hint, style='Hint.TLabel').grid(row=2 + i, column=3, sticky='w')
            self.widgets += [entry, button]
        self.bar = ttk.Progressbar(body, length=560, maximum=1.0)
        self.bar.grid(row=8, column=0, columnspan=4, sticky='we', pady=(16, 4))
        self.message = tk.StringVar()
        ttk.Label(body, textvariable=self.message, wraplength=620, justify='left').grid(
            row=9, column=0, columnspan=4, sticky='w')
        foot = ttk.Frame(body)
        foot.grid(row=10, column=0, columnspan=4, sticky='e', pady=(14, 0))
        self.start_button = ttk.Button(foot, text='Start', style='Key.TButton', command=self.start)
        self.start_button.pack(side='left', padx=6)
        self.close_button = ttk.Button(foot, text='Close', style='Key.TButton', command=self.close)
        self.close_button.pack(side='left')
        self.need_file = not have_game
        self.protocol('WM_DELETE_WINDOW', self.close)

    def browse(self, var, label, types):
        chosen = filedialog.askopenfilename(parent=self, title=label, filetypes=types)
        if chosen:
            var.set(chosen)

    def start(self):
        files = {k: v.get().strip() for k, v in self.vars.items()}
        if self.need_file and not files['game']:
            self.message.set('Choose your game first.')
            return
        env = dict(os.environ, PYTHONDONTWRITEBYTECODE='1')
        flags = subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0
        try:
            self.process = subprocess.Popen(command(files), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env,
                                            cwd=paths.root(), text=True, encoding='utf-8', errors='replace',
                                            creationflags=flags)
        except OSError as e:
            self.message.set(str(e))
            return
        for w in (*self.widgets, self.start_button):
            w.state(['disabled'])
        self.close_button.config(text='Cancel')
        self.message.set('Starting')
        threading.Thread(target=self.read, args=(self.process,), daemon=True).start()
        self.poll()

    def read(self, process):
        for line in process.stdout:
            self.lines.put(line)
        self.lines.put(process.wait())

    def poll(self):
        while True:
            try:
                item = self.lines.get_nowait()
            except queue.Empty:
                break
            if isinstance(item, int):
                self.finished(item)
                return
            kind, value, text = read_line(item)
            if kind == 'progress':
                self.bar['value'] = value
            if text:
                self.last = text
                self.message.set(text)
        self.after(100, self.poll)

    def finished(self, code):
        self.process = None
        for w in (*self.widgets, self.start_button):
            w.state(['!disabled'])
        self.close_button.config(text='Close')
        if code == 0:
            self.destroy()
            self.on_done()
        else:
            self.bar['value'] = 0
            self.message.set(self.last or f'The setup stopped (code {code}).')

    def close(self):
        if self.process:
            if not messagebox.askyesno('Set up the game', 'Stop the setup? It continues from here next time.', parent=self):
                return
            stop(self.process)
        self.destroy()
