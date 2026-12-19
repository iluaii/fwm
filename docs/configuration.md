# Configuration

Everything lives in one file: `~/.config/fwm/config.toml`
(`$XDG_CONFIG_HOME/fwm/config.toml` if that is set). Nothing in it is required —
every section is optional and every missing value falls back to a default.
[`config.toml.example`](../config.toml.example) is a complete annotated file to
copy.

Three promises about this file:

- **A broken config never costs you the session.** A syntax error, an unknown
  key, a colour that is not a colour: fwm carries on with defaults for whatever
  it could not read, installs its built-in keybindings if yours yielded none, and
  reports the problem in a tray pill you can click to read.
- **fwm never writes to it.** Choices made in the UI (the picked wallpaper, the
  modes menu) go to `~/.local/state/fwm/`, so your comments and formatting are
  yours. `fwmctl set` changes a value for the session only.
- **`Super+Shift+R` reloads it live**, and reloading discards every `fwmctl set`
  override — the file is the source of truth.

Contents: [physics](#physics) · [per-desktop physics](#per-desktop-physics) ·
[window rules](#window-rules) · [tiling](#tiling) · [camera](#camera) ·
[decor](#decor) · [glass](#glass) · [input](#input) · [focus](#focus) · [idle](#idle) ·
[clipboard](#clipboard) · [battery](#battery) · [effects](#effects) ·
[session](#session) · [binds](#binds) · [modes](#modes) · [mouse](#mouse) ·
[gestures](#gestures) · [wallpaper](#wallpaper) · [wallpaper_gen](#wallpaper_gen) ·
[wallpaper_picker](#wallpaper_picker) ·
[cava](#cava) · [grass](#grass) · [liquids](#liquids) · [sound](#sound) · [volume](#volume) ·
[mixer](#mixer) · [output](#output)

---

## physics

```toml
[physics]
friction               = 0.985   # velocity kept per tick in zero-g (0..1)
mass_density           = 0.0005  # window mass = width * height * density
mass                   = "size"  # or "ram" — see below
mass_ram_ref           = 300.0   # MB that weighs a normal window
mass_ram_max           = 20.0    # heaviest a window may get, x normal
throw_speed_multiplier = 0.65    # how much of the flick becomes velocity
max_throw_speed        = 1800.0  # the world's one speed limit, px/s
stop_speed_threshold   = 1.0     # px/s below which a window counts as at rest
restitution            = 0.3     # bounciness, 0 = dead stop, 1 = superball
gravity                = 981.0   # px/s^2; 981 = earth at 100 px/m
tick_rate              = 60.0    # simulation steps per second
gravity_steps          = [0.0, 0.15, 1.0]   # what Super+G cycles
hp_break_speed         = 0.0     # 0 = follow max_throw_speed
solid_bars             = false   # do panels hold the floor up?
```

| Key | Meaning |
|---|---|
| `friction` | Per-tick velocity retention, the brake on a zero-g glide. 0.985 keeps 98.5% of the speed every tick. Under gravity, windows are slowed by contact friction instead, not by this. |
| `mass_density` | Mass per pixel of window area. Only ratios matter: a window twice the area of another is twice as heavy. |
| `mass` | What decides a window's weight: `"size"` (area × density) or `"ram"` (how much memory the application is using, its size ignored). See [Physics](physics.md#mass). |
| `mass_ram_ref` | Under `mass = "ram"`, the footprint in MB that weighs the same as an ordinary window did. Larger = only the real hogs get heavy. |
| `mass_ram_max` | Ceiling on how heavy `mass = "ram"` can make one window, in multiples of normal. Not optional: an uncapped 6GB browser is not a heavy window, it is a wall, and Box2D answers a 300:1 mass ratio by pushing the light body through the floor. |
| `throw_speed_multiplier` | How much of the hand's speed a release turns into window velocity. |
| `max_throw_speed` | The one speed limit in the world: **no dynamic window ever moves faster than this**, however it was set moving — thrown, shoved by a drag, kicked by a visualiser bar. 0 removes the limit. |
| `stop_speed_threshold` | Below this a window is considered stopped, its velocity is zeroed and the tray stops calling it flying. |
| `restitution` | How much of an impact comes back as bounce. 0.3 is heavy furniture; 0.9 is a beach ball. |
| `gravity` | Downward acceleration in px/s², before the `Super+G` multiplier. fwm starts in zero-g whatever this says. |
| `tick_rate` | Simulation steps per second. Read once at startup; a change needs a restart, not a reload. |
| `gravity_steps` | The multipliers `cycle_gravity` (`Super+G`) walks, in order. Up to 8. |
| `hp_break_speed` | How fast a window must hit another **of its own mass** to destroy it, px/s. 0 (the default) means "use `max_throw_speed`". Only tunes the mode; it cannot switch it on. |
| `solid_bars` | Turn a layer-shell panel that reserved space into a solid object: the floor stands on top of a bar at the bottom of the screen, and a bar at the top is a ceiling. Off by default, and windows slide underneath one as they always have. Only **exclusive zones** count — fwm's own tray floats above the windows and is not one. The floor is one line across all ten desktops, so it follows the **primary** monitor's bars. |

### breakable windows

**There is no `hp` key, and turning this on is not a setting you can save.** It is
switched from the **Breakable** row of the modes menu, it applies to that session
only, and every session starts with windows unbreakable — nothing in
`config.toml` or `~/.local/state/fwm/` can change that. A mode that destroys
unsaved work should never be something you are living under because of a choice
you made last week and have forgotten.

`hp_break_speed` is a config key because it only says *how* breaking works if you
ever turn it on, which is a preference; whether windows break at all is not.

With `hp` on, every collision is worth

```
damage(A → B) = mass(A) × (speed / hp_break_speed)² × hardness(A)
hp(B)         = mass(B) × toughness(B)
```

and **B is destroyed if a single hit is worth more than all of its hit points.**

Damage is never accumulated. A window that survives a blow is in perfect health
afterwards, so a stack that settles overnight is not a slow execution, and there
is no hidden state to wonder about.

Both sides of a collision are worked out the same way, so two equal windows
meeting fast enough destroy each other. Walls deal no damage at all — otherwise
a window dropped from the top of the screen would shatter on the floor every
time it was thrown.

Speed is squared because breaking things is about energy, and because it is what
keeps this survivable: at half the break speed a hit is worth a quarter, so
nudges are safe and only real slams are lethal.

Left at the default, `hp_break_speed` follows `max_throw_speed` — and since
nothing in the world may travel faster than that limit, damage can never exceed
the attacker's own mass. **A window is then physically incapable of breaking
anything heavier than itself.** Set it lower and a fast light window can punch
above its weight.

Under `mass = "ram"` a window's hit points are frozen at the moment that mode
takes hold, rather than drifting with its memory use — a window should not
become unkillable while you are not looking at it.

`toughness` and `hardness` in `[[rule]]` do persist, because they only describe
what a window is made of. They do nothing at all until the mode is on.

Windows are asked to close, not killed, so a client with unsaved work can still
put up its own dialog. If it declines, the next hard enough hit asks again.

**Some windows therefore cannot be destroyed at all.** A client that never
handles the close request — Firefox's "Firefox is already running" dialog is the
one everybody meets — simply ignores every blow it is dealt and survives on a
desktop where everything else breaks. This is deliberate and not a bug you have
found: the alternative is killing the client outright, and a compositor may not
take an application down because one of its windows was hit too hard. If a
window will not close when you press your `killclient` bind, it will not close
when a window falls on it either; those are the same request.

One consequence to know about: reloading the config turns Breakable back off,
because the mode lives in the physics config and a reload replaces that
wholesale with the file plus its defaults. It fails toward windows being safe,
which is the right direction for it to fail in, but it does mean an edit-and-
reload puts the mode back where every session starts.

## per-desktop physics

A `[physics.<name>]` table is a **diff against `[physics]`** and names the
desktops it applies to. A desktop no profile claims behaves exactly as
`[physics]` says, so adding this section changes nothing until you point one at a
desktop.

```toml
[physics.moon]
gravity  = 160.0          # a sixth of earth: long, slow falls
desktops = [3, 4]

[physics.water]
friction    = 0.9         # everything stops quickly
restitution = 0.05        # and lands without a bounce
gravity     = 300.0
desktops    = [7]
```

Writable keys: `friction`, `mass_density`, `restitution`, `gravity`. Up to 10
profiles. A desktop claimed by two profiles goes to the last one. A profile that
names no valid desktop is reported rather than silently ignored.

Windows carry their desktop's physics with them: drag one from the moon onto the
water desktop and it slows down as it crosses the edge. `Super+G` is still the
master switch and 0 there is 0 everywhere.

## window rules

Per-window overrides, applied once when the window is mapped. Matchers are POSIX
extended regexes against the window's `app_id` and `title`; a rule with several
matchers needs all of them to hit. Rules are evaluated in file order and every
match is applied, so a later rule overrides an earlier one field by field. Up to
64 rules.

```toml
[[rule]]
app_id    = "^mpv$"
mass      = 8.0        # shrugs off anything that shoves it
nocollide = false
pin       = false

[[rule]]
title     = "Picture-in-Picture"
pin       = true       # immovable
nocollide = true       # and other windows pass through it
desktop   = 2          # opens here

[[rule]]
app_id    = "^Alacritty$"
gravity   = -0.2       # a balloon: drifts up in a room where things fall
bounce    = 0.9
friction  = 0.999      # glides for a long time

[[rule]]
app_id    = "^org.gnome.Calculator$"
toughness = 0.2        # made of glass, if [physics] hp is on
hardness  = 3.0        # ... but hits like a brick

[[rule]]
app_id    = "^foot$"
material  = "cork"     # floats high in the liquid, and is light to shove
```

| Key | Meaning |
|---|---|
| `app_id`, `title` | Matchers: regular expressions, and case-sensitive — Firefox calls itself `Firefox` on some distributions and `firefox` on others, so `"^[Ff]irefox$"` catches both. `fwmctl windows` shows the exact app_id. At least one is required, or the rule is reported as useless. |
| `mass` | Multiplies the desktop's `mass_density` for this window. 8 = heavy, 0.1 = skittish. |
| `gravity` | Multiplies the desktop's gravity. 0 = weightless, negative = floats up. |
| `bounce` | Restitution, absolute 0..1 — it replaces the desktop's, not multiplies it. |
| `friction` | Per-tick velocity retention, absolute 0..1. |
| `material` | What it is made of, by name: one of the [materials](#materials) built in or made with `[[material]]`. That is its density against water — whether it floats in the [liquid](#liquids) and how deep — and so how heavy it is: an `"iron"` window hits like one. `mass` in the same rule scales it. |
| `toughness` | Multiplies this window's hit points. 0 = glass, broken by any hit at all; 10 = a safe. Only means anything while `[physics] hp` is on. |
| `hardness` | Multiplies the damage this window **deals**. Separate from `toughness` so a heavy soft thing does not have to be a hammer. |
| `opacity` | 0..1, how much of itself the whole window shows — text and pictures too, unlike a terminal that draws only its background translucent. Multiplies `[decor] inactive_opacity`, so an unfocused window still steps back. |
| `bg_alpha` | 0..1, the **background only** made see-through, the way a terminal draws its own: pixels of the background colour are drawn at this strength, text and pictures stay whole. For a client that cannot do it itself — a browser above all. GLES2 renderer only. |
| `blur` | `true`: frosted glass behind the window — the wallpaper and the windows under it, blurred and cut to the window, so a see-through background (a terminal's alpha, a browser made transparent by its own stylesheet, `bg_alpha`) reads as glass rather than as a desktop fighting the text. Tinted and brightened by `[glass]` `tint` and `brightness`, whether or not `[glass]` itself is on. GLES2 renderer only. |
| `blur_radius` | px, how far the blur reaches, 0..128; unsaid is `[glass] radius`. More is easier to read text over and costs more while the window moves. |
| `bg_color` | Which colour is the background: `"auto"` (the default) finds it in the window every time it draws — the colour its left, right and bottom edges agree on, so each site's own background is the one cleared — or a fixed `"#RRGGBB"`. |
| `nocollide` | Other windows pass through it; it still cannot leave the play area. |
| `pin` | Immovable: physics never moves it. |
| `desktop` | 0..9, where the window opens. Applies to the application's own windows; a dialog opens on its parent's desktop instead, wherever the parent has been moved to since. |

There is deliberately no per-window "float": tiling on fwm is a property of the
**desktop**, so such a rule could not be honoured.

### materials

What a window can be made of, by density against water: under 1 it floats in the
[liquid](#liquids), sitting that share of its height under; over 1 it sinks.
Built in: `foam` 0.05, `cork` 0.25, `wood` 0.6, `ice` 0.92, `glass` 2.5, `stone`
2.7, `iron` 7.9, `gold` 19.3. `[[material]]` adds one, or changes one of those by
its name; up to 32.

```toml
[[material]]
name    = "balsa"
density = 0.15
```

A window with no material is `[liquids] window_density` dense, times whatever
makes it heavier or lighter than a normal one (its rule's `mass`, its desktop's
`mass_density`, `[physics] mass = "ram"`).

A window that names a parent — an xdg-shell `set_parent`, an X11
`WM_TRANSIENT_FOR`, which is to say a dialog, a file chooser, a preferences
window — is placed by that parent and by nothing else: it opens on the parent's
desktop, centred on it, floating above it and colliding with nothing. `desktop`
above cannot pull it away, and neither can the tiling layout: a dialog is not a
tile.

## tiling

```toml
[tiling]
gaps_in    = 6      # px between adjacent tiles
gaps_out   = 14     # px between tiles and the screen edge
anim_speed = 12.0   # tile-glide rate, 1/s; 0 = snap into place
pickup     = 0.28   # size a window leaves the layout at, fraction of the screen
spawn_cursor = true # a new window joins beside the tile under the pointer
default     = false # what the ten desktops come up as; true tiles all of them
remember    = false # ...or bring back the modes the last run ended in
split_ratio = 0.5   # share of a split the window already there keeps
force_split = "auto" # "auto" cuts the longer side; "vertical", "horizontal"
smart_gaps  = false # a desktop holding one window gets no outer gap
```

`pickup` is what you get in your hand when you drag a window out of the tree.
Every window comes off at the same size, on purpose: a tile is whatever shape
its column happened to be, and being handed a full-height sliver — or most of
the screen — to carry around is the thing this replaces.

Setting it to `0` restores the older behaviour, which was to give the window
back the geometry it had before the desktop was tiled. That answer was only
ever available to a window that had been there first; one that opened onto an
already-tiled desktop had no pre-tiling size to return to and came off the tree
still wearing its slot.

See `droplet` under [effects](#effects) for what the window *looks* like on the
way out and back.

`default` says what the ten desktops come up as, for the life that is spent in
the layout and where switching each desktop over by hand at every login is a
chore the file should have done. It takes three spellings, all meaning the same
array:

```toml
default = true                    # every desktop tiled
default = "floating"              # every desktop in that mode
default = ["physics", "tiling"]   # desktop by desktop, from the first up
```

The array names desktops from the first one up and stops where it stops; a
desktop it does not reach stays tiled. It says where a desktop *starts*,
not where it stays: `toggle_tiling` moves one out of the layout as always, and a
reload does not pull it back in — the line is read once, at start.

`remember = true` goes one further: the mode each desktop was in is written to
`~/.local/state/fwm/modes` as it changes, and that file stands in for `default`
at the next start, so the desktop you switched over by hand outlives the
session. The file is fwm's, on the same contract as the modes menu's other
choices; turning `remember` off and reloading goes back to what `default` says,
without deleting anything.

`split_ratio` is the share of a split the window that was **already there**
keeps when a new one joins it — `0.6` leaves it the larger half, which is a
master area without any of the machinery of one. It is mirrored for a window
dropped on the left or top edge, so the older window keeps the same share
whichever side the newcomer arrived on. Splits already made keep the ratio they
were made with, exactly as they keep one dragged by hand: this says how a split
is *born*, and a reload re-cutting the layout would throw away every divider
ever placed.

`force_split` is which way a new window cuts the one it joins: `"auto"` reads
the slot and cuts its longer side (dwindle, and the default), `"vertical"`
always puts the two side by side, `"horizontal"` always stacks them. A window
carried in and dropped on a particular edge is unaffected — that drop named its
axis outright.

`smart_gaps = true` drops `gaps_out` on a desktop holding a single window: that
window is the whole layout and the margin is holding it away from nothing. The
gap comes back with the second window. `gaps_in` is untouched, having nothing to
do in that case anyway.

`split_ratio`, `force_split` and `smart_gaps` are live — `fwmctl set` reaches
all three. `default` is not, being read once at start.

`spawn_cursor` says where a window that opens on a tiling desktop is put: beside
the tile under the pointer, splitting it on the edge the pointer is nearest —
left half of a window and the newcomer takes its left side, bottom half and it
takes the bottom. That is the rule a window dragged in and dropped is already
put down by; this gives it to a window that arrives on its own. The hand is
usually already over the place you meant the window to appear in, and reading
it beats asking the focus, which on a tiled desktop is often at the other end
of the screen.

Set it to `false` for the older behaviour: the **focused** window is split along
its longer side, wherever the pointer happens to be. Either way, a pointer that
is on another desktop — a window opening where it was launched from while you
read something else — or in the gaps between tiles falls back to the focused
window, since there is nothing under it to split.

## camera

```toml
[camera]
anim_ms    = 350.0  # desktop-switch slide, and a sent window's flight; 0 = instant
free_speed = 14.0   # how tightly a held move_camera follows, 1/s
wrap       = false  # the strip is a ring
```

`anim_ms` times the camera's slide between desktops, and with it the flight of
a window sent to one (`move_to:`, `move_to_view:`): the window crosses the strip
on the camera's own curve rather than disappearing from one desktop and being
found on another. Sent with `move_to_view:` it therefore travels alongside the
camera and stands still on the screen while the world slides under it. At `0`
both are instant. The ring's join is the exception — there is no picture of it
to fly through, so a window crossing it is put down on the far side.

`wrap` closes the strip into a ring: stepping right off the last desktop arrives
at the first, and a window thrown off one end flies on and appears at the other.
Only **steps** wrap — next/prev, the wheel, a gesture; a free pan still stops at
the ends. The join is never drawn as a slide across nine desktops; the camera
jumps and the transition is a short slide of one screen.

## decor

```toml
[decor]
border_width      = 2
col_active        = "#89b4fa"     # "#RRGGBB" or "#RRGGBBAA"
col_inactive      = "#45475a"
fade_in_ms        = 260.0         # window open fade; 0 disables
wallpaper_fade_ms = 420.0         # wallpaper cross-fade; 0 = instant cut
wallpaper_transition = "random"   # how a picked wallpaper takes over, see below
wallpaper_transition_ms = 1100.0  # length of the shader transitions
window_open       = "none"        # how a window appears, see below
window_close      = "random"      # how it goes
window_fx_ms      = 480.0         # length of the window shader effects
tray_opacity      = 0.92          # tray island fill alpha
tray_yield        = false         # hide the strip where a bar reserved the top
launcher_opacity  = 0.92
icon_theme        = ""            # launcher icons; "" = auto (gtk3, then hicolor)
color_source      = "config"      # or "wallpaper"
tint_strength     = 0.4           # 0..1, only with color_source = "wallpaper"
inactive_opacity  = 0.92          # how much of itself an unfocused window keeps
dim_ms            = 140.0         # how long the dim takes; 0 = a cut
```

`wallpaper_transition` is the change from one wallpaper to the next when one is
picked. The picture is decoded off the compositor's thread first, so nothing
stops while a big image loads: the old wallpaper simply stays until the new one
is ready, and then:

| Value | What happens |
|---|---|
| `"random"` | one of the shader effects below, never the same twice running (default) |
| `"fade"` | the plain cross-fade, over `wallpaper_fade_ms` |
| `"ripple"` | a wave runs out from the pointer, bending both pictures, with the new one behind it |
| `"burn"` | the old picture burns away along noise; the embers are the new accent |
| `"develop"` | the new picture comes up like a print, from its own highlights down to its shadows |
| `"shatter"` | the old picture breaks into shards that turn over, outward from the pointer |
| `"vortex"` | a whirlpool twists the old picture in and unwinds the new one out |
| `"glitch"` | bands tear and swap over, the channels split, blocks flash in the accent |

Every effect starts where the pointer is (the middle when it is on another
screen), takes the accent of the new palette, and reads the pictures
themselves, so the same effect looks different on every pair of images. They
need the GLES2 renderer; elsewhere, and after a GPU reset, the change is the
fade. `fwmctl set decor.wallpaper_transition` takes the number of the row
(0 = random … 7 = glitch).

`window_open` and `window_close` are the same idea for windows, one setting
each, so a window can come in one way and leave another:

| Value | What happens |
|---|---|
| `"random"` | one of the shader effects below, never the same twice running (default for `window_close`) |
| `"cycle"` | the shader effects in turn, opens and closes each keeping their own turn |
| `"none"` | no animation: the window is simply there, or simply gone (default for `window_open`: any animation there is time before you can use the window) |
| `"fade"` | the plain fade, over `fade_in_ms` — what fwm always did |
| `"burn"` | closing, the window burns away from its edges in, embers in the accent; opening, it is forged out of a glowing outline |
| `"develop"` | it comes up like a print, from its highlights down to its shadows — and drains away shadows first |
| `"glitch"` | bands tear sideways and blink out, the channels split, blocks flash in the accent |
| `"vortex"` | it is sucked into a whirlpool at its own centre — and unwinds out of one |
| `"dust"` | it blows away as dust from the left edge across, drifting up and right — and gathers back out of it |

Each effect is drawn as the window going; opening runs it backwards. They take
the accent of the monitor the window is on and run for `window_fx_ms`
(`0` disables them). An opening window is retaken whenever the client draws, so
an application still filling itself in is seen doing so. A window broken by a
collision still implodes whatever this says. The effects need the GLES2
renderer; elsewhere, and after a GPU reset, it is the fade — and if
`fade_in_ms` is `0` too, nothing. `fwmctl set decor.window_open` takes the
number of the row (0 = random … 8 = dust).

`tray_yield` is what lets an external bar **replace** the status strip rather
than stack with it: on a monitor where a layer-shell client reserved space along
the top, fwm's strip hides and stops reserving its own band. Off by default —
a client asking for space should not be able to take fwm's chrome off the screen
on its own. See [the interface](interface.md#the-tray).

`color_source = "wallpaper"` derives the whole UI palette — island fill, accent,
text — from the current wallpaper image, so the tray belongs to the desktop
behind it. With a wallpaper per monitor each screen gets its own palette (see
[wallpaper](#wallpaper)). `tint_strength` is how far the fill moves toward the wallpaper's hue.
Colours are premultiplied internally; write them as plain hex.

That palette is readable from outside: `fwmctl theme` prints it in hex, and
`fwmctl subscribe palette` says when it changed and what to. fwm colours its own
chrome and nothing else — it never writes your GTK theme or your terminal config
— but with those two, `matugen` or `pywal` can take the same colours the rest of
the way; [fwmctl.md](fwmctl.md#the-palette) has the loop to paste.

`tray_opacity` and `launcher_opacity` are handed over to `[glass] fill` while
[the glass](#glass) is on: an island standing on frosted glass and one standing
on the wallpaper do not want the same number, and the panels are meant to agree
with each other about which one it is. Turn the glass off and these two mean
what they always did.

`inactive_opacity` is the unfocused dim: the window you are working in stays at
full strength and the rest fall back a step, so focus reads without the border
having to shout. It applies to the client's own pixels, never to fwm's chrome,
and it is taken off again for anything that photographs a window — a spinning
window and an expo card show the window, not which one had the keyboard when
the picture was taken. Set it to `1.0` for the old behaviour.

`dim_ms` is how long the fade takes, and it is a real duration: the dim eases
from where it is to where focus says it should be over exactly that long, with
zero slope at both ends. It used to be an exponential chase, which spends most
of its travel in the first frame or two and then crawls through the last few
percent — a flick with a tail rather than a fade. A fade still in flight also
counts as motion, so the compositor keeps drawing frames for it: without that
the loop dropped to its idle heartbeat with the fade owed, and one 200ms step
of a 140ms fade is the whole of it. `dim_ms = 0` makes the change a cut.

`dim_ms` is how long the fade takes, and it is a real duration: the dim eases
from where it is to where focus says it should be over exactly that long, with
zero slope at both ends. It used to be an exponential chase, which spends most
of its travel in the first frame or two and then crawls through the last few
percent — a flick with a tail rather than a fade. A fade in flight is also
enough to keep the compositor drawing frames; without that the loop dropped to
its idle heartbeat with the fade still owed, and one 200ms step of a 140ms fade
is the whole of it. `dim_ms = 0` makes the change a cut.

## sun

```toml
[sun]
enabled        = true
mode           = "clock"          # or "manual"
sunrise        = 7.0              # clock: local hours
sunset         = 21.0
dawn_azimuth   = -70.0            # where the light comes from at each end
dusk_azimuth   = 70.0
noon_elevation = 65.0             # how high it gets at midday
azimuth        = 20.0             # manual: deg clockwise from the top
elevation      = 55.0             # manual: deg above the horizon
length         = 22.0             # shadow length at 45 deg, px
length_max     = 90.0             # however low the sun gets
opacity        = 0.5
blur           = 10.0             # penumbra px; 0 = a hard-edged shadow
color          = "#000000"
under_window   = false
```

One light over the whole desktop, and every window casts a shadow from it. A
window floats over the wallpaper parallel to it, so its shadow is the same
rectangle moved — there is no shape here, only a direction and a distance.

**Angles.** `azimuth` is degrees clockwise from the top of the screen: 0 is a
light directly above the desktop, which drops every shadow straight down, and
90 lights it from the right. `elevation` is degrees above the horizon — high
sun, short shadow. At or below 0 it is night.

**`mode = "clock"`** puts the sun on the wall clock: up at `sunrise`, across to
`dusk_azimuth` by `sunset`, under the horizon in between. At night nothing is
darkened and nothing is dimmed — the shadows simply go out, which is what a
room with no sun in it looks like. Dusk is a fade rather than a switch: over the
last degrees above the horizon the shadows reach their limit, thin out, and are
gone. The clock is re-read four times a second, not sixty.

**`mode = "manual"`** leaves the sun exactly where `azimuth` and `elevation` put
it. Both are live: `fwmctl set sun.azimuth 120`, or bind the actions —
`sun_azimuth:+15` turns the light a step, `sun_elevation:-5` lowers it,
`sun_mode` swaps hand for clock and back, `toggle_sun` puts the whole thing out.
Moving the sun by hand takes it off the clock **where it stands**, so grabbing
it at four in the afternoon does not jump every shadow across the desktop.

**The shadow.** `length` is what a shadow measures at 45 degrees, so the number
reads as pixels; a lower sun stretches it from there, up to `length_max`. `blur`
is the penumbra — 0 gives a hard-edged cast shadow, which is what the sharp
corners everything else is drawn with would ask for. `under_window` is off
because a window is not necessarily opaque: a terminal at 80% would otherwise
show its own shadow through itself instead of the wallpaper. That also means a
blur much wider than the shadow is long has little left to show — if you want it
softer, make it longer too.

## glass

```toml
[glass]
enabled        = true
radius         = 28.0             # px of blur behind a panel
fill           = 0.55             # flat colour left standing on the frost
tint           = 0.0              # 0..1 toward tint_color
tint_color     = "#000000"
brightness     = 1.0              # multiplier on the blurred desktop
shadow         = true             # panels cast, from [sun]
shadow_length  = 10.0             # px of cast
shadow_blur    = 18.0             # penumbra px
shadow_opacity = 0.5              # scaled by the sun's own alpha
```

What fwm's own panels are made of: the desktop behind them blurred, and a
shadow under them. Every panel fwm draws is covered — the tray, the launcher,
the modes and stats menus, the sound panel, the radial menu, the hints sheet, a
toast, the panels inside the desktop strip — and **not one of them was told the
shape it paints**. An island is filled at a known alpha, so the panel's own
alpha channel is that shape times that alpha, and dividing the alpha back out
recovers the shape exactly: rounded corners, the gaps between pills, the
antialiased rim and all. That is the whole trick, and it is why turning this on
frosts everything at once instead of one panel per release.

Off until it is asked for, the same bargain [grass](#grass) makes. It needs the
GLES2 renderer; on the Vulkan and pixman ones the panels stand on the desktop
the way they always did, and nothing else changes.

**`fill` is the one that matters**, and while the glass is on it REPLACES
`decor.tray_opacity` and `decor.launcher_opacity`. The frost lies under the
island, so how opaque the island is decides how much of it you can see. At the
flat default of 0.92 there is a pane of frosted glass under the tray and almost
none of it shows; 0.5 is a panel you watch the desktop move through; 0.7 is
glass you have to look for. One number for every panel, because the point of
the exercise is that they are one material.

**`radius`** is how far the blur reaches, in pixels of screen, and it is cheap
to raise: the photograph is shrunk before it is blurred, so most of a wide blur
is paid for by the shrinking. Only most of it, though — a short panel like the
tray has little to shrink before there is no shape left to blur, and there the
reach is made up by running the blur more than once instead. Either way the
number means the same thing on screen. **`brightness`** multiplies what comes
back — under 1 for a frost that sits down against a bright wallpaper — and
**`tint`** pulls it toward `tint_color`, which is how you get a coloured pane
instead of a neutral one.

**The shadow** takes its bearing and its darkness from [`[sun]`](#sun), because
a panel is one more object lying on the desktop under the same light: a tray
casting north while the windows cast east would be the one thing on screen
disagreeing about where the light is. So `[sun]` off, or night, means no panel
shadow either. What a panel decides for itself is only the rest —
`shadow_length` is the whole cast, and it is deliberately a third of
`sun.length` because a panel *lies* on the desktop where a window floats above
it; `shadow_blur` is the penumbra; `shadow_opacity` is how much of the sun's
darkness it takes.

**What it costs.** One attached panel pays for a photograph of the strip of
desktop it covers and four small passes over it, per frame — and only on frames
where something under it actually moved. An idle desktop renders nothing at
all, glass or no glass, and a panel that is not on screen costs nothing and
holds no buffers.

Live: every key is a `fwmctl set glass.*`, and the frost follows on the next
frame — `fwmctl set glass.radius 60` while you watch is the fastest way to find
the number you want.

## input

```toml
[input]
kbd_layout   = "us,ru"
kbd_variant  = ""
kbd_options  = "grp:alt_shift_toggle"
repeat_rate  = 25       # chars/s
repeat_delay = 600      # ms before repeat starts
#caps_hold_ms = 400     # CapsLock locks only when held this long; 0 = on the press
#caps_tap     = "layout" # what a shorter tap does: "none" or "layout"
knob_accel   = 4        # how far a SPUN knob steps at most; 1 = off
seam         = "nearest" # the overhang at a screen edge: through, or "off"

tap = true              # tap-to-click
#tap_drag         = true
#drag_lock        = false
#natural_scroll   = false
#dwt              = true             # ignore the pad while typing
#middle_emulation = false
#left_handed      = false
#accel_speed      = 0.0              # -1 (slow) .. 1 (fast)
#accel_profile    = "adaptive"       # or "flat"
#scroll_method    = "two_finger"     # or "edge", "button", "none"
#click_method     = "button_areas"   # or "clickfinger", "none"
```

Keep a Latin layout **first** in `kbd_layout`: binds fall back to it, so
`Super+Q` keeps working while you are typing in another script.

`caps_hold_ms` (0..5000) makes CapsLock lock only once it has been **held**
that long; a tap does nothing, which spares the sentence after the one you are
typing. 0, the default, locks on the press as always. Around 400 is deliberate
without being a wait. The key is found by what the keymap says it does, so a
CapsLock moved by `kbd_options` moves with it, and one remapped into an Escape
is left alone.

`caps_tap = "layout"` gives that idle tap a job: it steps to the next
`kbd_layout`, while a hold still locks. It needs `caps_hold_ms` and at least two
layouts, and replaces a `grp:caps_toggle` in `kbd_options` rather than sitting
beside it — that option stops the key being CapsLock at all, and the hold would
have nothing to lock. Both are live: `fwmctl set input.caps_hold_ms 400`,
`fwmctl set input.caps_tap 1` (0 = none, 1 = layout).

`knob_accel` (1..16) is how many steps one detent of a keyboard knob may become
when it is spun rather than clicked — in the radial menu, the launcher and the
desktop strip. A turn earns its way up: three detents at one step, then one
more step per four detents after that, and back to one the moment the hand
pauses or turns around. 1 turns the whole thing off. See
[the knob](keybindings.md#the-radial-menu).

`seam` is about the stretch of a shared edge that only one of two monitors
covers. Side by side, a 1920x1080 and a 1366x768 have 312 pixels of right edge
with no screen beyond them, and with `"off"` the pointer stops dead against
that overhang — you have to go up first to get across. `"nearest"` (the
default) makes it a way through: the pointer comes out at the nearest point of
the neighbour's edge, the corner of the seam, which is as close to where the
hand was pushing as a screen exists.

Nothing is rescaled. A crossing at a height both screens cover comes out at
exactly that height, whatever the two are sized — that is the plain behaviour
and this setting never touches it.

Where that height falls on the glass is the layout's business, so a screen that
physically stands lower than the one beside it should be told so: `x = 1920`
with `y = 350` in [`[[output]]`](#output) hangs it 350px lower, and then the
height the pointer keeps is the physically right one and the seam is where the
two screens really meet. To find the number without a reload after every guess,
nudge it live with `fwmctl output DVI-D-1 position=1920,350` and write down the
one that lines up — a reload puts the file back in charge.

Every touchpad key except `tap` is tri-state — leave it out and the device keeps
whatever libinput decided for that model, which is usually a better answer than a
number in a config file. `tap` is the exception and defaults to on, because
libinput ships tap-to-click disabled and a laptop where touching the pad does not
click is not one anyone can work on. A pad that cannot do a setting ignores it;
`libinput list-devices` shows which is which.

## focus

```toml
[focus]
on_activate = "same_desktop"   # "never" | "same_desktop" | "always"
```

What an xdg-activation request may do — an application asking to be raised, like
a link opening in a running browser. Split three ways because on fwm the
disruptive part is not the focus change but the **camera** leaving the desktop you
are working on. `same_desktop` (the default) focuses the window only if it is
already on the visible desktop.

A request that is *refused* is not thrown away: when the window sits on a desktop
nobody is showing, its number in the tray goes red instead, under both
`same_desktop` and `never`. The app still gets to say that something is waiting,
and where — it just does not get the screen. `always` never lights it, because it
takes you there instead. See
[Notifications](fwmctl.md#notifications-and-the-red-desktop).

## idle

```toml
[idle]
blank_after = 600            # seconds of no input before the screens go dark; 0 = never
lock_after  = 900            # seconds before `lock` is run; 0 = never
lock        = "swaylock -f"  # what locks the session; "" = nothing does
audio_holds = true           # sound playing starts both timers over
```

What an unattended session does with itself. fwm speaks
[ext-idle-notify](fwmctl.md), so swayidle can drive this from outside and still
can — `blank_after = 0` leaves the whole question to whatever is listening
there. These two numbers exist because a machine with no idle daemon installed
has a monitor that burns all night: the physics tick keeps scheduling frames
forever, and nothing else was ever going to turn the screen off.

**Waking is any input**, and the press that does it is spent on it. A key or a
click that lights a dark screen does not also reach the window underneath —
otherwise the space that brought the desktop back would be typed into whatever
had focus ten minutes ago, and the click would land on a button nobody could
see. Moving the mouse wakes the screen and swallows nothing, there being nothing
to swallow.

**Blanking is not `output_off`.** That action means "I am not using this
screen": the monitor leaves the layout, hands its desktop back and the pointer
moves off it. Idle means the opposite — everything stays exactly where it is and
only the light goes out, so windows do not move and the desktop is still there
when it comes back. A screen already dark for another reason (the lid, an
`output_off`) is left alone and is *not* lit by the next keystroke.

**An idle inhibitor freezes both timers where they stand** rather than resetting
them: a video player asking not to be interrupted holds the screen for as long
as it plays, and the session goes dark a minute after the film ends rather than
being handed a fresh ten. Only an inhibitor on a desktop somebody is looking at
counts — a video paused on desktop 7 keeps nothing awake.

**`audio_holds` is that same courtesy for the players that never ask.** Raising
an inhibitor is optional and plenty of things skip it — a browser tab being the
common one — which is how a session ends up dark in the middle of a video. With
`audio_holds` on (the default), sound coming out of the machine puts both timers
back to the start, so watching something without touching the keyboard keeps the
screens on. Where an inhibitor freezes, this **resets**: an inhibitor is a
client's promise and ends when the client says it ends, while this is a guess
made from the sound card, and a guess that expired the instant the sound stopped
would blank the screen in the pause between two songs. Every stretch of quiet
gets the whole of `blank_after` to itself.

It reads ALSA's own state (`/proc/asound`), not the sound server's, so it costs
a handful of small reads and sees everything played through a sound card —
built-in, USB, HDMI — whoever played it. It does not see what never reaches a
card: **Bluetooth output is invisible to it**, and there an inhibitor (or
swayidle) is still the answer. It is also not asked most of the time: the poll
only runs in the few seconds around a threshold that is about to fire, once a
second, which for a two-hour film is about five reads per ten minutes. Sound
behind a lock screen holds nothing — a playlist somebody forgot to stop is not a
reason to light the panels all night.

It holds **fwm's own** timers and nothing else: ext-idle-notify keeps reporting
the truth about input, so swayidle and anything else listening there run on
their own timers as before, sound or no sound.

**Locking is a command**, because fwm does not draw a lock screen: it serves
the session-lock protocol and something else (swaylock, gtklock, waylock) draws
the screen behind it. `lock_after` with no `lock` is reported as a config
problem rather than quietly doing nothing. The locker is started once per
stretch of idleness, not once a tick.

Both timers are live through `fwmctl set idle.blank_after=…` and
`idle.lock_after=…`, as is `idle.audio_holds=0|1`; the command is a string, so like every other string in the
config it is reload-only. Setting `blank_after` to 0 while the screens are dark
lights them again — the dial that put them out is the dial that brings them
back.

## clipboard

```toml
[clipboard]
persist = true    # keep the last copied text after its window closes
max_kb  = 1024    # biggest selection kept; larger ones are left alone
```

Wayland's clipboard is not a place where text is kept — it is a *promise* by the
window you copied from to hand the bytes over when somebody asks. Close that
window and the promise goes with it: copy a command out of a terminal, close the
terminal, paste, and there is nothing there. Every desktop answers this with a
daemon (`wl-clip-persist`, `cliphist`, `clipman`); fwm answers it here, because
the compositor is already the one holding the promise.

`persist` is fwm reading the text once, while the window is alive, and offering
it again the moment the selection would go empty. That read is the one moment
fwm touches somebody else's clipboard, and a client can only serve one request
at a time, so it waits for two things to be true at once:

- the selection has stood **still** for a fifth of a second. A copy is often
  several flavours (a line out of a chat window arrives as plain text *and* as
  HTML), and asking a client for one of them while it is still arranging the
  rest can wedge that client's own clipboard until it is restarted.
- **nobody has touched the input** for a second. A paste is a keystroke or a
  middle click — another request on the same source — and a read that overlaps
  one makes the two race for that single slot. Chromium-based clients and every
  Java application reached through XWayland drop one of the two when that
  happens, and the one dropped is usually the user's: the paste comes back empty
  or stale, and copying a second time appears to fix it. Waiting for quiet
  removes the race instead of narrowing it.

There is no cap on that wait: while you are typing, nothing is kept. The cost is
a copy made in a window that closes before the wait ends, which is not kept.
**Text only**, deliberately:
what this is for is the command copied out of a terminal since closed, not a
silent cache of every image anybody ever put on the clipboard. An image or a
file drag is left exactly as it always was, and a selection over `max_kb` is
dropped rather than truncated — half a copied file is not a smaller copy of it.

What survives is the **last thing copied, not a history**. A history is a
different feature with a UI attached; this one has no window and no keybinding.
Both settings are live through `fwmctl set clipboard.persist=0` and
`clipboard.max_kb=…`, and switching persistence off drops what is being held.

XWayland is included, X11's own names for the same bytes with it
(`UTF8_STRING`, `STRING`, `TEXT`), so a paste into an X11 application that only
knows those still works. The primary selection — middle-click paste — is not
kept: it belongs to a text cursor that is gone with the window, and reading
every drag-select would mean copying text nobody asked to copy.

## battery

```toml
[battery]
low      = 15                    # % at or below which the plain line shows; 0 = never
critical = 5                     # % for the red one; 0 = never
command  = "systemctl suspend"   # run once when critical is crossed; "" = nothing
```

When the machine interrupts you about its charge. The `bat` sensor in
[`[stats]`](interface.md#the-stats-menu) is a number you have to be looking at
to see; this is the one that comes to you — one line at the bottom of the
screen, the same line a screenshot uses to say where it went, held for about
two seconds and gone. There is no notification daemon in fwm and this is not
one: no queue, no history, nothing to click.

Two thresholds because they mean different things — "finish what you are
doing" and "it is about to stop" — and only the second one may run a command,
since suspending a machine is not a thing to do at 15%. `command` is empty by
default: what should happen at 3% is your call, not fwm's.

**Said once per discharge.** Plugging in clears both warnings, so unplugging
arms them again; so does the charge climbing clear of a threshold by a few
percent on its own, which happens when a heavy load lets up. A fall straight
past both between two reads says the worse of the two once, rather than both in
a row. The charge is read every ten seconds — it does not move faster than
that, and a machine with no battery reads nothing at all.

`critical` at or above `low` is reported as a config problem rather than
silently swapped: which of the two you meant is not fwm's to guess. Both
thresholds are live through `fwmctl set battery.low=…`; the command is a
string, so like every other string here it is reload-only.

## effects

```toml
[effects]
rubber       = 1.0   # a hand-resized window follows the cursor, not the
                     # client's own steps; 0 disables
camera_shake = 1.0   # screen shake on impact; 0 disables
squash       = 1.0   # squash & stretch on impact; 0 disables
jelly        = 1.0   # wobble while dragging; 0 disables
droplet      = 1.0   # carry a window out of a tiling layout as a drop; 0 disables
droplet_gloss = 1.0  # the drop drawn as a bead of glass; 0 = the plain picture
spin         = 1.0   # strength of the spin_window kick (experimental)
live         = 1.0   # live window content under spin/wobble; 0 = still frame
shot_fly     = 1.0   # region screenshot peels off and flies away; 0 disables
```

`rubber` is what makes a resize feel like a resize. A window's size is the
client's to decide: the compositor asks, the client redraws, and only then is
there a picture of the new size — in whatever unit that client works in, a whole
character cell at a time for a terminal, always a frame or three behind the
hand. With `rubber` on, the window occupies the box you are *asking* for from
the first frame, using the picture the client has already given us, and the real
content takes over the moment you let go.

That picture is never scaled. Ask for less than it and it is cropped; ask for
more and it stays its own size while the strip left over is filled by the
pixels along its edge. So a window pulled from its minimum out to the whole
screen is a sharp small window with a band of its own edge colour around it —
which is honestly what a window that has not redrawn yet looks like — instead
of one frame magnified tenfold into mush. Frozen for the length of the drag and
drawn 1:1, it cannot shimmer, blur or crawl; the cost is that what you see
during the drag is one frame old, and that is why `0` is there.

`shot_fly` is the one effect that is not about windows: when `screenshot_region`
takes its picture, a frozen copy of the region lifts off the screen, shrinks,
tilts and flies down into the line that says it was copied, with the live screen
carrying on underneath. The value scales duration and distance together — `0.5` is a
quick flick, `2.0` a slow drift, `0` nothing at all. Only the region shot has
it; `Print` stays instant. The tilt needs the GLES2 renderer — anywhere
arbitrary rotation is unavailable the copy flies upright instead, which is a
smaller loss than dropping the effect.

`live = 0` puts every window under an effect back on a periodic snapshot — a
still frame that costs the machine nothing, which is the better trade on hardware
where the effect judders.

The wobble has a stretch limit, like real jelly. It lags behind the hand in
proportion to how fast you are moving — and the warped picture is drawn into a
buffer only so much bigger than the window, so past roughly 2000 px/s the sheet
would leave that buffer, be clipped by its edge, and fold through itself. Instead
it saturates: shake a window as hard as you like and the wobble grows exactly as
it always did up to the point it would have torn, then simply stops growing. A
higher `jelly` scales the deformation, so it reaches that ceiling proportionally
sooner.

`droplet` is the shape a window takes when it leaves a tiling layout. Dragged
out of the tree it shrinks to [`tiling.pickup`](#tiling) and rounds off at the
corners into a drop, still wobbling on the drag springs if `jelly` is on. Put
back into a layout it does not glide into its slot — it lands where the cursor
let go and spreads out to the slot's edges, the near corners arriving before the
far ones and squaring off as they get there. `1` is as round as it goes — a true
circle, the one inscribed in the window, with the picture squeezed along its
longer side to fit it. Lower values merely pull the corners in; `0` disables the
shape entirely and leaves the resize, which is `tiling.pickup`'s doing and
happens either way.

It rides the same mesh the wobble does, so it needs the GLES2 renderer for the
same reason — but not the same setting. `droplet = 1` with `jelly = 0` is a drop
that holds its shape while you carry it.

`droplet_gloss` is what the drop is made of. At `1` it is a bead of glass: the
middle magnifies the window under it, the rim splits the colours and catches
the accent, a highlight sits up and to the left and a crescent of focused light
drifts inside the opposite edge. It fades with the shape, so a landing drop is
a plain picture again by the time the slot is full. `2` is twice as glassy,
`0` the plain picture.

## session

```toml
[session]
restore = "crash"    # "crash" | "always" | "never"
```

When a restarted fwm puts your applications back. The distinction that matters is
not "did fwm start" but "did the last run end the way you meant it to": the state
file is deleted on a clean shutdown, so finding one at startup means the previous
run died. `never` records nothing at all.

Two limits: an application whose window belongs to a different process than the
one launched (some browsers, Electron apps) comes back on the current desktop
rather than its old one, and at most 64 applications are recorded.

A second fwm run over the same `HOME` — a build tried from another TTY — would
otherwise relaunch the running session's applications and then overwrite its
note. Start that one as `fwm -debug` and it leaves the file alone entirely.

## startup

```toml
[startup]
exec = ["fwm-kbd", "some-bar --follow"]
```

Helpers to run once with the session, through `/bin/sh`, so a command line with
arguments or a pipe is written the way it would be typed. They start after
`session` restore, and after the Wayland socket and the control socket exist and
are exported — a helper launched here finds `WAYLAND_DISPLAY` and `FWM_SOCKET`
already set and can subscribe immediately rather than polling for a compositor.

This is for programs that follow the session: a backlight bridge, a bar, a
notification daemon. Applications are `session` restore's job, not this one.
`fwm -debug` runs none of them, since a second copy of a backlight bridge or a
gamma daemon is a second copy on the keyboard and the screen you are using.

fwm neither supervises these nor stops them when it exits. A helper that must
clean up after itself should watch for the socket disappearing — which is what
[`tools/fwm-kbd.py`](../tools/fwm-kbd.py) does, and why it survives an fwm that
restarts underneath it. At most 16 commands, each up to 255 bytes; anything
beyond that is reported at startup rather than silently dropped.

## binds

```toml
[binds]
"super+Return"    = "terminal"
"super+q"         = "killclient"
"super+shift+1"   = "move_to:0"
"super+p"         = "spawn:playerctl play-pause"
```

Keys are `mod+mod+key` with the modifiers `super`, `alt`, `ctrl`, `shift` and an
xkb keysym name (`Return`, `space`, `question`, `Escape`, `Left`, …). Modifiers
are matched exactly. Values are actions —
see [Keybindings and actions](keybindings.md) for the whole vocabulary; an
unknown one is reported at load time rather than doing nothing when pressed.

If `[binds]` is missing, empty, or every line in it is broken, fwm installs its
built-in binds so that a forgotten quote cannot leave you with a compositor that
cannot open a terminal or exit.

## modes

A second keymap you step into, so single keys can mean something. Up to 8.

```toml
[mode.physics]
enter    = "super+o"
"g"      = "cycle_gravity"
"c"      = "calm_all"
"r"      = "spin_all"

[mode.layout]
enter    = "super+shift+e"
sticky   = true
"h"      = "tile_move:l"
"l"      = "tile_move:r"
```

There is no resize action to bind. A window's size belongs to the layout, or to
the hand — drag it with the `resize` verb in [`[mouse]`](#mouse). `tile_move:`
moves a window through the layout; it does not change its size.

While a mode is active it owns the keyboard outright: its binds fire, `Escape`
leaves, and every other key does nothing rather than reaching the application
underneath — which is what makes a bare `g` safe to bind. A mode is one-shot by
default (the first action drops back to the root map); `sticky = true` keeps it
open until `Escape`.

`enter` is a convenience that registers `mode:<name>` in the root map for you.
`mode:<name>` works as an ordinary action anywhere, and `mode:default` returns to
the root map.

## radial

A ring of actions around a hub, meant for a keyboard with a knob. Up to 10
petals per ring, and a petal may open a ring of its own (see
[Sub-rings](#sub-rings)). What it feels like and which keys drive it are in
[Keybindings](keybindings.md#the-radial-menu); this is the table of fields.

```toml
[radial]
enter       = "super+shift+XF86AudioMute"
radius      = 190
center      = "~/.config/fwm/radial.png"
center_text = "fwm"

[[radial.item]]
label  = "Terminal"
icon   = "foot"
action = "spawn:foot"

[[radial.item]]
label  = "Physics"
text   = "G"
action = "cycle_gravity"
```

| Key | Default | Does |
|---|---|---|
| `enter` | — | key that opens the ring; shorthand for `radial_menu` in `[binds]` |
| `radius` | `190` | hub centre to petal centre, px, 80..600. Shrunk to fit a small screen |
| `center` | — | picture in the hub: an icon theme name or a path, clipped to the circle |
| `center_text` | — | drawn in the hub when there is no `center` picture |

And per `[[radial.item]]`, in file order, clockwise from twelve o'clock:

| Key | Does |
|---|---|
| `action` | anything `[binds]` accepts. Required, unless the item has items of its own |
| `label` | the name under the petal |
| `icon` | a picture in the petal: an icon theme name (`"firefox"`) or a path |
| `text` | a glyph or two drawn in the petal instead of a picture |
| `center`, `center_text` | the hub of the ring this item opens; only with sub-items |

An item with none of `label`, `icon` or `text` falls back to naming its own
action, so a half-written petal looks half-written rather than blank. An item
with neither an action nor items of its own is dropped and reported.

### Sub-rings

A petal can hold a ring instead of an action. Write its items one level deeper
— `[[radial.item.item]]` — and pressing that petal swaps the ring for theirs:

```toml
[[radial.item]]
label = "Power"
text  = "⏻"

[[radial.item.item]]
label  = "Shut down"
action = "spawn:systemctl poweroff"

[[radial.item.item]]
label  = "Restart"
action = "spawn:systemctl reboot"

[[radial.item.item]]
label  = "Sleep"
action = "spawn:systemctl suspend"
```

A petal that opens a ring is marked with three dots on its outer edge. The hub
of the ring it opens wears that petal's own `icon`/`text` — the middle of the
ring says what was pressed to get there — unless the item gives `center` or
`center_text` of its own. Pressing the hub, `Escape` or `Backspace` goes back
one ring; `Escape` at the root closes the menu, as it always did.

Nesting goes as deep as you write it, within two limits. Ten petals is the cap
on any one ring, and **12 rings** is the cap on the whole menu, root included —
they are handed out in file order, depth first, and a petal refused one is
dropped and reported. (The TOML parser also stops at a table path ten keys
deep, which is eight levels of sub-ring; past that the whole file is rejected
as a syntax error.) An item whose ring ends up empty — every child broken, or
the budget gone — is dropped too: a petal that opens nothing is worse than no
petal.

## mouse

```toml
[mouse]
"super+left"       = "move"
"super+shift+left" = "move_nocollide"
"super+right"      = "resize"
"super+ctrl+left"  = "twist"
"super+middle"     = "killclient"     # any ordinary action works too
```

Buttons: `left`, `right`, `middle`, `side`, `extra`. The five drag **verbs** are
the ones only a drag can express:

| Verb | Physics / floating desktop | Tiling desktop |
|---|---|---|
| `move` | drag the window; let go while moving to throw it | drags the tile out of the layout |
| `move_nocollide` | drag it through everything else | swaps two tiles |
| `resize` | resize from the nearest corner | resizes the tile from its nearest corner, moving the layout dividers |
| `swap` | — | swaps two tiles |
| `twist` | turn the window about its centre; let go spinning and it keeps spinning | — |

Anything else in the value is an ordinary action, fired once on press. Modifiers
are matched exactly, and a bind with no modifier at all will eat that button from
every client — yours to do, knowingly. Up to 16 binds.

## gestures

Touchpad gestures, keyed on how many fingers moved which way. Up to 32.

```toml
[gestures]
sensitivity    = 1.0   # camera px per finger px
natural        = true  # the strip follows the fingers
"swipe3+left"  = "pan_desktop"
"swipe3+right" = "pan_desktop"
"swipe3+up"    = "launcher"
"swipe3+down"  = "toggle_tray"
"swipe4+left"  = "move_to_view:prev"
"swipe4+right" = "move_to_view:next"
#"pinch3+in"   = "calm_all"
```

Names are `swipe<2..5>+left|right|up|down` and `pinch<2..5>+in|out`. The action
vocabulary is the same one `[binds]` uses, plus `pan_desktop`, which only makes
sense as a gesture: it hands the camera to your fingers and pans live, settling
on a desktop when they lift. Bind it to **both** horizontal directions — it is
one gesture, not two.

A finger count with nothing bound is left alone entirely, so a client that
understands gestures itself (pinch-to-zoom in a browser) still gets them.

## wallpaper

An array of layers, drawn back to front, each scrolling at its own rate as the
camera moves across the strip.

```toml
[[wallpaper]]
path   = "~/Pictures/sky.jpg"
fit    = "pan"        # "cover" | "contain" | "pan" | "video"
#zoom  = 1.5          # "pan" only: more travel, slightly softer
#pan_crop = 0.2       # "pan" only: how much height may be given up for travel

[[wallpaper]]
path   = "~/Videos/rain.mp4"
fit    = "video"
#fps   = 30           # "video" only: cap the presentation rate
#output = "HDMI-A-1"  # this layer belongs to one monitor
```

| `fit` | What it does |
|---|---|
| `cover` | fills the screen, crops the overflow, static (the default) |
| `contain` | shows the whole image, letterboxed, static |
| `pan` | a background you walk across: the image scrolls from its left edge on desktop 0 to its right edge on the last one |
| `video` | a looping clip, any format ffmpeg decodes, scaled to cover |

Video decodes on its own thread in software; playback pauses whenever a
fullscreen window covers it, and `fps` trims CPU further on weak hardware.

### One wallpaper per monitor

`output` names the screen a layer is for, spelled as fwm logs it (`DP-1`,
`HDMI-A-1`, `eDP-1` — `fwmctl outputs` lists them). A monitor named anywhere in
the array shows **only** the layers naming it; every other monitor shows only
the layers that name none. So the common shape — one wallpaper everywhere, one
screen that differs — is two tables, and the general image does not also sit
underneath the special one:

```toml
[[wallpaper]]
path   = "~/Pictures/sky.jpg"     # every screen without an entry of its own

[[wallpaper]]
path   = "~/Pictures/desk.jpg"
output = "HDMI-A-1"               # …except this one
```

A layer naming a monitor that is not plugged in is simply not built, and comes
back with the screen. Panning is per monitor as well: each screen walks its own
image with its own camera.

The UI palette (`color_source = "wallpaper"`) is per monitor too: each screen's
tray, window frames and panels are derived from the image that screen is
actually showing, so an accent lifted from a bright picture never lands on the
dark one next door. What is not tied to a screen — the launcher, the ring, the
OSD, and what `fwmctl theme` prints — opens where the hand is and takes the
palette of the monitor the pointer is on.

## wallpaper_gen

```toml
[wallpaper_gen]
enabled = true
```

What the desktop looks like when nothing else has said. fwm draws itself a
layered horizon — a sky, a glow where `[sun]` puts the light, and two to four
ranges receding into haze — sized to each screen and panning over the desktops
like any other wallpaper. It exists because a compositor whose first frame is
black looks broken rather than empty.

The seed decides the composition and not merely the palette: how many ranges
there are, how much of the frame is sky, how they are spaced under the horizon,
whether the land is rolling dunes or jagged alps and how tall it stands, how
far the distance is lost to haze, what the sky is doing, whether the sun's own
disc is above the skyline, and whether the nearest layer is land or a sheet of
water with the light broken up on it. At night — which is the sun's call, not
the seed's, so the wallpaper never contradicts the shadows the windows cast —
there are stars.

fwm's badge is always in the picture. Where a seed put a body in the sky, the
badge is that body: it stands where the light is, glows, and is cut by the
skyline like anything else at that distance. Where a seed left the sky empty,
the badge is drawn small and faint in the top corner instead. The corner one is
part of the picture rather than pinned to the glass, so it travels with the sky
as the desktops go by — the sky layer has the least parallax of any of them, so
the drift is slight.

It is a floor, not a default: one `[[wallpaper]]` layer, or one image chosen in
the picker, and the generator never runs. `enabled = false` goes back to black.

Everything about the picture comes from one 64-bit seed drawn at every start
and never written down — the same seed for every monitor, so two screens side
by side show one landscape, and the same seed after a hotplug, so plugging a
screen in does not silently redraw the desktop. It cannot be pinned to the
config. What it can be is rerolled: the `wallpaper_reroll` action draws a new
one and cross-fades into it over `[decor] wallpaper_fade_ms`, which is the
answer to a landscape you do not like, since there is no way back to one you
did. The seed is logged at start if you want to know which one you had.

With `color_source = "wallpaper"` the palette follows the generated picture, so
the accent is somewhere new at every login. Nothing is sampled here — the
generator hands the theme the colours it chose out of its own table.

## wallpaper_picker

```toml
[wallpaper_picker]
dir = "~/Pictures"
fps = 30.0     # base fps cap for videos chosen through the picker
```

What `wallpaper_picker` (`Super+Shift+P`) browses. A picked image is remembered
and applied over the configured one on every load, so a reload keeps it rather
than snapping back.

With one monitor the pick is the whole desktop's, remembered in
`~/.local/state/fwm/wallpaper`. With two or more it lands on the screen you are
on and is remembered per monitor, in `~/.local/state/fwm/wallpaper.HDMI-A-1` —
so the other screen keeps its image, and a screen that is currently dark still
gets its own back when it returns. Deleting the file forgets the pick and the
`[[wallpaper]]` layers stand again.

The first row is not a file: **Solar system** — see [space](#space). It is
remembered the same way, as `fwm:space` in place of a path.

## space

```toml
[space]
star     = "sun"      # sun red_giant blue_giant white_dwarf pulsar black_hole
planets  = ["terra", "ochre", "saturn", "ice", "lava",
            "ocean", "neptune", "titan", "selva", "jupiter"]
fps      = 30.0       # 5..120, while something happens
calm_fps = 30.0       # while nothing does; at most fps
scale    = 1.0        # 0.2..1, of the screen's resolution
exposure = 1.0
speed    = 1.0        # 0 stops the orbits; births, flights and explosions keep their time
```

A wallpaper that is a living solar system. Each desktop is a planet on its own
orbit round a star, each window a moon of the planet its desktop is — the same
count as the desktop pill shows.

- **Switching desktop** flies the camera off one planet, over the plane of the
  orbits, to the next.
- **Focusing a window** flies it to that window's moon, close up, with its
  planet behind. The angle is picked fresh every time, with the star to one
  side; the camera then rides the moon round its orbit.
- **Opening a window** condenses a moon out of a contracting shell of light, in
  view; the camera flies to it once it is born.
- **Closing the focused window** backs the camera off to the planet, the moon
  goes up — fireball, shockwave, glowing debris, smoke that thins away — and a
  few seconds later the camera follows the focus on. An unfocused window's moon
  just explodes where it is.
- **Changing `planets` or `star`** and reloading swaps them where they stand: a
  planet by a glowing wave running pole to pole, the star by collapsing into a
  flash and growing the new one out of it.

It is chosen in the [wallpaper picker](#wallpaper_picker) — **Solar system**,
the first row, marked with a ringed planet — for the screen you are on, and
drawn over that screen's wallpaper, which stays underneath untouched for the
day an image is picked again.

Under a fullscreen window it sleeps: nothing is drawn or computed. Whatever
happened meanwhile — windows opened, closed, moved — is simply there when it
wakes, with no explosions replayed.

It is the most expensive thing fwm draws: at full resolution, 1080p, about 9 ms
a frame on a mid-range GPU (an RX 570). `calm_fps` is the rate while nothing
happens but the planets turning, `fps` while the camera flies, a moon is born or
explodes, or a planet or the star swaps. They are the same out of the box: at
15 the turning visibly steps.
`scale` below 1 draws it at a fraction of the resolution and stretches it back
up — at `0.5` a quarter of the cost, and visibly softer: stars blur into dots. The first time it is
drawn — and after Mesa or fwm is updated — the shader takes a few seconds to
build; that happens on a thread of its own, and the wallpaper under it shows
until it is ready.

Needs the GLES2 renderer; on Vulkan or pixman the row is not offered.
`tools/space-render.c` draws it to a PNG without a compositor.

## cava

The audio visualiser: a row of spectrum bars fed by loopback capture of whatever
is playing, with no external `cava` process.

```toml
[cava]
mode        = "both"    # "off" | "visual" | "physical" | "both"
bars        = 48        # 2..128
height      = 160.0     # px the loudest band reaches
gap         = 3.0
sensitivity = 1.0
smoothing   = 0.75      # bar fall inertia, 0..0.99
push        = 1.0       # physical bar height vs. the drawn one
opacity     = 0.85
min_hz      = 40.0
max_hz      = 12000.0
```

The two halves of `mode` are independent: `visual` draws bars that never touch a
window, `physical` makes them real but invisible — a row of solid bodies along
the floor that windows stand on and get thrown by. `both` is the point of the
feature. Pushing only works on a desktop in physics mode.

Every monitor gets its own row, standing on the floor of the desktop it shows,
so windows dance on both screens at once. Each row is coloured from its own
monitor's wallpaper, and never rises past the top of that monitor. With
[`[physics] solid_bars`](#physics) the floor sits on top of a bottom dock, and the
drawn bars stand there too, on the same line the windows are pushed from.

Every knob is live: `fwmctl set cava.push 2` while the music plays. `bars` is the
exception — it rebuilds every bar body, so it takes a reload (the capture keeps
running through it).

## grass

A strip of grass along the bottom of every monitor, standing on the line a
window comes to rest on. Decoration only — it does not touch the windows.

```toml
[grass]
enabled    = true
height     = 100.0     # px the tallest blades reach — the size knob
density    = 42.0      # blades per 100px of width, 1..200
width      = 5.0       # px across the base of a front-row blade
opacity    = 1.0
color      = "#4f7a34"
wind       = 0.35      # 0..2; 0 is a still lawn
wind_speed = 260.0     # px/s the gusts travel
fps        = 24.0      # repaint ceiling while it sways
```

Every monitor grows its own patch, sized to its own width and rooted on its own
bottom edge, which is where the floor of the desktop it shows is — on a
mixed-resolution setup the shorter screen's grass is not left floating.

Windows standing in the strip bend it. A blade under a window's lower edge is
held down far enough for its tip to fit under it — so a window coming down lays
the blades over further and further, and lifting it lets them stand straight back
up. A window moving sideways combs them the way it is going, and one sitting
still pushes the blades under it out toward its nearer edge. Both the grass and
the wind are switchable from the [modes menu](interface.md#modes), which
remembers the choice and wires the two rows together.

Each blade is a spring: the wind is two travelling waves and a slow swell, and
every blade meets it with its own stiffness and its own phase, so the patch
bends in gusts rather than as one sheet. Blades at the back are sheltered by the
ones in front, and a blade bent over gets lower rather than longer.

Wind costs what any animation costs, and the cost is the repaint: the whole
strip is redrawn, and cairo charges by the blade — about 3.3ms for 540 blades,
5ms for the 800 a 1920-wide screen carries. At `fps = 24` that is roughly a
tenth of a core, continuously.

Three dials if that is too much, in the order worth trying: `fps` (15 is still
smooth for something this slow, and costs about half of 24), `density` (the cost
is per blade, so it is linear), and `wind = 0`, which is free — the strip goes back
to a still picture drawn once and the compositor idles again.

The wind never keeps the compositor at the full tick rate: it drives the tick at
`fps` instead, so nothing else in the simulation is woken 60 times a second to
feed it. A repaint is also skipped whenever no blade has moved half a pixel
since the last one, and the whole thing stops under a fullscreen window — the
same condition that pauses a video wallpaper.

Everything but `color` is live: `fwmctl set grass.wind 0.9`. The knobs that
decide the blades themselves — `height`, `density`, `width` — re-grow the patch,
so the lawn is reshuffled; the rest are applied to the patch already there.

## sidebar

A column of text down the right edge of every monitor, written straight onto the
wallpaper: no panel behind it, the windows above it. What it says is up to you —
the machine's readouts, a command's output, or just words.

```toml
[sidebar]
enabled  = true
width    = 0.10            # share of the screen's width at least, 0.03..0.5
font     = "monospace 10"
color    = "#e0e0e0"       # unset: the palette's text colour, which follows the wallpaper
align    = "left"          # or "right", within the column
margin   = 16              # px between the text and the column's edges
shadow   = true            # a dark copy under the letters, for a light wallpaper
shadow_color   = "#00000099"   # unset: black at 0.6 of the text's opacity
line_spacing   = 1.2           # x the font's height; unset = the font's own
letter_spacing = 1             # px between letters, may be negative
interval = 2.0             # seconds between runs of the commands, floor 0.5
lines = [
  "<b>ilu@void</b>",
  "",
  "CPU   {cpu}",
  "RAM   {ram}",
  "GPU   {gpu}",
  "TEMP  {temp}",
  "NET   {net}",
  "",
  "<b>disks</b>",
  "{disks}",
]
temp  = "sensors | awk '/Tctl/ {print $2}'"
disks = "df -h / /home | tail -n +2"
```

Each entry of `lines` is one line of the column. `{name}` in it is replaced by a
readout: one of the five built-ins of [`[stats]`](interface.md#the-stats-menu) —
`cpu`, `ram`, `gpu`, `bat`, `net` — or any other key in the table, which is a
shell command, and **everything** it prints stands in for it, every line. `{{`
and `}}` are a literal brace. A name that is neither is reported as a config
problem.

`font` is a Pango font description: family, then any of the style words, then
the size — `"JetBrains Mono Bold 11"`, `"Iosevka Light Italic 10"`; `fc-list`
lists the families. `color` takes `#RRGGBBAA` for see-through text.

Pango markup works within a line — `<b>`, `<i>`, `<span color="#ff8800">`,
`<span size="large">`, `<u>`, `<s>`, `<span alpha="60%">`, `<span
letter_spacing="2048">`. What a line says for itself beats the table's own
setting. A command's output is always taken as plain text, so an
`&` or a `<` in it never breaks the line; a line whose own markup does not parse
is shown exactly as written.

Commands are run the way the stats pill runs them: one at a time each, in their
own process group, killed after five seconds without an answer, never blocking
the compositor. Only what the lines mention is sampled, and nothing at all while
the sidebar is off. The column starts below the tray. A reload applies
everything.

`width` is the column's floor, not its size: a line longer than that widens it,
so the same config reads the same on a 1920 screen and a 1366 one. The column
grows and does not shrink back while the font and margin stay, or a readout
losing a digit would shift every line; only what will not fit in half the
screen wraps.

Pairs with `[stats] enabled = false`, which takes the tray's pill away.

## orb

An object that drifts over the wallpaper, under the windows, and says how the
machine is doing: a level of liquid, a ring round its edge, a glow and a number.
Off by default. It is a picture the compositor moves, not a physics body — it
does not push windows and a tiling desktop is not disturbed by it. While it
moves it keeps the frame loop running (set `drift = false`, `spin = 0` and
`wave_speed = 0` and it idles again).

```toml
[orb]
enabled = true
output  = ""             # which monitor, by name (`fwmctl outputs`); "" = the primary one
size    = 140            # px across, 60..500
shape   = "flower"       # circle | flower | squircle | polygon | star
petals  = 8              # lobes or corners, 3..16
depth   = 0.08           # how far a flower's or star's lobes cut in, 0..0.45
spin    = 0              # degrees a second the shape turns

fill    = "ram"          # the level of liquid
ring    = "cpu"          # the arc round the edge, from the top, clockwise
glow    = "gpu"          # the halo: calm, then hot as the readout climbs
center  = "cpu"          # the number in the middle; any readout, as text

fill_color   = "#7aa2f7" # unset: the palette's accent, so it follows the wallpaper
ring_color   = "#7aa2f7"
back_color   = "#1a1b26aa"
border_color = "#c0caf555"
text_color   = "#c0caf5"
glow_color   = "#ff6a3d" # what the halo turns into at 100%
border_width = 2
ring_width   = 6
opacity      = 1.0
font         = "sans Bold"   # family and style; the size is the orb's own

waves      = 2           # surfaces of the liquid, 1..3, each fainter
wave_amp   = 6           # px
wave_len   = 0.8         # share of the size one crest takes
wave_speed = 0.35        # crests a second; 0 = a still surface
slosh      = 1.0         # how far a knock tips the liquid, 0..2

drift   = true
speed   = 20             # px/s it keeps while weightless
gravity = 0              # px/s^2 down; with it, it falls and bounces
bounce  = 0.8            # share of its speed kept off a wall (with gravity)

temp = "sensors | awk '/Tctl/ {print $2+0}'"   # a command of its own
```

`fill`, `ring` and `glow` need a readout that is a share of something: `cpu`,
`ram`, `gpu`, `bat`, or a command whose output **starts with a number** (0..100;
`42` and `42%` both do). `net` and anything that starts with a letter has no
level to draw, and that slot is left out; `center` takes any readout as text.
An empty string turns a slot off. A name that is neither built in nor defined in
the table is reported as a config problem. Commands run the way
[`[sidebar]`](#sidebar)'s do. The orb lives on `output` — the primary monitor when
it is empty or names one that is not plugged in — and stays below the tray.

## liquids

Experimental. A liquid on the desktop, poured from a bucket: the modes menu's
**Liquids** row opens the list of liquids, and clicking one puts a bucket of it in
your hand — left button pours, right drains, Escape puts it down (see
[The interface](interface.md#the-liquids-menu-and-the-bucket)). Or from the
command line:

```console
$ fwmctl liquid pour          # a quarter of the budget, under the pointer
$ fwmctl liquid pour 6000     # ...or that many particles
$ fwmctl liquid clear
```

```toml
[liquids]
enabled   = false
particles = 30000     # the most one desktop may hold — and the cost
spacing   = 6.0       # px between particles at rest; reload-only
viscosity = 60.0      # px²/s: tens is water, hundreds oil, thousands honey
tension   = 30.0      # px: drops under this stay round; 0 is no surface
color     = "#3a8be0cc"
threads   = 0         # a step split across this many; 0 = one per core
window_density = 0.5  # a normal window against water: under 1 it floats
refraction = true     # what is behind shows through it, bent at its surface
```

It is laws and nothing else: inertia, gravity, an incompressible pressure,
viscosity and surface tension (src/liquid.h). Nothing in it knows what a splash
or a ball is. Poured with gravity on, a blob falls, flattens on the floor,
throws a sheet up the far wall and sloshes; switch gravity off with super+g and
whatever was moving keeps moving while its surface pulls it into balls; switch
it back on and they fall. Its gravity is the gravity a window on that desktop
feels — the `[physics.<name>]` profile and the switch.

Particles are how it is computed; on screen it is one body, cut from a smooth
field the particles are blurred into, so close particles melt together and a
lone one is a drop. It is thin and clear just under its surface and deeper,
darker and more solid further in, with a bright edge lit from above and to
the left. Where it is torn apart fast — a splash landing, a wave breaking, a
sheet thrown off a window — it takes air in and comes up white, and the foam
fades over a second or so; it is only a picture and moves nothing. With
`refraction` on, what stands behind it — the wallpaper and the windows in the
back plane — shows through the thin water at its surface, pushed aside by its
slant; that draws the desktop under it once more every time the liquid is
drawn.

Up to eight liquids share a desktop, each particle staying the liquid it was
poured as. Nothing tells them to lie in layers: the pressure is solved with
every cell as heavy as the liquids in it, so a heavier one sinks under a
lighter one the way a stone sinks in water — honey goes to the bottom, oil comes
up to the top, mercury sinks through all of them. Where they are churned
together, drops of one inside another come out of it at the speed their
weight against the liquid around them is held back by its thickness (Stokes),
so a swirl of oil and water clears into two layers over some tens of seconds —
more slowly the thicker the liquid the drops have to cross. Each has its own
thickness; the surface's pull against air is `tension` for all of them, and
there is none between two liquids. On screen each is its own colour, mixed
where they meet.

The liquids to pick in the liquids menu are water, the ones made there, and
these ready-made ones — `[[liquid]]` tables, or with none in the config, oil,
honey, milk, coffee, wine, syrup, brine, spirit, slime, tar, lava and mercury:

```toml
[[liquid]]
name      = "Brine"
color     = "#2F9C8FBF"   # alpha is how see-through
viscosity = 70            # px²/s, as [liquids] viscosity
density   = 1.2           # against water
```

Thickness here is not the real thing's: water to tar is ten thousand times in
life, and a thickness is worked out a step at a time, so a liquid much thicker
than the built-in tar takes many steps a frame and runs the desktop in slow
motion. Up to 16; one changed in the menu is yours from then on.

The windows on its desktop stand in it, as moving walls: it runs round them
and lies on them, a window dropped in splashes it and raises it by what it
displaces, one dragged through it pushes it along, and one lifted out comes out
dripping — it is let go wherever air can get in behind, the way the walls let
go of it. A desktop holds that much less liquid while a window takes up room in
it; what no longer fits runs over the top.

And it pushes back. A window the physics moves is buoyed up by the weight of
the liquid it displaces: one less dense than the liquid floats, sitting its
density's share of its height under — a normal window, `window_density` 0.5,
half under — and one denser sinks, slowed by what it has to push aside. A wave
lifts it, a current carries it, a window spun in it is turned by it, and with
gravity off nothing holds it up but nothing pulls it down either. A liquid made
denser in the liquids menu holds the same window higher. What a window is made
of is its [material](#materials). The pressure on a window is solved for
together with the pressure in the liquid, which is what lets a window far
lighter than the water it lands in float rather than be thrown out of it. A
window that is pinned, tiled, on a floating desktop or in your hand is held:
it moves the liquid and the liquid does not move it. A settled pool keeps
holding up what floats on it without being stepped. To a cell: the liquid
takes the pressure on a window's face from the middle of the cell beside it,
so a window floats up to a dozen px higher than Archimedes would have it.

It lies between the back [plane](physics.md#planes) and the middle one: a window
in the middle stands in it, one in front it runs behind, and one at the back it
runs over, drawn on top. Super+ctrl+minus and super+ctrl+equal move a window
between them. Tiles start in front, so a tiling desktop is an aquarium.

One desktop at a time: the liquid stands on the desktop it was first poured on
until it is cleared. It is only stepped while a monitor shows that desktop and
nothing fullscreen covers it, and it stops altogether once it has settled.
While it moves it takes the CPU's cores: a step is split across `threads` of
them, one per core unless that says otherwise — on six, about 1.5ms a step for
12000 particles, 4ms for 30000, and a whole 1080p screen of it keeps up at
60Hz. It runs beside the compositor, never in its way, so the desktop stays
smooth even when the liquid cannot keep up; a big pour sloshes for a while
before it settles, like a big pool would. Drawing it needs the GLES2 renderer.

A desktop holds no more than its own area of liquid, whatever `particles` says:
it cannot be squeezed, so a full desktop refuses more, and a monitor swapped
for a smaller one spills what no longer fits over the top.

Live: `viscosity`, `tension`, `color`, `particles`, `threads`, `window_density`,
`refraction` and `enabled` are all `fwmctl set liquids.*`; switching it off empties it. Picking up a bucket switches
it on for the session. A bucket pours a fifth of `particles` a second. `spacing` is reload-only,
because particles of one size do not become particles of another, and a new one
empties the liquid. `FWM_DEBUG_LIQUID=1` logs what a step costs, once a second.

## sound

Windows knock when they collide. See [The interface](interface.md#collision-sound).

```toml
[sound]
collisions = true
path       = "~/sounds/knock.wav"   # omit for the built-in click
volume     = 0.6
min_speed  = 200.0    # px/s: quieter than this is not worth hearing
max_speed  = 2000.0   # px/s: full volume at and above this
```

`path` takes a WAV (16-bit PCM or 32-bit float, mono or stereo). Anything it
cannot read is reported and the built-in click stands in, so a typo never leaves
the feature silently doing nothing. Volume follows how hard the hit was; heavier
windows knock deeper.

## volume

How the [`volume:`](keybindings.md#volume-the-system-mixer) action talks to your
mixer. **Nothing here is needed on an ordinary machine** — the defaults are
wpctl's, or pactl's where wpctl is not installed, chosen when the config loads
by looking for the binary.

```toml
[volume]
get  = "wpctl get-volume @DEFAULT_AUDIO_SINK@"
set  = "wpctl set-volume @DEFAULT_AUDIO_SINK@ %v%"   # %v = the level to set
mute = "wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle"
max  = 100
```

| Key | Does |
|---|---|
| `get` | prints the current level. A `62%` anywhere in its output is read as the level; failing that, a fraction (`0.62`) is. `MUTED` or `Mute: yes` anywhere in it means muted |
| `set` | puts the level somewhere. `%v` is replaced with the percentage fwm wants; a `set` without one is reported, since it would move the volume to the same place every time |
| `mute` | toggles mute |
| `max` | the loudest `volume:` will go, 1..200. Above 100 needs a mixer that allows it |

Shell commands rather than a PipeWire binding on purpose: fwm does not own the
audio session, and the two things a compositor needs from it — a number to show
and a way to move it — are one line each. The same reasoning as
[`[stats]`](#stats) custom sensors.

`get` runs in the background and never blocks the compositor; it is killed if it
has not answered in five seconds.

## mixer

What [the sound panel](interface.md#the-sound-panel) — the `mixer` action —
lists, and how it moves one application's volume. **Nothing here is needed on an
ordinary machine**: the defaults are pactl's, and pactl answers on a PipeWire
box as readily as on a PulseAudio one.

```toml
[mixer]
list = "pactl list sink-inputs"
set  = "pactl set-sink-input-volume %i %v%"   # %i = the stream, %v = the level
mute = "pactl set-sink-input-mute %i toggle"
step = 5     # percent per detent of the knob
max  = 100
```

| Key | Does |
|---|---|
| `list` | prints what is playing. pactl's `Sink Input #N` blocks are understood — the id, the `Volume:` percentage, `Mute:`, and `application.name` / `application.icon_name` / `application.process.binary` for the row's name and icon |
| `set` | puts one stream's level somewhere. `%i` is the stream, `%v` the percentage; missing either is reported, since one would move nothing and the other would move the wrong thing |
| `mute` | toggles one stream's mute. `%i` is the stream |
| `step` | percent per detent while a row is held, 0.5..50. A fast turn is worth more per detent, exactly as it is everywhere else a knob is read |
| `max` | the loudest the panel will go, 1..200 |

`list` may print one stream per line instead, as
`id<TAB>percent<TAB>muted<TAB>name` — the escape hatch for a machine pactl does
not serve, so an unusual setup is one line of awk rather than a wait for fwm to
grow a backend.

The **master row is not read through `list`**: it is [`[volume]`](#volume)'s
`get`, `set` and `mute`, the same three commands the volume keys use, so the
panel and the keys can never disagree about the machine's own level. wpctl is
not used for the applications even where `[volume]` picked it: `wpctl status` is
a tree drawn for a person to read, and this list has to be parsed.

`list` runs in the background about once a second while the panel is up, never
blocks the compositor, and is killed if it has not answered in five seconds.

## output

Where a monitor sits, how it is driven, and what it starts on. Up to 8 entries.
Without one, a monitor comes up in its preferred mode, is placed to the right of
the screens already there, and takes the lowest free desktop.

```toml
[[output]]
name          = "HDMI-A-1"      # as fwm logs it at startup
mode          = "1920x1080@60"  # refresh optional
scale         = 1.5
transform     = "90"            # normal|90|180|270|flipped|flipped-90|...
x             = 1366            # top-left in layout coordinates; both or neither
y             = 0
desktop       = 3
enabled       = true
adaptive_sync = true            # VRR, if the panel has it
allow_tearing = true            # and this if it has not
```

Every field except `name` is optional, and leaving one out means "as the backend
brought it up" rather than any value fwm could pick — an entry that only moves a
screen must not also force a resolution on it. `fwmctl outputs` lists the names
and every mode each screen offers; `fwmctl output` changes one live.

### When a frame reaches the screen

The last two fields are not about what a monitor shows but about when, and they
answer the same question in opposite directions: a frame is finished before the
display is ready for it, now what.

**`adaptive_sync`** — VRR, sold as FreeSync and G-Sync. The display waits for
the frame rather than the frame waiting for the display, so it arrives early and
arrives whole. When a monitor has this, it is the entire answer and the other
field is not needed. A screen that does not have it says so in the log and keeps
the rest of its entry: a file written for a desktop is carried to a laptop, and
a line about VRR must not cost that laptop its resolution.

**`allow_tearing`** — for the fixed-refresh panel that has no VRR. It permits a
fullscreen client's frame to be put on the glass the moment it is drawn, in the
middle of the display drawing the previous one: above the seam is the old frame,
below it the new one. Up to a full refresh of latency goes, and a horizontal
tear appears whenever the image moves. Competitive players want this trade and
nobody else does, which is why it is off until asked for.

Tearing is permitted, never taken. Three things have to agree before a frame
tears:

1. the monitor allows it,
2. the window is **really** fullscreen — fake fullscreen stops at the tray, and
   the seam would run through fwm's own panel,
3. the client asked for it itself, through `tearing-control-v1`. Games do, by
   way of Mesa, when they are run without vsync.

Nothing else on the desktop can ever tear. If the driver cannot do an async page
flip it refuses the commit, and that frame arrives whole one refresh later —
there is nothing to configure for that and nothing to notice.
