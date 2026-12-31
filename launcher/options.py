"""What the launcher offers: the choices behind each control, in the terms docs/settings.md and ringfit.ini.example use."""

# output_res: the sizes the installer prepares a HUD layout for (ringfit.ini.example, "Game resolution"), by shape.
# Any 16:9 size works without a layout; another shape the installer has no layout for is drawn as the largest 16:9
# size that fits and the present adds bars.
RESOLUTIONS = {
    '16:9': ['1280x720', '1600x900', '1920x1080', '2560x1440', '3840x2160'],
    '16:10': ['1280x800', '1680x1050', '1920x1200', '2560x1600'],
    '21:9': ['2560x1080', '3440x1440', '3840x1600', '5120x2160'],
    '32:9': ['3840x1080', '5120x1440'],
    '3:2': ['1920x1280', '2160x1440', '2256x1504', '2880x1920', '3000x2000'],
}
ASPECTS = list(RESOLUTIONS)
GAME_RES = '1920x1080'      # the console's docked size, the game's own
MIN_RES = (1280, 720)       # output_res limits (ringfit.ini.example)
MAX_RES = (7680, 4320)

FPS_LIMITS = ['30', '40', '45', '60', '90', '120', '144', '165', 'display']   # runtime/cfg.c FPS_LIMIT choices
PRESENT_MODES = {'mailbox': 'Mailbox (smooth, low delay)', 'fifo': 'V-Sync', 'immediate': 'Uncapped (may tear)'}
RENDER_SCALES = ['game', '50', '75', '100', '150', '200']
PICTURE_SHAPES = {'fit': 'Keep shape (black bars)', 'stretch': 'Stretch to window'}
MOVIE_SHAPES = {'keep': 'Keep shape (black bars)', 'stretch': 'Stretch to screen'}
HUD_WIDTHS = {'full': 'Edge to edge', '21:9': 'Centered 21:9', '16:9': 'Centered 16:9'}

PAD_LAYOUTS = {'auto': 'Automatic', 'nintendo': 'Nintendo (by position)', 'xbox': 'Xbox (by label)'}
PROMPTS = {'nintendo': 'Nintendo', 'xbox': 'Xbox', 'playstation': 'PlayStation', 'pc': 'Keyboard and mouse'}
MOUSE_MODES = {'direct': 'Direct (raw motion)', 'stick': 'Right-stick emulation'}

# The Switch buttons and stick directions a bind_<name> line remaps (docs/controls.md, "Remapping").
BINDABLE = [
    ('a', 'A'), ('b', 'B'), ('x', 'X'), ('y', 'Y'), ('l', 'L (sprint)'), ('r', 'R'), ('zl', 'ZL (pull)'), ('zr', 'ZR (squeeze)'),
    ('plus', 'Plus'), ('minus', 'Minus'), ('up', 'D-pad up'), ('down', 'D-pad down'), ('left', 'D-pad left'),
    ('right', 'D-pad right'), ('lclick', 'L3 (squat)'), ('rclick', 'R3 (centre ring)'),
    ('lstick_up', 'Up, jog'), ('lstick_down', 'Down'), ('lstick_left', 'Left'),
    ('lstick_right', 'Right'), ('rstick_up', 'Raise ring'), ('rstick_down', 'Lower ring'),
    ('rstick_left', 'Turn ring left'), ('rstick_right', 'Turn ring right'), ('shake', 'Shake right stick'),
]
# Their default keys (runtime/input_map.c DEFAULT_KEYS), written out when only the controller's side changes.
DEFAULT_KEYS = {
    'a': 'e', 'b': 'lshift', 'x': 'space', 'y': 'mouse_l, t', 'l': 'q', 'r': 'r', 'zl': 'mouse_r, z', 'zr': 'f, x',
    'plus': 'tab', 'minus': 'm', 'up': '2', 'down': '4', 'left': '1', 'right': '3', 'lclick': 'lctrl', 'rclick': 'c',
    'lstick_up': 'w', 'lstick_down': 's', 'lstick_left': 'a', 'lstick_right': 'd', 'rstick_up': 'up',
    'rstick_down': 'down', 'rstick_left': 'left', 'rstick_right': 'right', 'shake': 'g',
}
# The controller inputs an action can have: the pad: name of a bind_ line -> what the launcher calls it.
PAD_INPUTS = {
    'default': 'Default', 'none': 'None', 'south': 'Bottom button (A)', 'east': 'Right button (B)',
    'west': 'Left button (X)', 'north': 'Top button (Y)', 'l': 'Left bumper', 'r': 'Right bumper', 'zl': 'Left trigger',
    'zr': 'Right trigger', 'start': 'Start', 'back': 'Back', 'lstick': 'Left stick click', 'rstick': 'Right stick click',
    'dpad_up': 'D-pad up', 'dpad_down': 'D-pad down', 'dpad_left': 'D-pad left', 'dpad_right': 'D-pad right',
    'lstick_up': 'Left stick up', 'lstick_down': 'Left stick down', 'lstick_left': 'Left stick left',
    'lstick_right': 'Left stick right', 'rstick_up': 'Right stick up', 'rstick_down': 'Right stick down',
    'rstick_left': 'Right stick left', 'rstick_right': 'Right stick right', 'lpaddle1': 'Left back button',
    'rpaddle1': 'Right back button', 'lpaddle2': 'Left back button 2', 'rpaddle2': 'Right back button 2',
    'touchpad': 'Touchpad click',
}

