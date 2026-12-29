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
    ('a', 'A'), ('b', 'B'), ('x', 'X'), ('y', 'Y'), ('l', 'L'), ('r', 'R'), ('zl', 'ZL'), ('zr', 'ZR'),
    ('plus', 'Plus'), ('minus', 'Minus'), ('up', 'D-pad up'), ('down', 'D-pad down'), ('left', 'D-pad left'),
    ('right', 'D-pad right'), ('lclick', 'Left stick click'), ('rclick', 'Right stick click'),
    ('lstick_up', 'Move up'), ('lstick_down', 'Move down'), ('lstick_left', 'Move left'),
    ('lstick_right', 'Move right'), ('rstick_up', 'Camera up'), ('rstick_down', 'Camera down'),
    ('rstick_left', 'Camera left'), ('rstick_right', 'Camera right'), ('shake', 'Shake'),
]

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


def describe_bind(value):
    """A bind_ line's keys for display: 'e' or 'key:e, pad:default' -> 'E'; None (no line) -> 'Default'."""
    if not value:
        return 'Default'
    keys = [p.strip().lower().removeprefix('key:') for p in value.split(',')]
    keys = [k for k in keys if ':' not in k and k not in ('none', 'default')]   # a name alone is a key; pad: is not
    keys = [k for k in keys if k]
    if keys:
        return ', '.join(k.upper() if len(k) == 1 else k for k in keys)
    return 'Unbound' if value.strip().lower() == 'none' else 'Custom'
