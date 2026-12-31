# Controls

*Ring Fit Adventure* is played with two Joy-Cons: the right one in the Ring-Con, the left one in the leg strap. The port reads real Joy-Cons and a real Ring-Con over Bluetooth, and answers for whatever is missing from a gamepad, a keyboard and a mouse. Both sources feed one Switch controller, and each half can be real or emulated on its own.

| You have | The Ring-Con and the right Joy-Con | The leg strap and the left Joy-Con |
|---|---|---|
| Both Joy-Cons and the Ring-Con | read from the real ring | read from the real Joy-Con |
| Only the right Joy-Con | real ring | emulated leg strap |
| Only the left Joy-Con | emulated ring | real leg strap |
| A gamepad, keyboard or mouse only | emulated ring, tilted and squeezed from the controls | emulated leg strap, jogging and squatting from the controls |

Settings live in `ringfit.ini` next to `ringfit.exe` (the launcher, [launcher.md](launcher.md), edits them), or as `RFA_*` environment variables, which win over the file. [settings.md](settings.md) has the full list; this page covers the controls.

## Real Joy-Cons and the Ring-Con

Pair each Joy-Con with the PC over Bluetooth (Windows Settings, Bluetooth, then hold the small sync button on the rail until the lights run). `runtime/joycon.c` finds them and reads their own reports (`joycon = 1`, the default). The charging grip over USB is not read, only Bluetooth.

