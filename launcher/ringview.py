"""The live picture of the Joy-Cons and the Ring-Con on the launcher's Ring-Con tab.

What it shows comes from ringfit.exe --joycon-status (runtime/joycon.c joycon_status_main): the game's own code finds
and reads the controllers, so what is green here is what the game gets. Monitor runs that process and keeps its last
line; RingView draws it. The process ends when its stdin closes, which happens on stop() and also when the launcher
goes away, so it never holds the Joy-Cons while the game runs.
"""
import math
import os
import subprocess
import threading
import time
import tkinter as tk
from dataclasses import dataclass
from tkinter import font as tkfont

SIDES = ('none', 'busy', 'connecting', 'ready')
RINGS = ('none', 'absent', 'on')
BUTTON_NAMES = ('A', 'B', 'X', 'Y', 'Stick', 'Stick', 'L', 'R', 'ZL', 'ZR', '+', '-', 'Left', 'Up', 'Right', 'Down')


@dataclass(frozen=True)
class Status:
    """One line of --joycon-status. source: live, off (the setting), or why there is nothing to show: no_game, failed."""
    source: str = 'live'
    left: str = 'none'
    right: str = 'none'
    ring: str = 'none'
    flex: float = 0.0     # -1 a full pull to 1 a full squeeze
    tilt: float = 0.0     # degrees, clockwise as the player sees the ring
    buttons: tuple = ()   # the names of the buttons held

    @property
    def ring_ready(self):
        return self.right == 'ready' and self.ring == 'on'


def parse(line):
    """The Status of one output line, or None for a line that is not one (or is cut)."""
    words = line.split()
    if words[:2] == ['joycon', 'off']:
        return Status(source='off')
    if words[:1] != ['joycon']:
        return None
    f = dict(w.split('=', 1) for w in words[1:] if '=' in w)
    try:
        held = int(f['lbuttons'], 16) | int(f['rbuttons'], 16)
        flex, tilt = float(f['flex']), float(f['tilt'])
        if f['left'] not in SIDES or f['right'] not in SIDES or f['ring'] not in RINGS:
            return None
    except (KeyError, ValueError):
        return None
    if not (math.isfinite(flex) and math.isfinite(tilt)):
        return None
    names = tuple(dict.fromkeys(n for i, n in enumerate(BUTTON_NAMES) if held >> i & 1))
    return Status('live', f['left'], f['right'], f['ring'], max(-1.0, min(1.0, flex)), tilt, names)


def advice(s):
    """[(name, state, text)] for the right Joy-Con, the ring and the leg strap; state: on, wait, off."""
    if s.source == 'no_game':
        return [('Controllers', 'off', 'Set the game up first: it is what reads the Joy-Cons.')]
    if s.source == 'off':
        return [('Controllers', 'off', '"Read Joy-Cons directly" is off, so there is nothing to show.')]
    if s.source == 'failed':
        return [('Controllers', 'off', 'This build of the game cannot show them. Build it again to see them here.')]
    joycon = {'ready': ('on', 'Connected'), 'connecting': ('wait', 'Connecting...'),
              'busy': ('wait', 'Paired, but another program holds it. Close Steam or BetterJoy.')}
    pair = 'Not found. Pair it in the Bluetooth settings: hold the small button on its rail.'
    right = joycon.get(s.right, ('off', pair))
    left = joycon.get(s.left, ('off', pair))
    if s.right != 'ready':
        ring = ('off', 'Waits for the right Joy-Con')
    elif s.ring == 'on':
        ring = ('on', 'Connected. Squeeze or pull it to try it.')
    else:
        ring = ('wait', 'Not on the rail. Slide the right Joy-Con into it until it clicks.')
    return [('Right Joy-Con', *right), ('Ring-Con', *ring), ('Leg Strap (left Joy-Con)', *left)]


class Monitor:
    """Runs `<exe> --joycon-status` and keeps its latest Status."""

    def __init__(self):
        self.process, self.status = None, Status(source='no_game')

    def start(self, exe, env=None):
        """env: the RFA_* settings to try, over the ones saved in ringfit.ini."""
        self.stop()
        if not exe or not os.path.isfile(exe):
            self.status = Status(source='no_game')
            return
        flags = subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0
        try:
            process = subprocess.Popen([str(exe), '--joycon-status'], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                       stderr=subprocess.DEVNULL, cwd=os.path.dirname(exe), creationflags=flags,
                                       env=dict(os.environ, **(env or {})), text=True, encoding='utf-8', errors='replace')
        except OSError:
            self.status = Status(source='failed')
            return
        self.process, self.status = process, Status()
        threading.Thread(target=self.read, args=(process,), daemon=True).start()

    def read(self, process):
        seen = False
        for line in process.stdout:
            status = parse(line)
            if status and process is self.process:
                self.status, seen = status, True
        # An older ringfit.exe does not know the option: it prints its usage and ends
        if process is self.process and not (seen and self.status.source == 'off'):
            self.status = Status(source='failed')

    def stop(self):
        process, self.process = self.process, None
        if not process:
            return
        try:
            process.stdin.close()
        except OSError:
            pass
        try:
            process.wait(2)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