# Tk keysym -> the key name of a bind_ entry. Letters, digits and F2-F7, F9, F12 map by lower-casing; F1, F8, F10, F11
# and Esc stay with the game's menu, flight recorder and window and cannot be bound.
_KEYSYMS = {
    'space': 'space', 'Tab': 'tab', 'Return': 'enter', 'BackSpace': 'backspace', 'Shift_L': 'lshift',
    'Shift_R': 'rshift', 'Control_L': 'lctrl', 'Control_R': 'rctrl', 'Alt_L': 'lalt', 'Caps_Lock': 'capslock',
    'Insert': 'insert', 'Delete': 'delete', 'Home': 'home', 'End': 'end', 'Prior': 'pageup', 'Next': 'pagedown',
    'Up': 'up', 'Down': 'down', 'Left': 'left', 'Right': 'right', 'KP_Add': 'num_add', 'KP_Subtract': 'num_sub',
    'KP_Multiply': 'num_mul', 'KP_Divide': 'num_div', 'KP_Decimal': 'num_decimal', 'minus': 'minus',
    'equal': 'equals', 'bracketleft': 'lbracket', 'bracketright': 'rbracket', 'semicolon': 'semicolon',
    'apostrophe': 'apostrophe', 'comma': 'comma', 'period': 'period', 'slash': 'slash', 'backslash': 'backslash',
    'grave': 'grave',
}
_BINDABLE_FKEYS = {'F2', 'F3', 'F4', 'F5', 'F6', 'F7', 'F9', 'F12'}


def key_name(keysym):
    """The bind_ key name for a Tk keysym, or None when the game cannot bind it."""
    if keysym in _KEYSYMS:
        return _KEYSYMS[keysym]
    if len(keysym) == 1 and keysym.isascii() and keysym.isalnum():
        return keysym.lower()
    if keysym in _BINDABLE_FKEYS:
        return keysym.lower()
    if keysym.startswith('KP_') and keysym[3:].isdigit():
        return 'num' + keysym[3:]
    return None


MOUSE_BUTTONS = {1: 'mouse_l', 2: 'mouse_m', 3: 'mouse_r'}


def parse_resolution(text):
    """(w, h) of 'WxH' inside the limits, else None."""
    try:
        w, h = (int(p) for p in text.lower().replace(' ', '').split('x'))
    except ValueError:
        return None
    if MIN_RES[0] <= w <= MAX_RES[0] and MIN_RES[1] <= h <= MAX_RES[1]:
        return w, h
    return None


def aspect_of(text):
    """The shape name of a 'WxH' that RESOLUTIONS lists, else 'custom'."""
    for shape, sizes in RESOLUTIONS.items():
        if text in sizes:
            return shape
    return 'custom'


def _keeps_pad(name):
    """A stick direction's or Shake's line without a pad: entry leaves the controller's input (input_map.c input_map_bind)."""
    return name == 'shake' or '_' in name


def split_bind(name, value):
    """(keys, pads) of a bind_<name> line as the game reads it: lists of names, each None for that part's defaults."""
    if not value or not value.strip():
        return None, None
    keys, pads, bare, key_default, pad_default, pad_said = [], [], False, False, False, False
    for part in (p.strip().lower() for p in value.split(',')):
        kind, colon, rest = part.partition(':')
        rest = rest.strip()
        if kind == 'pad' and colon:
            pad_said = True
            pad_default |= rest == 'default'
            if rest not in ('default', 'none'):
                pads.append(rest)
        elif part == 'key:default':
            key_default = True
        elif part and part != 'none':
            bare |= not colon
            keys.append(rest if colon else part)
    if not pad_said and (bare or _keeps_pad(name)):
        pad_default = True
    if key_default:
        keys = DEFAULT_KEYS[name].split(', ') + keys if keys else None
    if pad_default:
        pads = ['default'] + pads if pads else None
    return keys, pads


def join_bind(name, keys, pads):
    """The bind_<name> line for split_bind's parts, or None when both are the defaults. Keys go in as bare names, the
    form RecompLauncher reads."""
    if keys is None and pads is None:
        return None
    parts = DEFAULT_KEYS[name].split(', ') if keys is None else list(keys)
    if pads is None:
        parts += [] if parts else ['pad:default']
    else:
        parts += ['pad:' + p for p in pads] or ['pad:none']
    return ', '.join(parts)


def describe_keys(name, value):
    """A bind_ line's keys for display: 'e' -> 'E'; the defaults -> 'Default'."""
    keys = split_bind(name, value)[0]
    if keys is None:
        return 'Default'
    return ', '.join(k.upper() if len(k) == 1 else k for k in keys) or 'Unbound'


def describe_pads(name, value):
    """A bind_ line's controller inputs for display, in PAD_INPUTS' words."""
    pads = split_bind(name, value)[1]
    if pads is None:
        return PAD_INPUTS['default']
    return ', '.join(PAD_INPUTS.get(p, p) for p in pads) or PAD_INPUTS['none']