**Right Joy-Con (the Ring-Con's controller, player 1).** Its buttons and stick, its motion sensors (the ring's tilt and aim) and the real ring's squeeze and pull, read through its rail as on the console. Slide it into the Ring-Con before or after starting the game; the log says `joycon: Ring-Con found on the right Joy-Con's rail`. The ring's resting reading is taken when it is found, so leave the ring unflexed for that moment. A right Joy-Con with nothing on its rail is a controller without a ring, and the game asks for the Ring-Con.

**Left Joy-Con (the leg strap's controller).** Its buttons, stick and motion sensors: jogging, squats and the leg poses.

**Rumble.** Both play the game's vibration as their own HD rumble, scaled by `rumble_strength` (130, the default, plays it as the game sends it).

**Heart rate.** When the game measures the pulse, the right Joy-Con's IR camera reads a thumb held on the lens (`ir = 1`, the default; `runtime/ov_irsensor.c`). The Ring-Con pauses while it measures. It is experimental. `ir = 0` tells the game there is no camera, and it skips the measurement.

**Things to know**

- The game tells the two Joy-Cons apart by their side, so the order of pairing does not matter. The log lists each Joy-Con's firmware and calibration as it is set up.
- A Joy-Con works with one program at a time: close BetterJoy, and keep Steam Input off for the Joy-Cons.
- The ring's own calibration is saved on the ring when the game calibrates it (`ringcon_passthrough = 1`, the default). With `0` the port answers the game's ring commands itself and scales the flex into the emulated ring's range.
- A ring that reads the wrong way round: `ringcon_invert = 1` swaps squeeze and pull.
- `joycon = 0` gives the Joy-Cons back to SDL as ordinary gamepads. Then the ring and leg strap are emulated from the gamepad.
- `joycon_log = 1` logs the Joy-Cons' setup and, every 5 seconds, their buttons, stick, motion and the ring's raw reading; `ringcon_log = 1` logs every command the game sends the ring.

| Setting | Default | Effect |
|---|---|---|
| `joycon` | `1` | read Joy-Cons directly |
| `ringcon` | `1` | a ring is on the right Joy-Con's rail; `0` empties it, and the game stops at its Suit-Up Guide |
| `ringcon_invert` | `0` | swap squeeze and pull |
| `ringcon_passthrough` | `1` | carry the game's ring commands to the real ring |
| `ir` | `1` | heart rate through the IR camera |
| `rumble`, `rumble_strength`, `rumble_curve` | `1`, `130`, `0.6` | vibration on or off, its strength in percent and the exponent on the amplitude |

All of them are read at start.

## Emulated Ring-Con and leg strap

Without a real Joy-Con the port answers the game's motion sensors from the controls, so the game's poses, jogging and setup steps see a body. Keyboard keys and gamepad inputs are merged; the stick takes the source with the larger deflection.

| Does | Keyboard and mouse | Gamepad (Nintendo layout) |
|---|---|---|
| Squeeze the ring | F, X | right trigger (ZR) |
| Pull the ring | right mouse button, Z | left trigger (ZL) |
| Tilt the ring: up raises it overhead, down lowers it (face up, also lying flat), left and right turn it up to 60 degrees towards that side | arrow keys, or the mouse | right stick |
| Jog in place (the stride rate follows how far the stick is pushed) | W, or Q for full speed | left stick forward, or L (full speed) |
| Squat, or raise a knee | Left Ctrl | left stick click |
| Move through the menus (the right Joy-Con's stick) | W A S D, or 1 2 3 4 for left, up, right and down | left stick or D-pad |

The position of the stick or the mouse is the position of the ring, without a sensor in between, so nothing drifts and nothing needs calibrating. Letting go of the stick or the arrow keys brings the ring back in front. The mouse leaves it where it was moved: about 800 counts at `mouse_sens = 1` go from the centre to the end, and a right stick click (C), the stick, the arrow keys or releasing the cursor centre it. `mouse_mode` makes no difference here.

A gamepad with a gyro (DualSense, Switch Pro Controller) moves the ring with its right stick too. `ring_gyro = 1` uses its motion instead of the stick.

The setup steps work from the emulation:

- The Attachment Guide waits for a button on each Joy-Con. The controls answer for both.
- "Place the Ring-Con on a flat surface" waits for the ring face up and still for five seconds: hold the right stick or the down arrow all the way down, or move the mouse down and leave it. A thumb's small movements do not restart the wait.
- The leg strap step wants the left Joy-Con upright for 100 frames; the emulated one stands upright until you jog.
- Without a real ring the game still needs a Ring-Con on the rail. `ringcon = 1` (the default) puts the emulated one there.

Mixed setups work: a real Joy-Con replaces its half of the emulation, and the controls keep driving the other half. A real Joy-Con's stick replaces the host's when it is pushed further.

## Switch buttons

The game sees one controller. These are the defaults of the binding tables in `runtime/input_map.c`, which `runtime/input_win.c` translates from Win32 keys and SDL buttons. Keys and mouse buttons count only while the game window is in the foreground.

| Switch | Gamepad (by position, Nintendo layout) | Keyboard and mouse |
|---|---|---|
| Left stick | left stick | W A S D |
| Right stick | right stick | arrow keys, or the mouse |
| A | east | E |
| B | south | Left Shift |
| X | north | Space |
| Y | west | left mouse button, T |
| L | left shoulder | Q |
| R | right shoulder | R |
| ZL | left trigger (over 50%) | right mouse button, Z |
| ZR | right trigger (over 50%) | F, X |
| Left stick click | left stick click | Left Ctrl |
| Right stick click | right stick click | C |
| D-pad left, up, right, down | D-pad | 1 2 3 4 |
| Plus | Start | Tab |
| Minus | Back | M |
| Right stick shaken left and right | shake the right stick | G |

A single right Joy-Con has one stick and no D-pad, so the game moves through its menus with that stick: the host's left stick and D-pad steer it, and the host's right stick tilts the ring instead.

**Button layout.** `pad_layout` (the *Button layout* row on the Controls tab, live) picks which face button is Switch A:

- `nintendo`: by position, as on a Switch (the table above).
- `xbox`: south A, east B, west X, north Y, as an Xbox pad labels them; on a PlayStation pad cross is A, circle B, square X, triangle Y.
- `auto` (default): `nintendo` for a pad whose east button SDL reports labelled A (Switch Pro Controller, Nintendo-layout pads), `xbox` for the others.

The log names the layout in effect (`input: gamepad layout ...`).

## Window keys

| Key | Gamepad | Action |
|---|---|---|
| F1 or Esc | Minus and Plus together | open or close the settings menu; the game gets no input while it is open |
| F10 | L3 + R3 (both stick clicks) | performance overlay: off, frame rate, full panel |
| F11 | | borderless fullscreen on or off, saved to `ringfit.ini` |

The Minus+Plus combination never reaches the game. In the menu the arrow keys, the D-pad or the left stick move, Enter or A selects, Q and E or L and R switch tabs, Esc or B goes back. F1, F8, F10, F11 and Esc cannot be bound to a game button.

## Remapping

The *Controls* tab of the settings menu lists every Switch button, the stick directions the keys drive and the shake key, each with two key cells and a controller cell. Select a cell, press A or Enter, then press the new key, mouse button or controller button; Esc or five seconds without a press cancel, and a controller button cancels a key cell. Delete, Backspace or X clears the selected cell. A key another action has moves to the new one; a controller button swaps with the one it replaces. The launcher's *Key Bindings* tab edits the same lines, with a list for the controller's input.

The tab writes one `ringfit.ini` line per Switch button or stick direction: `bind_<button> = <entry>, <entry>, ...`.

- The button is `A B X Y L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN LCLICK RCLICK`, a stick direction (`LSTICK_LEFT LSTICK_UP LSTICK_RIGHT LSTICK_DOWN` for the left stick, `RSTICK_...` for the right) or `SHAKE`.
- An entry is `pad:<name>` or `key:<name>`.
- Pad names: `south east west north l r zl zr start back lstick rstick dpad_left dpad_up dpad_right dpad_down lpaddle1 rpaddle1 lpaddle2 rpaddle2 touchpad`, and the sticks' directions `lstick_up lstick_down lstick_left lstick_right rstick_up rstick_down rstick_left rstick_right` (`lstick` and `rstick` are the clicks). The paddles are the back buttons of an Xbox Elite, DualSense Edge or Steam Controller; `touchpad` is the touchpad click of a DualSense or DualShock 4.
- Key names: `a` to `z`, `0` to `9`, `f2` to `f7`, `f9`, `f12`, `num0` to `num9`, `space tab enter backspace lshift rshift lctrl rctrl lalt capslock insert delete home end pageup pagedown up down left right`, `num_add num_sub num_mul num_div num_decimal`, `minus equals lbracket rbracket semicolon apostrophe comma period slash backslash grave`, `mouse_l mouse_r mouse_m mouse_x1 mouse_x2`.
- A name alone is a key: `bind_a = e, space`. A line with such an entry keeps the controller's default button unless it names a `pad:` one. RecompLauncher and the launcher's *Key Bindings* tab write this form.
- `key:default` and `pad:default` keep that part's defaults; `pad:none` leaves the controller's part unbound; `none` leaves the button unbound.

A line replaces every default of that button, pad and keyboard, so list the keys you still want or use `key:default` or `pad:default`. Pad names are physical positions, so a line means the same in both layouts. A stick direction takes any controller input: another stick or a trigger moves it as far as it is pressed, a button all the way. A line for a stick direction or `SHAKE` without a `pad:` entry, `none` included, keeps the controller's own input. Names are case-insensitive, and an invalid entry logs one `input: bind ...` line and is skipped. A changed line applies at once.

Remapping the ring's squeeze and pull means remapping ZR and ZL; the jog is L and `LSTICK_UP`, the squat is LCLICK, and the ring's position is the four `RSTICK_` directions. `bind_rstick_up = up, pad:lstick_up` raises the ring with the left stick. The mouse's movement itself cannot be bound to something else.

RecompLauncher binds controller buttons too, except an Xbox controller's A, B, X and Y, which it gives the same names as the keyboard letters, and stick directions: use the Controls tab or the launcher for those.

## Button prompts

`prompts` (the *Button prompts* row on the Controls tab, read at start) picks the controller whose buttons the game's prompts show: `nintendo` (default, the game's own), `xbox`, `playstation` or `pc`. The other styles replace parts of the game's UI archives with images made by `tools/make_romfs_patches.py --prompts <style>` and `tools/button_icons.py`. They come from the TotK port and have not been checked against *Ring Fit Adventure*'s screens, so a prompt can show the wrong button or the game's own. The prompts follow the layout and not the bindings: a remapped button keeps the prompt the game draws for it.

## Gamepads

Input comes from the first SDL3 gamepad. `input = none` disables the keyboard, mouse and controllers (automated runs).

- `motion = 0` turns the gamepad's motion controls off; `rumble = 0` turns vibration off; `rumble_triggers = 1` also drives the impulse triggers of an Xbox pad.
- `stick_deadzone` (0 to 50, default 8) is the dead zone in percent of full deflection; `lstick_deadzone` and `rstick_deadzone` set one stick. Raise it for a stick that drifts; the Controls tab shows each stick's deflection.
- `stick_sens` (0.1 to 3) scales the right stick's camera speed in TotK's camera code; whether it changes anything in *Ring Fit Adventure* is unchecked.
- `gyro_calibration`, `gyro_auto_bias` and the `gyro_bias_*` keys correct a gamepad's gyro drift. The Controls tab's *Calibrate gyro* row measures it over two seconds with the controller lying still ([settings.md](settings.md)).

A gamepad's gyro and accelerometer stand in for a Joy-Con's motion sensors only where the port reads them; the emulated ring and leg strap above are what a gamepad without a real Joy-Con drives.

### Nintendo Switch 2 controllers

Windows does not present the Switch 2 Pro Controller as a gamepad SDL can open (the log says `input: no gamepad`), so it needs a bridge program that wakes it and creates a virtual gamepad. The DS4Windows fork by hbashton ([github.com/hbashton/DS4Windows](https://github.com/hbashton/DS4Windows), tested with release VIIPERRC4.5.1, a pre-release) with the output set to an emulated DualSense gives buttons, rumble, gyro and accelerometer. The log then shows `input: gamepad "DualSense Wireless Controller" (rumble, gyro and accelerometer, ...)` and `input: motion sensors on`. Bridges that output a ViGEm DualShock 4 give buttons and rumble but no motion. Run one bridge at a time; Steam Input can also claim the controller, so close Steam if the bridge does not find it.

### Steam Input and motion

A game Steam starts sees Steam's virtual gamepad in place of the controllers Steam Input reads, and that virtual pad has no gyro or accelerometer. With `motion = 1` the game clears Steam's ignore list before SDL starts (`runtime/input.c`, `steam_reveal`): buttons and sticks still come from the virtual pad, so Steam's remapping applies, and when the virtual pad has no sensors the motion thread opens the real controller behind it for its gyro and accelerometer only. The log then shows `input: motion from "<name>" ..., the controller behind Steam Input's virtual gamepad`. This covers the Steam Controller and the Steam Deck's built-in controls.