BACK, INK, MUTED = '#e9f1e4', '#3b2c18', '#7a6a4c'
RING, RING_HI, RING_LO, GRIP, GRIP_HI = '#e3a82a', '#ffd97a', '#a8741a', '#5aa845', '#9bd884'
RED, BLUE, OFF, OFF_LINE = '#f0584a', '#2aa7d8', '#d3dacb', '#a9b5a0'
LAMP = {'on': '#3f9b3a', 'wait': '#e0a020', 'off': '#b5b5a6'}


class RingView(tk.Canvas):
    """The ring with the right Joy-Con in it and the leg strap with the left one. What is not connected is a grey
    outline; the ring bends and turns with the real one."""
    WIDTH, HEIGHT = 700, 250

    def __init__(self, master, fonts=('Georgia', 'Segoe UI')):
        super().__init__(master, width=self.WIDTH, height=self.HEIGHT, bg=BACK, highlightthickness=1,
                         highlightbackground='#cfc39c', bd=0)
        self.name_font = tkfont.Font(family=fonts[0], size=11, weight='bold')
        self.text_font = tkfont.Font(family=fonts[1], size=9)
        self.shown, self.flex, self.tilt = None, 0.0, 0.0

    def show(self, status):
        """Draw status; the ring moves half of the way to its reading each time, which smooths the 20 Hz lines."""
        flex, tilt = (status.flex, status.tilt) if status.ring_ready else (0.0, 0.0)
        tilt = (tilt - self.tilt + 180) % 360 - 180   # the short way round
        self.flex += (flex - self.flex) / 2
        self.tilt += tilt / 2
        frame = (status, round(self.flex, 2), round(self.tilt))
        if frame != self.shown:
            self.shown = frame
            self.draw(status)

    def draw(self, s):
        self.delete('all')
        self.ring(150, 138, s)
        self.strap(330, 138, s.left)
        self.words(430, s)

    # ---- drawing

    def shape(self, cx, cy, points, angle, **kw):
        a = math.radians(angle)
        turned = [(cx + x * math.cos(a) - y * math.sin(a), cy + x * math.sin(a) + y * math.cos(a)) for x, y in points]
        return self.create_polygon([c for p in turned for c in p], **kw)

    @staticmethod
    def band(rx, ry, width, start=0.0, end=360.0, steps=60):
        """A closed outline along an ellipse from start to end degrees, width thick."""
        def edge(grow, angles):
            return [((rx + grow) * math.cos(a), (ry + grow) * math.sin(a)) for a in angles]
        angles = [math.radians(start + (end - start) * i / steps) for i in range(steps + 1)]
        return edge(width / 2, angles) + edge(-width / 2, angles[::-1])

    @staticmethod
    def pill(w, h, dx=0.0, dy=0.0):
        """A rounded upright rectangle around (dx, dy)."""
        r = min(w, h) * 0.45
        out = []
        for qx, qy, first in ((1, -1, -90), (1, 1, 0), (-1, 1, 90), (-1, -1, 180)):
            for i in range(7):
                a = math.radians(first + 15 * i)
                out.append((dx + qx * (w / 2 - r) + r * math.cos(a), dy + qy * (h / 2 - r) + r * math.sin(a)))
        return out

    def joycon(self, cx, cy, dy, angle, state, colour, stick_high):
        on = state == 'ready'
        look = dict(fill=colour, outline='#5b2620' if colour == RED else '#14506a', width=2) if on else \
            dict(fill=OFF, outline=LAMP['wait'] if state != 'none' else OFF_LINE, width=2, dash=(4, 3))
        self.shape(cx, cy, self.pill(30, 70, 0, dy), angle, **look)
        dark = '#33302c' if on else OFF_LINE
        self.shape(cx, cy, self.pill(14, 14, 0, dy + (-14 if stick_high else 10)), angle, fill=dark)
        for x, y in ((0, -6), (6, 0), (0, 6), (-6, 0)):
            self.shape(cx, cy, self.pill(5, 5, x, dy + (12 if stick_high else -16) + y), angle, fill=dark)

    def ring(self, cx, cy, s):
        on = s.ring_ready
        # Squeezed, its sides come together and it grows taller; pulled, it goes wide and flat.
        rx, ry, angle = 72 * (1 - 0.20 * self.flex), 72 * (1 + 0.13 * self.flex), self.tilt
        if on:
            self.shape(cx, cy + 4, self.band(rx, ry, 20), angle, fill='#c9d4bf')
            self.shape(cx, cy, self.band(rx, ry, 18), angle, fill=RING, outline=RING_LO, width=2)
            self.shape(cx, cy, self.band(rx + 3, ry + 3, 3, 200, 340), angle, fill=RING_HI)
        else:
            self.shape(cx, cy, self.band(rx, ry, 18), angle, fill=OFF, outline=OFF_LINE, width=2)
        for start in (-32, 148):
            self.shape(cx, cy, self.band(rx, ry, 27, start, start + 64, 20), angle,
                       fill=GRIP if on else OFF, outline='#2f6f3a' if on else OFF_LINE, width=2)
            if on:
                self.shape(cx, cy, self.band(rx + 7, ry + 7, 4, start + 8, start + 56, 16), angle, fill=GRIP_HI)
        self.joycon(cx, cy, -ry - 14, angle, s.right, RED, stick_high=False)
        if on:
            word = 'SQUEEZE' if self.flex > 0.12 else 'PULL' if self.flex < -0.12 else 'READY'
            self.create_text(cx, cy - 6, text=word, font=self.name_font, fill=INK)
            w = 34
            self.create_rectangle(cx - w, cy + 10, cx + w, cy + 18, fill='#d9e3d0', outline='')
            end = cx + w * self.flex
            self.create_rectangle(min(cx, end), cy + 10, max(cx, end), cy + 18, fill=GRIP, outline='')
            self.create_line(cx, cy + 7, cx, cy + 21, fill=INK)

    def strap(self, cx, cy, state):
        on = state == 'ready'
        self.shape(cx, cy, self.pill(74, 44), 0, fill='#4b5a68' if on else OFF, outline='#2d3843' if on else OFF_LINE,
                   width=2)
        self.shape(cx, cy, self.pill(44, 84), 0, fill='#5d6f80' if on else '#dde3d6',
                   outline='#2d3843' if on else OFF_LINE, width=2)
        self.joycon(cx, cy, 0, 0, state, BLUE, stick_high=True)

    def words(self, x, s):
        rows = advice(s)
        y = 34 if len(rows) > 1 else 100
        for name, state, text in rows:
            self.create_oval(x, y - 6, x + 12, y + 6, fill=LAMP[state], outline='')
            self.create_text(x + 20, y, text=name, anchor='w', font=self.name_font, fill=INK)
            self.create_text(x + 20, y + 11, text=text, anchor='nw', font=self.text_font, fill=MUTED,
                             width=self.WIDTH - x - 30)
            y += 64
        if s.source == 'live' and s.buttons:
            self.create_text(x, self.HEIGHT - 18, text='Pressed: ' + ', '.join(s.buttons[:6]), anchor='w',
                             font=self.text_font, fill=INK)