Steam switches the controller's gyro off while the game's layout binds nothing to it. The layout needs a gyro binding, for example Gyro Behavior "As Mouse", activated by a button the game does not need. Joy-Cons are read directly by the port, so keep Steam Input off for them.

## Scripted input

`RFA_INPUT_SCRIPT=<file>` replays presses. It is ORed with real input and still applies under `RFA_INPUT=none`. One event per line, `#` starts a comment:

```
<frame> <button> [hold_frames]            # A B X Y L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN LCLICK RCLICK; hold defaults to 4
<frame> LSTICK|RSTICK <x> <y> [hold_frames]   # -32767..32767, up is +y
<frame> MOUSE <dx> <dy>                  # raw mouse counts, once; down is +dy
@<ms> <button> [hold_ms]                  # timed on the world clock
@<ms> LSTICK|RSTICK <x> <y> [hold_ms]
@<ms> MOUSE <dx> <dy>
```

`<frame>` counts 60 Hz ticks of game time since the first frame, so the title menus get the presses at the same game time at any frame limit. `@<ms>` counts milliseconds of the world clock. `RFA_INPUT_RECORD=<file>` (`input_record`, or *Input recording* in the menu) writes the merged input in the same format. `RFA_RINGCON_FORCE` holds the emulated ring's flex at a fixed value, which is how a script squeezes it. `RFA_TEST_PAD=<lx>,<ly>,<rx>,<ry>` attaches a virtual gamepad whose sticks rest at these raw SDL axis values (-32768 to 32767, down is +y), to test a drifting or held stick without a controller.