class Badge(tk.Canvas):
    """The small lamp row at the window's foot, on every tab: right Joy-Con, ring, left Joy-Con. A click opens the tab."""

    def __init__(self, master, command, back, fonts):
        super().__init__(master, width=128, height=44, bg=back, highlightthickness=0, bd=0, cursor='hand2')
        self.text_font = tkfont.Font(family=fonts[1], size=8)
        self.shown = None
        self.bind('<ButtonRelease-1>', lambda e: command())

    def show(self, s):
        rows = advice(s)
        states = [r[1] for r in rows] if len(rows) == 3 else ['off'] * 3
        if states == self.shown:
            return
        self.shown = states
        self.delete('all')
        self.create_rectangle(10, 4, 22, 28, fill=RED if states[0] == 'on' else '#3a5a4c', outline='')
        self.create_oval(48, 4, 72, 28, outline=RING if states[1] == 'on' else '#3a5a4c', width=5)
        self.create_rectangle(98, 4, 110, 28, fill=BLUE if states[2] == 'on' else '#3a5a4c', outline='')
        for x, text, state in ((16, 'Right', states[0]), (60, 'Ring', states[1]), (104, 'Leg', states[2])):
            self.create_text(x, 37, text=text, font=self.text_font, fill='#ffffff' if state == 'on' else '#8fb09c')


def wait_for(monitor, seconds, done=lambda s: s.source != 'live'):
    """Poll monitor until done(status) or the time is up; the last Status. For tests and --selftest."""
    end = time.monotonic() + seconds
    while time.monotonic() < end and not done(monitor.status):
        time.sleep(0.02)
    return monitor.status
