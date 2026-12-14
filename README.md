<p align="center">
  <img src="assets/logo-brackets.svg" width="230" alt="fwm logo">
</p>

<p align="center">
  <a href="https://github.com/iluaii/fwm/actions/workflows/ci.yml">
    <img src="https://github.com/iluaii/fwm/actions/workflows/ci.yml/badge.svg" alt="CI">
  </a>
</p>

<p align="center">
  <b><a href="https://fwm-website.vercel.app">fwm-website.vercel.app</a></b>
</p>

# fwm — a Wayland compositor

A compositor you do not have to assemble. fwm is written in C (wlroots) and has its own shell built in: the launcher, screenshots, the wallpaper picker, the sound panel, the spectrum visualiser, the keybind cheat-sheet and session restore are part of it, so there is no `rofi`, `grim`, `slurp` or `cava` to install alongside — each with its own config language and its own idea of how things should look. All of it is one TOML file. `fwmctl` reads the state, changes any setting live without touching that file, and streams events a script can react to — and where a keybind belongs to an external shell rather than to fwm, it can have it. Multiple monitors, layer-shell and session lock work the way you already expect, and so does XWayland.

I built it because I was tired of gluing a desktop together from ten tools in ten config languages, and of living with the choices of whoever wrote the dotfiles. fwm is my daily driver for everyday work, gaming, and developing fwm itself from inside fwm — because the fastest way to make a compositor stable is to have to rely on it.

Ten desktops sit on one continuous strip that is scrolled across rather than switched between, and each desktop chooses for itself whether it is BSP tiling, plain floating, or physics — where windows are physical objects with **mass, momentum, inertia and velocity**, simulated by a real rigid-body engine ([Box2D](https://box2d.org/) v3). Drag a window and throw it: it slides, bounces off walls, stacks under gravity, and comes to rest like a real object.

The name is *physics window manager*, with the `ph` spelled the short way. fwm started as a physics experiment and has outgrown it — physics is now one of the three things a desktop can be — but kept the name.

This is the primary, actively developed version. The legacy X11 version lives on the [`x11`](https://github.com/iluaii/fwm/tree/x11) branch and is no longer supported.

## 📚 Documentation

The site is [fwm-website.vercel.app](https://fwm-website.vercel.app). This page
is the tour. The manual is in [`docs/`](docs/):

| | |
|---|---|
| [Getting started](docs/getting-started.md) | build, install, start a session, the first five minutes |
| [Configuration](docs/configuration.md) | every section of `config.toml`, key by key |
| [Keybindings and actions](docs/keybindings.md) | the defaults, the full action vocabulary, modes, mouse, gestures |
| [Physics](docs/physics.md) | how the simulation works, its units, its limits |
| [The interface](docs/interface.md) | tray, modes menu, stats menu, launcher, radial menu, sound panel, desktop strip, picker, visualiser, sound |
| [fwmctl and the IPC](docs/fwmctl.md) | reading state, live settings, events, scripting |
| [Troubleshooting](docs/troubleshooting.md) | when something does not work |
| [Architecture](docs/architecture.md) | for anyone changing the code |

---

## 🎬 Demonstration

Eight clips of about fifteen seconds each, one per idea. They play here on GitHub; everywhere else the caption below each one is a link to the same file in [`assets/demo/`](assets/demo), which is where they live in the repository.

<table>
<tr>
<td width="50%">

https://github.com/user-attachments/assets/e7921713-8b8e-4d47-baed-73d5c3c0f891

**[Tiling](assets/demo/tiling.mp4)** — the BSP layout, splits, and windows springing into place, then a tile carried out of it: it rounds off into a drop on the way out and spreads back to the edges of a slot when it is put down. Tiling here is a property of the desktop, so the same windows go back to being physical objects when it is switched off.

</td>
<td width="50%">

https://github.com/user-attachments/assets/05d21e85-6169-4acf-a2dc-346e368c964e

**[Camera and desktops](assets/demo/camera-scroll.mp4)** — the world is one strip of ten desktops and the screen is a window onto it, so moving between them is a pan rather than a cut, and it can be scrolled freely mid-way.

</td>
</tr>
<tr>
<td width="50%">

https://github.com/user-attachments/assets/7480adff-5140-47df-93c5-f48452a3690f

**[Launcher and wallpaper picker](assets/demo/launcher-wallpaper-picker.mp4)** — the built-in app launcher, and picking a wallpaper (stills or video) without leaving the compositor.

</td>
<td width="50%">

https://github.com/user-attachments/assets/110f6607-13c5-41a7-aaf3-b653759b326c

**[Status strip, desktops and modes](assets/demo/tray-desktops-modes.mp4)** — the strip each monitor gets, the desktop dots, and the two menus behind it: the stats pill, where each readout is switched on or off, and the modes menu, where tiling, floating, gravity, sound, the visualiser, the grass and the rest are toggled from one place.

</td>
</tr>
<tr>
<td width="50%">

https://github.com/user-attachments/assets/0e50334e-264a-4588-b52c-8fe880958ee5

**[The desktop strip in 3D](assets/demo/3d-mode.mp4)** — `expo`, then `z` for the wider view: the desktops become cards on a ring you can fly around, click into, and drag windows between.

</td>
<td width="50%">

https://github.com/user-attachments/assets/1b9550eb-0b91-417c-811c-852cc5f01381

**[Physics, gravity and free rotation](assets/demo/physics-gravity-rotate.mp4)** — windows thrown, stacked under gravity, and one handed to the simulation with `Super+R` so it tumbles off the walls corner-first.

</td>
</tr>
<tr>
<td width="50%">

https://github.com/user-attachments/assets/5a890fa4-67c8-488d-bc63-9555375ed031

**[Breakable windows](assets/demo/breakable.mp4)** — switched on in the modes menu, never from the config: one window thrown hard enough into another destroys it. Damage is a single hit rather than a tally, so what survives a collision is unharmed by it, and every session starts with this off again.

</td>
<td width="50%">

https://github.com/user-attachments/assets/11c329e5-b3ff-4c3a-a595-ebc31ae2a2d4

**[Grass and wind](assets/demo/grass.mp4)** — a lawn along the bottom edge of the monitor, standing where that monitor's floor is, with gusts travelling across it. Grass and wind are separate switches, so the lawn can stand still without being turned off.

</td>
</tr>
</table>

## Try it without leaving your session

fwm runs nested — as a window inside the compositor you are already using — so
looking at it costs nothing and nobody has to log out of anything:

```sh
WLR_BACKENDS=wayland ./build/fwm   # inside a Wayland session
WLR_BACKENDS=x11 ./build/fwm       # inside an X11 one
```

On Arch that is the whole thing from nothing, by way of [`fwm-git`](https://aur.archlinux.org/packages/fwm-git):

```sh
yay -S fwm-git && WLR_BACKENDS=wayland fwm
```

Throw the windows around with the mouse. Keybinds are the one thing a nested run
cannot show you — the outer compositor claims them first — and everything else
behaves. [Getting started](docs/getting-started.md) has the real session when the
window stops being enough, and [Build](#build-manual) has it without a package
manager.

## Features

### Physics
- **Real rigid-body simulation** — powered by Box2D: impulse-based collisions, proper mass ratios, resting contact and sleeping. No hand-rolled solver artifacts.
- **Drag to throw** — velocity is sampled over the last frames, a quick flick sends windows flying naturally.
- **Gravity modes** — cycle `Super+G` between zero-g, space mode, and Earth gravity (9.8 m/s² at the compositor's 100 px/m scale). Windows fall, thud, and stack on the floor.
- **Realistic feel** — dull heavy bounces (restitution 0.3), contact friction, no mid-air braking under gravity; long weighty glides in zero-g.
- **One speed limit, and walls that hold** — nothing dynamic outruns `max_throw_speed`, so a shove can never outrun the hardest deliberate throw and no window covers more than a fraction of its own width per step. Walls are swept against (continuous collision) and measured to contain a throw at 96 000 px/s — fifty times the default cap. What that bound buys, and where a very fast *drag* still outruns the windows it is pushing, is in [docs/physics.md](docs/physics.md#speed).
- **Free rotation** (`Super+R`, experimental) — hands a window's rotation to the simulation: the collision box turns with the picture, so it tumbles off the walls and shoves its neighbours corner-first. See below for how it is spun.
- **Per-window toggles** — pin (`Super+P`), collision off (`Super+N`), calm everything (`Super+Shift+C`).
- **What a window is made of** — `[[rule]]` sets `mass`, `bounce`, `friction`, `gravity`, `hardness` and `toughness` per window, so a video player can be eight times as heavy as a terminal and a terminal can be a balloon that drifts upward. The properties travel with the window, not with where it happens to be.
- **Breakable windows** — a single hard enough collision destroys a window: `damage(A→B) = mass(A) · (speed / hp_break_speed)² · hardness(A)` against `hp(B) = mass(B) · toughness(B)`. Damage is never accumulated, so anything that survives a hit is unharmed by it, and walls never deal it — otherwise everything dropped on the floor would shatter. There is deliberately **no config key to switch it on**: it is the one mode that can lose unsaved work, so it lives in the modes menu ("Breakable"), applies to the session you turned it on in, and is never written to disk. Windows are *asked* to close, so a client with something to save still gets to put up its dialog.
- **Bars can be solid** — `solid_bars` makes the space a layer-shell bar reserved into floor and ceiling, so a window cannot be thrown behind waybar. fwm's own strip floats above the windows either way.
- **Physics per desktop** — a `[physics.<name>]` profile writes gravity, friction, restitution or density and names the desktops it applies to. Desktop 4 on the moon, desktop 8 underwater; drag a window across the edge and it changes as it goes. `Super+G` remains the master switch, and what it cycles through is `gravity_steps` in the config.

### Free rotation (experimental)

`Super+R` does not spin a window so much as let go of it: the press itself is a
nudge of about a quarter turn. The spinning comes from what you do with the
window afterwards.

Dragged, a spinning window hangs from the point you took hold of, the way a real
object held there would. Take it by a corner and it swings behind your hand,
settles hanging straight down if gravity is on, and whirls when you flick your
wrist; take it dead center and it does not swing at all. Stirring the mouse in
circles winds it up further, and it keeps whatever spin it had when you let go.
`spin_all` does the same for every window at once (unbound by default).

A window keeps playing while it turns. A window that is a single surface is
rotated straight from the texture the client just drew, at no cost at all;
anything else — and that includes plenty of ordinary clients, which draw
through a subsurface without ever showing one — is flattened into a picture
that is retaken whenever the client draws, capped at 30 times a second. Either
way the client keeps receiving frame callbacks while it is hidden, so it keeps
drawing. `effects.live = 0` turns all of that off and goes back to a still
frame refreshed a few times a second, for hardware that would rather not pay.

One thing does not change: a window is only as free to turn as the room around
it. One whose diagonal is taller than the screen wedges against the floor and
ceiling instead of coming round.

**Turning one by hand.** Bind `twist` in `[mouse]` — say
`"super+ctrl+left" = "twist"` — and a window follows the angle from its own
centre to the cursor. Stir and it winds up; let go and it keeps spinning at the
rate your hand was turning it.

### World

A window should have more room to fly than one screen. That is where the ten
desktops come from: not ten boxes to sort windows into, but one strip ten
screens wide that the camera travels along, with every window holding an
absolute position in it. The edge of a desktop is a coordinate, not a wall —
which is why a thrown window crosses one under its own momentum, and why what
it finds on the other side can be a different gravity.

- **10 virtual desktops** on one continuous strip — the world is 10 screens wide, windows keep absolute positions.
- **Three modes per desktop** — BSP tiling (default), physics (`Super+T`), and floating (`Super+Alt+Space`), where windows stay exactly where you drop them and overlap freely, like an ordinary desktop environment. Each desktop picks its own.
- **Smooth camera** — scroll with `Super+H`/`Super+L` (hold to repeat), jump with `Super+1`…`0`.
- **A window opens where you asked for it** — not where you happen to be standing when it finally appears. The desktop is taken at the moment of the launch and kept against the process, so Steam started on desktop 2 and read about on desktop 1 while it loads still arrives on 2. Any descendant of the launch counts, since everything worth starting is a script that starts something else, and the claim expires after two minutes so a window opened by hand much later follows the camera like anything else. A `[[rule]] desktop` still outranks it.
- **Send windows across** — `Super+Shift+1`…`0`. Under physics and floating you can also just drag a window past the screen edge; a tiled window's geometry belongs to the layout, so this is the way out of tiling.
- **Parallax wallpaper** — multi-layer background images (PNG/JPEG/WebP) that scroll as you move across desktops. `pan` mode turns one large image into a world you walk across, and `output` gives a monitor a wallpaper of its own.
- **Animated wallpaper** — set a video (`fit = "video"`, any format ffmpeg decodes) as a looping background. Software decode on a dedicated thread; the compositor renders at the clip's fps rather than a fixed 60, and playback pauses whenever a fullscreen window covers it. A per-layer `fps` cap trims CPU further on weak hardware.

### Tiling (Hyprland-style)
- **Per-desktop BSP tiling** — toggle `Super+T`; dwindle-style splits along the longer side.
- **Smooth tile animations** — windows glide into their slots (~250 ms, configurable) instead of teleporting.
- **Configurable gaps** — inner (`gaps_in`) and outer (`gaps_out`).
- **Keyboard control** — directional focus (`Super+Arrows`), move window (`Super+Shift+Arrows`), flip split orientation (`Super+S`).
- **Pick a tile up** — `Super+Drag` takes the window out of the layout the moment the hand moves; the slot closes behind it and the window is free. It comes off at one size whatever column it sat in (`[tiling] pickup`), rather than handing you a full-height tile to carry. Drop it beside another one — the side of that window your cursor is nearest is the side it lands on — or carry it into the edge of the screen and onto another desktop, or onto a physics desktop, where it just stays free.
- **Carried as a drop** — with `effects.droplet` the window rounds off at the corners on its way out of the layout and is carried as a drop, wobbling on the drag springs it already has; put down, it lands where the cursor let go and spreads out to the edges of its new slot, near corners first. `0` disables the shape without touching the resize.
- **Resize from anywhere in the window** — `Super+RightDrag` moves the dividers along the two edges nearest your hand (instant, no animation lag), so there is no seam to aim at. A window that refuses to shrink past its own minimum stops the divider there instead of letting its neighbour slide underneath it.
- **Swap two tiles** — `Super+Shift+Drag`. All of these are `[mouse]` binds like any other; see below.

### Keyboard and mouse
- **The mouse is a bind table too** — `[mouse]` says what a drag with a modifier does: `move`, `move_nocollide`, `resize`, `swap`, `twist`, or any `[binds]` action fired on the press. The defaults are the combinations that used to be hard-coded, so deleting the section changes nothing.
- **Modes (submaps)** — `[mode.<name>]` is a second keymap you step into with one key, where bare letters mean something (`g` for gravity, `c` for calm). One-shot by default, `sticky = true` to hold it open, Escape always leaves, and the tray shows which mode you are in.

### Touchpad
- **Tap-to-click on by default** — plus the rest of libinput's per-device settings in `[input]`: tap-and-drag, natural scrolling, disable-while-typing, pointer acceleration, scroll and click methods. Applied on hotplug and on `Super+Shift+R`, and silently skipped on a device that cannot do them.

### Touchpad gestures (off until you bind them)
- **Three fingers drag the world** — `pan_desktop`: swipe sideways and the camera goes with your fingers across the desktop strip, live; lift them and it settles on a desktop, or flick and it carries on to the next one.
- **Any action, on any swipe or pinch** — `[gestures]` keys look like `"swipe3+up"` / `"pinch3+in"` and take everything `[binds]` takes, so three fingers up can open the launcher and four sideways can carry the focused window to the next desktop (the only pointer way out of a tiling layout).
- **Nothing is bound by default** — an unclaimed gesture goes to the application under the cursor instead (pointer-gestures-v1), which is where a swipe or a pinch belongs until you say otherwise. The set worth starting from is written out, commented, in `config.toml.example`.
- **Not every touchpad can** — libinput only reports gestures on pads that track each finger separately; look for `gesture` in the `Capabilities` line of `libinput list-devices`. Older semi-MT pads (many `SynPS/2`) show only `pointer` and will never send one. Two-finger scrolling is unaffected.

### Tab-stacks
- **Hyprland-style groups** — stack windows into one slot with a chevron tab bar: `Super+W` toggles a stack, `Super+Shift+W` joins the window below, `Super+Tab` / `Super+Shift+Tab` cycle tabs.

### Built-in overlays
- **App launcher** (`Super+Space`) — fuzzy search over desktop entries with icons, no external `rofi` needed. It matches the way you actually type: the letters in order with gaps allowed (`ffx` finds Firefox), the keywords and the binary as well as the name (`browser` finds it too, so does `nvim`), the name your locale gives the entry, and case and accents folded — so a Russian query in capitals finds a Russian name. What it lists first is what you have been launching, aged by a half-life rather than counted forever, so the list follows habits that change and opens on today's applications rather than on whatever is alphabetically first. Launched windows drop into the world with physics.
- **Radial menu** — a ring of actions around a hub, built for a keyboard knob: turn to walk the ring, press to fire. Petals bloom out of the hub on springs, carry an icon or a glyph, and run anything a keybind can — or hold a ring of their own, which blooms in place of this one, with the hub as the way back up. While it is up the knob chooses petals instead of changing the volume. Configured in `[radial]`; opened by whatever key you give it.
- **Sound panel** — every application that is playing, one row each, with the master at the top: the `mixer` action, usually a petal in the ring above. The knob does two things here, which is why it is a list and not a second ring: turning walks it, pressing takes *hold* of a row, and a held row is what turning moves — press again to let go. A click on a bar drops the volume where you clicked. The rows come from `[mixer]` (pactl by default) and the master from `[volume]`, so the panel and the volume keys can never disagree.
- **Wallpaper picker** (`Super+Shift+P`) — browse a folder and apply an image instantly; the choice is remembered without ever rewriting your config.
- **Screenshots** (`Print`, `Super+Shift+S` for a region) — built in, no `grim`/`slurp` to install. The PNG goes straight to the clipboard, ready to paste; nothing is written to disk. The region shot peels off the screen, tilts and flies away as it is taken, so you can see exactly which pixels were caught.
- **Dial readout** — a `set:` bind (`set:sun.blur+2`) turns any runtime option from a key, and the name, the value and its place in its range appear low on the screen for a second while you turn. Built for a knob: spin it and the steps come faster, in this readout and in every menu the knob drives.
- **Keybind cheat-sheet** (`Super+Shift+/`) — generated from your actual binds, mouse drags and gestures, not a static list. Every bind you have is on it: the ones fwm can name in English are named, and one it cannot is printed as the action itself rather than left out, since a key that does something and appears nowhere is the one you go looking for. Binds that differ only in which desktop they reach are folded into one row (`Super+1…0`), and the sheet is sized to the text it holds.
- **Config never costs you the session** — a broken file falls back to built-in binds and reports the problem in a tray pill; fix it and press `Super+Shift+R` to reload live.
- **Window rules** — `[[rule]]` matches `app_id` / `title` with regexes and decides where a window opens and whether physics touches it.
- **A crash no longer costs your layout** — fwm records which applications are running and on which desktop, and the `fwm-session` wrapper brings them back after an unclean exit. They are relaunched, not resumed.

### Visuals
- **Focus borders** — accent color on the focused window, muted on the rest; colors and width in the config.
- **A sun, and shadows that follow it** — one light over the whole desktop, and every window casts from it. `mode = "clock"` puts it on the wall clock: it comes up in the morning, crosses the sky, and at night there are simply no shadows — nothing is darkened, the light has gone. `mode = "manual"` leaves it where you point it, and `sun_azimuth:+15` / `sun_elevation:-5` are keys that move it (taking hold of it lifts it off the clock where it stands). A window floating over the wallpaper is lit from far away, so its shadow is the same rectangle moved: `length` is what it measures at 45°, a low sun stretches it, and `blur` from 0 upward goes from a hard-edged cast shadow to a soft one. Nothing is drawn where the window is standing, so a terminal at 80% opacity shows the wallpaper through itself rather than its own shadow. See [`[sun]`](docs/configuration.md#sun).
- **Unfocused windows fall back** — `inactive_opacity` dims everything that is not the window you are working in, so focus reads without the border having to shout. Off with `1.0`.
- **Window fade-in** — new windows ease in over ~260 ms (configurable, 0 disables).
- **Impact effects** — windows squash and stretch where they hit; optional camera shake on hard landings.
- **Wobbly windows** — a dragged window goes soft and bends, the way KDE's do. Its shadow goes out while it bends, since a rectangle cannot bend with it. See below.
- **Grass along the bottom** — an optional lawn on the bottom edge of every monitor, standing where that monitor's floor is, drawn as tapering blades shaded by how near the front they are. `wind` sets gusts travelling across it — `0` is a still lawn drawn once and left alone, `0.35` a breeze, past `1` a storm — and `fps` (24 by default) is the cost dial, since the whole strip is repainted while it sways. Grass and wind are separate switches in the modes menu, so the lawn can stand still without being turned off. See [`[grass]`](docs/configuration.md).
- **Rotated and bent windows** — a spinning window is drawn at any angle, not in quarter turns, and a dragged one is drawn through a deforming mesh. wlroots' scene graph is axis-aligned to its bones, so these two draw their own geometry on the renderer's GL context (`src/rotate.c`); everything else stays on the public API.
- **Wallpaper-derived palette** — optionally tint the whole UI toward the wallpaper's dominant hue (`color_source = "wallpaper"`).
- **Minimal tray** — flat chevron-ended islands: focused window + physics readout, desktop indicators, a stats pill, a modes pill, clock. No titlebars anywhere (server-side decorations).
- **Stats pill** — what the machine is doing, in the tray: `CPU 12% • RAM 7.4G • GPU 41% • BAT 87%`. Click it (or bind `stats_menu`) for a switch per readout. See below.
- **Modes pill** — four icons between the desktop indicators and the clock (tiling, floating, gravity, cava), lit when the mode is on. Click it for a menu of ten rows: tiling, floating, gravity, mass, sound, cava, grass, wind, ring (the desktop strip closed into a loop) and breakable. Two of them are segmented controls rather than switches, because they are not on-off things — cava (off / visual / physical) and mass (size / ram: what decides how heavy a window is, its size or how much memory the application is using). The mass and sound choices are remembered in `~/.local/state/fwm/modes` and survive a restart; breakable deliberately is not, and every session starts with windows unbreakable. Fixed width, and dropped rather than squeezed on a screen too narrow to hold it — the clock grows with the locale's date and the desktop island is centred, so something has to give, and losing a pill that is also a keybind beats overlapping the clock.
- **Transparency** — client alpha (e.g. kitty `background_opacity`) is rendered as-is.
- **Fake fullscreen** (`Super+D`) keeps the tray visible; **real fullscreen** (`Super+F`) hides it and covers the whole output.

### The machine's own numbers

The island between the desktop dots and the modes pill. Five sensors are built
in — `cpu` (how much of the last second every core spent working), `ram` (in
use: total minus `MemAvailable`), `gpu` (busy percentage, from `amdgpu` or
`i915`; a card that does not report it is greyed out in the menu rather than
hidden), `bat` (`87%`, or `87%+` while it is charging) and `net` (`↓1.2M ↑340K`,
bytes a second each way).

`bat` reads the machine's own battery and never a peripheral's — a wireless
mouse reports itself as a battery too, and nobody wants their mouse in the
clock. `net` sums the interfaces with real hardware behind them, so a machine
running containers is not counting the same bytes three times through a bridge.
The charge is in the default pill and the network rate is not: a sensor the
machine cannot answer is dropped from the pill outright, so `bat` appears by
itself on a laptop and changes nothing on a desktop, while `net` would change
every tray there is.

**Everything else is yours.** Any key in `[stats]` that is not one of the
table's own settings is a sensor: the key is its name, the value is a shell
command, and its first line of output is what the tray shows. One line per
readout, because a readout that costs four lines of ceremony is a readout
nobody adds — a compositor has no business knowing how to ask PulseAudio for
the volume.

```toml
[stats]
items    = ["cpu", "ram", "gpu", "vol", "mic"]
interval = 2.0
vol = "pactl get-sink-volume @DEFAULT_SINK@ | grep -o '[0-9]*%' | head -1"
mic = "pactl get-source-mute @DEFAULT_SOURCE@ | grep -q yes && echo off || echo on"
```

`items` is the selection *and* the order, and a name in it that is neither
built in nor defined is reported as a config problem rather than quietly left
out — a misspelt sensor and a sensor with nothing to say look identical in a
tray. Nothing here can stall the compositor: a command is started on one frame
and collected on a later one, one run at a time per sensor, in its own process
group, killed if it has not answered in five seconds, so a slow sensor reports
less often instead of piling up processes.

Clicking the pill opens a menu with a switch per readout; unlike the modes pill
beside it, this one ellipsizes rather than being dropped on a narrow screen,
since it is the only way to reach the menu whose switches would make it fit.

### Audio visualiser that windows can stand on

A row of spectrum bars along the bottom of the screen, fed by loopback capture
of whatever is playing. No external `cava` process and nothing to launch — fwm
opens the capture itself and does its own FFT.

The point is the second half. The bars are not a picture: with
`mode = "physical"` or `"both"` each band is a solid, moving body along the
floor, so a window sitting at the bottom of the screen stands **on** the
spectrum, gets thrown by the bass, and lands back down between beats. Windows
dance.

```toml
[cava]
mode = "both"   # off | visual | physical | both
bars = 48
push = 1.0      # how hard it throws things; 0 draws the bars without pushing
```

The two halves are genuinely independent: `"visual"` is a decoration that never
touches a window, and `"physical"` gives you invisible bars — windows jumping to
music with nothing on screen to explain it. Pushing only works on a desktop in
physics mode, since a tiled or floating desktop owns its own geometry, and the
row stands on the floor of the desktop you are looking at.

Every knob is live: `fwmctl set cava.push 2` while the music plays.

It captures through PipeWire or PulseAudio, whichever is actually running — it
probes for the socket and never starts a sound server of its own. That last part
is deliberate: libpulse will happily autospawn a daemon for any client that asks,
and a second sound server fighting the first one for the ALSA device costs you
your audio, not just your bars.

### Windows that knock

Turn `[sound]` on and a collision makes a noise: the harder the hit, the louder
it is, and the heavier the window, the deeper it sounds. Nothing plays while
nothing is colliding — the audio device is opened on the first hit and handed
back a few seconds after the last one.

```toml
[sound]
collisions = true
path       = "~/sounds/knock.wav"   # omit for the built-in click
volume     = 0.6
min_speed  = 200.0    # px/s: a nudge below this is silent
max_speed  = 2000.0   # px/s: full volume at and above this
```

`path` takes a WAV (16-bit PCM or 32-bit float, mono or stereo); anything it
cannot read is reported in the tray and the built-in click stands in, so a typo
never leaves the feature silently doing nothing. There is no sample shipped on
disk: the default click is synthesised — a short noise burst for the contact and
a low decaying sine for the weight behind it.

Also a switch in the modes menu, which remembers it across restarts. Playback
needs libpulse-simple (PipeWire boxes serve that through pipewire-pulse); the
same rule as the visualiser applies — fwm never starts a sound server of its own.

### Wobbly windows

Pick a window up and it goes soft. The window is a lattice of springs rather
than a rectangle: the part you took hold of keeps up with the cursor exactly,
the rest of the sheet arrives late and bends on the way, and shaking it builds a
wobble that keeps going for a beat after your hand stops. Nothing in it reads
how fast you are dragging — the lag is what the springs do on their own, which
is why it swings instead of following.

Grab a window by a corner and the far corner trails by about a tenth of its
width at a brisk drag; grab it dead centre and all four corners trail evenly.
Let go and the wobble rings out in about half a second, after which the window
is rigid again and lands with an ordinary impact dent.

`effects.jelly` scales how far it bends, not how fast — the timing is the same
at every setting, and 0 turns it off. The window stays live as it bends, the
same way a spinning one does. Its focus border is hidden for the duration,
since a rectangle cannot bend along with it. The effect needs the GLES2
renderer.

### Desktop integration
Runs the software you already use: **XWayland** (X11 apps as ordinary physics windows), **layer-shell** (waybar, mako, rofi, swaybg), **ext-session-lock** (hyprlock, swaylock), **idle protocols** (swayidle, no blanking during video — and fwm's own [`[idle]`](docs/configuration.md#idle) timers when nothing else is installed), **xdg-activation**, **screencopy** and **ext-image-copy-capture** (screenshots, screen share — the old protocol for the tools that still speak it, the new one for the portals moving off it), **security-context** (a Flatpak app is never shown the privileged protocols), **gamma-control** (wlsunset), **pointer constraints** (games and mouse-look), **tearing-control** (a fullscreen game may ask for its frames early and torn, on a monitor that allows it), **pointer-gestures** (touchpad swipes and pinches reach the app when fwm has no bind for them), **foreign-toplevel** (taskbars), **ext-workspace** (desktop strips in external bars), **data-control** (clipboard managers), **hyprland-global-shortcuts** (an external shell can own a keybind), plus drag-and-drop and primary selection.

**The screen goes out by itself.** `[idle] blank_after` (ten minutes out of the box) turns the monitors off after that long with no input, and `lock_after` runs whatever `lock` names — swaylock, gtklock, waylock, since fwm serves the session-lock protocol but does not draw a lock screen. Any key, click or touch lights the screens again, and the press that does it is spent on that rather than reaching the window underneath. An idle inhibitor freezes both timers where they stand instead of resetting them, so a film holds the screen for exactly as long as it plays. None of this displaces swayidle: it still works, on its own timers, and `blank_after = 0` hands the whole question back to it. Blanking is not `output_off` — nothing leaves the layout, no desktop is handed back, the pointer does not move, and a screen already dark for another reason is not lit by the next keystroke.

**The battery says something before it stops.** `bat` in the tray is a number you have to be looking at, so [`[battery]`](docs/configuration.md#battery) is the half that comes to you: one line at the bottom of the screen at 15%, a red one at 5%, and optionally a command at the second — `systemctl suspend`, or whatever you would rather it did. Once per discharge, not once a tick: plugging in arms both again, and so does the charge climbing clear of the threshold on its own. It is the same line a screenshot uses to say where it went, and it is deliberately not a notification system — no queue, no history, nothing to click.

**The clipboard survives the window you copied from.** Wayland's selection is a promise by that window to hand the bytes over later, so closing a terminal takes the command you copied out of it with it. fwm reads the text once, while the window is alive, and offers it again when the selection would go empty ([`[clipboard]`](docs/configuration.md#clipboard)) — no `wl-clip-persist` in the session. Text only and capped at `max_kb`: this is for the command you copied, not a silent cache of every image on the clipboard, and it keeps the last thing copied rather than a history. X11's names for the same bytes are offered too, so a paste into an XWayland application works the same way.

**Cursor theme** is chosen rather than left to chance: `XCURSOR_THEME`/`XCURSOR_SIZE` are honoured as named, and with nothing asked for fwm goes looking for an installed theme that actually has the shapes clients ask for (resize arrows, grab hand, crosshair) instead of falling back to wlroots' built-in four. The name it settles on is exported, so GTK and Xwayland load the same one and the pointer keeps its style across windows.

**Multiple monitors** are independent screens sharing one set of ten desktops (the i3 arrangement). Each monitor shows one desktop and switches on its own: a desktop bind moves the screen the pointer is on, and asking for a desktop that is already up on the other monitor trades the two rather than showing it twice — and each strip draws a hollow marker under the desktops the other screens are holding, so which of them will trade is visible before you ask. Every monitor gets its own wallpaper, fitted to its own size, its own status strip reporting its own desktop, and its own desktop strip (`expo`) — opening one leaves the other screen working. Two screens can carry two different wallpapers: put `output = "HDMI-A-1"` on a `[[wallpaper]]` layer, or just use the picker, which sets the screen you are on and remembers each monitor's pick separately. Sending a window to a desktop puts it on whichever monitor is showing it. Monitors can be plugged and unplugged while fwm runs; a new one comes up on the lowest desktop nobody else has.

Where each monitor sits and how it is driven is `[[output]]` in `config.toml` — `name` as fwm logs it, `mode` for the resolution (`"2560x1440@144"`, refresh optional), `scale`, `transform` for rotation, `x`/`y` for the top-left corner, `desktop` for what it comes up on, `enabled = false` to leave one dark, and `adaptive_sync` / `allow_tearing` for [when a frame reaches it](docs/configuration.md#when-a-frame-reaches-the-screen). The monitor at `0,0` is the primary: its size is the size of every desktop, and it is where the welcome and error panels open. Without an entry a monitor comes up in its preferred mode, goes to the right of the ones already there and takes the lowest free desktop. A config reload re-applies the lot, monitors changing places included.

The same settings are live over the socket, which is fwm's `wlr-randr`:

```sh
fwmctl outputs                                    # names, modes, what each offers
fwmctl output HDMI-A-1 mode=2560x1440@144         # resolution and refresh
fwmctl output HDMI-A-1 scale=1.5 transform=90     # HiDPI and rotation
fwmctl output HDMI-A-1 position=1920,0 desktop=3  # where it sits, what it shows
fwmctl output DP-1 adaptive_sync=on               # VRR, where the panel has it
fwmctl output HDMI-A-1 allow_tearing=on           # and the other answer, where it has not
fwmctl output eDP-1 enabled=off                   # put one out
```

Everything in one command is applied together or not at all: the whole change is tested against the hardware first, so a mode a monitor cannot do leaves it running the one it had rather than going black. `mode=` picks from what `fwmctl outputs` lists, and a size that is not on that list is tried as a custom mode. Like `set`, none of it is written to `config.toml` — a reload puts the file's arrangement back.

The desktop's size is the **largest** monitor's, so no screen is ever bigger than the desktop it shows and none of your glass is outside the world. A smaller screen shows that same desktop cropped rather than a differently-shaped one — but only the crop is shared. Each desktop gets the **floor** of whichever monitor is showing it, so windows land on the bottom of the screen you are looking at (the visualiser bars and the grass stand at that same height), and the right edge of that screen is a **fence** windows come to rest against instead of drifting on into the part of the desktop behind the bezel. The fence is not a wall: a window in flight goes through it, because that is how a window crosses to the next desktop. Tiling, fullscreen and where a new window opens are all measured against the monitor rather than the desktop.

**A frame need not wait for the refresh.** A finished frame normally sits until the display asks for it — up to a whole refresh of nothing, which is the latency competitive players talk about. Two settings, per monitor, answer that in opposite directions. `adaptive_sync = true` is VRR (FreeSync, G-Sync): the display waits for the frame instead, so it arrives early and arrives whole, and where a panel has this there is nothing else to think about. `allow_tearing = true` is for the fixed-refresh panel that does not: a fullscreen client's frame goes on the glass the moment it is drawn, mid-scanout, old frame above the seam and new one below. Nothing is ever torn without being asked for three times over — the monitor allows it, the window is really fullscreen rather than fake, and the client itself requested it through `tearing-control-v1`, which is what a game does through Mesa when it runs without vsync. No other window on the desktop can tear, and a driver that cannot do an async flip simply refuses, one frame arriving whole instead.

Known gaps: output scale is applied to the monitor and to client surfaces, but fwm's own chrome (status strip, launcher, expo) is still drawn at logical size and scaled up, so it is soft rather than crisp on a HiDPI screen. No IME (xkb layouts do work). The number of desktops is ten because that is a compile-time constant, not a setting.

### Games under Wine and Proton: exclusive fullscreen and input

A Windows game running under Proton that is set to **exclusive fullscreen** can go black and deaf the first time it stops being the focused window — switch to another desktop, come back, and the screen is black, the game takes no input, and the process sits there burning a core. Clicking it does not bring it back. Elite Dangerous with `FullScreen=1` does exactly this.

It is worth writing down, because it looks like a compositor fault and is not one: it takes both mouse and keyboard away from one game, and follows it across desktops, because it is the game that has stopped listening. It is tracked upstream as [Wine bug 57585](https://bugs.winehq.org/show_bug.cgi?id=57585): alt-tab away from a fullscreen game, come back, and it ignores mouse and keyboard. Wine's X11 driver can hand the input focus over through `WM_TAKE_FOCUS` rather than accepting it directly — a window manager may then only *offer* the focus, and a client that declines never becomes interactive again. Which of the two paths Wine takes is controlled by the `UseTakeFocus` registry value, and the bug asks for it to default to `N` on Linux because the problem is so common.

Two things help, and they fix different halves.

**`UseTakeFocus="N"`** addresses the input side, without giving up exclusive fullscreen. In the game's Proton prefix:

```
[HKCU\Software\Wine\X11 Driver]
"UseTakeFocus"="N"
```

`protontricks <appid> regedit` is the easy way in. This is the upstream workaround for 57585; whether it also brings the picture back depends on the game, since a title that stopped drawing while it was in the background has to recover on its own.

**Borderless** avoids the exchange entirely: the game stays an ordinary window, keeps drawing, and comes back with the desktop. In Elite Dangerous it is Graphics → Display mode → Borderless, or in
`.../compatdata/<appid>/pfx/drive_c/users/steamuser/AppData/Local/Frontier Developments/Elite Dangerous/Options/Graphics/DisplaySettings.xml`:

```xml
<FullScreen>2</FullScreen>   <!-- 0 windowed, 1 exclusive fullscreen, 2 borderless -->
```

Edit it with the game closed — it rewrites the file on exit. Nothing is lost by the change: fwm composites a borderless window that covers the output the same way it composites an exclusive one, and windows fwm considers whole-output fullscreen already get the screen to themselves, status strip included.

---

## Requirements

| Library | Arch package |
|---|---|
| wlroots 0.20 | `wlroots0.20` |
| wayland-server | `wayland` |
| xkbcommon | `libxkbcommon` |
| cairo + pango | `cairo`, `pango` |
| gdk-pixbuf | `gdk-pixbuf2` |
| Box2D 3.x | `box2d` |
| ffmpeg (libav*) — video wallpaper | `ffmpeg` |
| PipeWire and/or PulseAudio — *optional*, `[cava]` visualiser and `[sound]` knocks | `libpipewire`, `libpulse` |
| CMake + pkg-config | `cmake`, `pkgconf` |
| Xwayland (runtime) | `xorg-xwayland` |
| libdrm — DRM format headers | `libdrm` |

The sound libraries are the only optional ones: build without them and
everything else works, minus the audio visualiser and the collision knocks
(those need libpulse-simple specifically). Build against **both** if you
can — which server a machine actually runs is not a build-time fact, and the
visualiser probes for a socket at startup and uses whichever it finds. CMake
prints the backends it compiled in.

wlroots must be built with Xwayland support — CMake refuses to configure otherwise. Xwayland itself starts lazily, only when the first X11 client appears.

**Which terminal `super+Return` opens.** The `terminal` action runs `$TERMINAL` if you have set one — arguments included, since the value goes through a shell — and otherwise the first emulator it finds installed, cheapest to start first. It deliberately ignores `$TERM`: that is the terminfo entry name, so honouring it would try to run `xterm-256color` from inside kitty. If nothing is installed, the tray says so once rather than leaving a key that quietly does nothing.

Why "cheapest first": `kitty` draws through OpenGL 3.3 and pays for that at startup. On old integrated graphics this is slow in a way that looks like the compositor hanging — on a 2012 laptop kitty takes ~2s to appear where [foot](https://codeberg.org/dnkl/foot) takes ~400ms in the same session. Nothing in fwm is involved; both terminals travel the identical map path. (`kitty`'s `single_instance yes` is the other way out: you pay the startup once per session instead of per window.)

To pin a specific one, bind it directly — `spawn:` takes anything a shell does:

```toml
"super+Return" = "spawn:foot"
```

---

## Install

One command — installs dependencies (pacman / apt / dnf / xbps / emerge), builds Box2D v3 from source if your distro doesn't ship it, builds fwm and `fwmctl`, and registers a `fwm` session for your display manager. The session entry launches `fwm-session`, the supervisor that restarts the compositor after a crash (see [Session restore](#session-restore)):

```sh
git clone https://github.com/iluaii/fwm.git
cd fwm
./install.sh
```

**Arch Linux** — `fwm-git` is in the AUR, packaged and maintained there by
[DodoGTA](https://aur.archlinux.org/packages/fwm-git) independently of this
repository:

```sh
yay -S fwm-git    # or: paru -S fwm-git
```

It builds the current `main`, so fwm updates along with the rest of the system
and `pacman` owns the files. `install.sh` above remains the way to run a working
copy you also build on.

Updating later:

```sh
./install.sh update         # git pull + rebuild + reinstall
./install.sh update config  # merge new options into your config.toml, keeping your values
./install.sh uninstall      # removes binary + session file, keeps your config
```

An update never touches `config.toml`, so an old one quietly stops mentioning
options that have been added since. `update config` merges the current example
into yours: the example's comments, ordering and new options, your values put
back into them, your own binds kept at the end of their section, and your
`[mode.*]` / `[[rule]]` blocks kept at the end of the file. It asks before
backing the old one up, and never overwrites an existing backup unless you say
so.

## Build (manual)

```sh
cmake -B build
cmake --build build
```

Run from a TTY:

```sh
./build/fwm
```

Or nested inside another compositor / X session for testing:

```sh
WLR_BACKENDS=x11 ./build/fwm      # nested X11 window
WLR_BACKENDS=wayland ./build/fwm  # nested Wayland window
```

## NixOS
This project comes with flake.nix file that exposes a package and module. To use it:

- Add this to your system `flake.nix`:

```nix
inputs = {
    fwm.url = "github:iluaii/fwm";
};
```

- Import the module:

```nix
modules = [
    inputs.fwm.nixosModules.default
];
```

- And enable it somewhere in your configuration

```nix
programs.fwm.enable = true;
```

---

## Development

A compositor cannot hot-restart the way an X11 window manager can: it *is* the
display server, so when the process exits every client's connection dies with
it. Nothing brings those *connections* back — preserving the listening socket
across `exec` does not help, because the new process cannot adopt connections
whose protocol objects lived in the old one's heap. ([Session restore](#session-restore)
relaunches the applications, which is a different and lesser thing.) Nesting is
the working substitute for development — run fwm inside your current session and
restart it as often as you like while the session you actually work in never
notices.

```sh
./dev.sh                      # rebuild and run nested
./dev.sh -n 2 -g 1            # ... with two more terminals, gravity on
./dev.sh -a toggle_tiling_all # ... firing one action after startup
./dev.sh -s shot.png          # screenshot after a few seconds, then quit
./dev.sh -h                   # all options
```

Whichever way it is run — nested, or straight from another TTY when the thing
being tested needs a real GPU, the monitor layout or VT switching — a second fwm
shares a `HOME` with the session you left running, and the piece of that `HOME`
which bites is the session note: it read the note and relaunched everything in
it (a second Steam, talking to the first over its own socket), then wrote its
own windows over it and deleted it on the way out. `-debug` is the run that does
none of that:

```sh
build/fwm -debug              # from another TTY, beside a live session
```

It neither reads nor writes `~/.local/state/fwm/session`, runs no `[startup]`
commands, and comes up with two terminals instead: one on desktop 1, one on
desktop 2 with that desktop tiling — both ways fwm can hold a window, before you
have touched the keyboard. `dev.sh` passes the flag for you, so `-n` adds
terminals on top of those two; `dev.sh --session` turns it back off for the one
case where the session note and `[startup]` are what you are testing.

Because keys cannot be injected into a nested compositor, a few env hooks stand
in for them: `FWM_TEST_ACTION`, `FWM_TEST_GRAVITY` (fwm boots in zero-g),
`FWM_TEST_CAMERA`, `FWM_OPEN_PICKER`, `FWM_SHOW_HINTS`, `FWM_DEBUG`. `dev.sh`
wraps each in a flag. `FWM_TEST_CAVA=1` with `FWM_TEST_CAVA_MODE=<mode>`
(`dev.sh -V both`) drives the visualiser from a synthetic wave instead of the
sound card, because a nested run has nothing playing to capture — it is the only
way to watch windows dance without music. For anything you can express as an action, `fwmctl`
(below) reaches a *running* nested instance and needs no restart at all.

`FWM_DEBUG_EFFECTS=1` is for one specific question: whether a spin or a wobble
is actually reaching the screen evenly. It logs, once a second while an effect
runs, how many frames were presented, the shortest and longest gap between
them, and how many composited re-photographs were taken and what each cost —
which is how the 5ms-per-snapshot stall behind a juddering slow spin was found.
It also says, once per effect, whether the window went down the live path or
the composited one and why. Off, and free, unless the variable is set.

## Scripting — `fwmctl`

fwm listens on a control socket, so you do not have to be a C programmer to
change how it behaves. Anything a keybind can do, a script can do:

```sh
fwmctl state                    # compositor state as JSON
fwmctl windows                  # open windows as JSON
fwmctl outputs                  # monitors and every mode they offer
fwmctl output DP-1 mode=1920x1080@60   # resolution, scale, rotation, position
fwmctl dispatch view:3          # run any action from config.toml
fwmctl reload                   # reload the config
fwmctl config                   # every settable option, with values and ranges
fwmctl get physics.gravity      # read one option
fwmctl set physics.gravity 200  # change it, live
fwmctl set sun.blur=14 sun.length=40   # several at once, together or not at all
fwmctl save --all               # keep what this session changed, across restarts
fwmctl saved                    # what is kept, and what it is worth now
fwmctl unsave --all             # forget it; the configured values are back at once
fwmctl window 7 desktop=4 pin=on       # act on ONE window, by id
fwmctl theme                    # the UI palette in hex, and where it came from
fwmctl subscribe                # stream events as they happen
fwmctl version                  # release, and which binary is answering: path, mtime, pid
fwmctl memory                   # fwm's own memory, split into its parts
```

Two of those exist because a question kept being answered wrongly. `version`
reads `/proc/self/exe` at runtime rather than a compile-time stamp, so it tells
you whether the socket is served by the installed `fwm` or the one in `build/`.
`memory` splits RSS into heap, mapped libraries and client buffers, because the
single number `top` shows is mostly mesa, ffmpeg and pango — pages every process
mapping them counts again — and only `anon_mb` can grow because of a bug here.

Every numeric and colour option in the config is addressable by name, so you can
tune the feel while watching it rather than editing, reloading and guessing:

```sh
fwmctl set physics.gravity 200        # watch a window fall in slow motion
fwmctl set effects.squash 0           # turn impact deformation off
fwmctl set decor.col_active "#ff0000"
```

`set` is **runtime-only** — `config.toml` stays the source of truth and is never
rewritten, so `fwmctl reload` (or `Super+Shift+R`) puts everything back. Values
outside an option's range are refused rather than clamped, because over a socket
a silent clamp is indistinguishable from the value having been accepted. Several
settings in one command are checked before *any* of them is applied and land in a
single re-apply, so a typo cannot leave half of them standing and three related
knobs cannot produce a frame of the half-changed world.

That default is right and, on its own, a dead end: whatever you found by trying
it is gone at the next reload unless you go and edit the file by hand. `save`
writes it down instead — not into your `config.toml`, but into an overlay fwm
owns and lays over the config after every load (`~/.local/state/fwm/settings`):

```sh
fwmctl set sun.blur 18       # try it
fwmctl save sun.blur         # keep it — a bare name saves what it is worth now
fwmctl save --all            # or keep everything this session has changed
fwmctl unsave sun.blur       # and take it back, without a reload
```

`fwmctl window <id> k=v` is the same idea for windows. `dispatch` acts on
whatever has the focus, because that is what a keybind means; a script has an id
out of `windows` instead, and `desktop=`, `x=`/`y=`, `pin=`, `nocollide=`,
`plane=`, `focus=` and `close=` act on that one window without
disturbing the session around it.

Replies are JSON, so `jq` does the rest:

```sh
# how many windows are open?
fwmctl windows | jq '.windows | length'

# jump to whichever desktop Firefox is on
fwmctl dispatch view:$(fwmctl windows | jq -r '
    .windows[] | select(.app_id=="firefox") | .desktop' | head -1)

# turn gravity on from a script, a panel button, a hotkey daemon…
fwmctl dispatch cycle_gravity
```

There is a `setting` event too, and it fires whichever hand moved the knob — the
socket, a keybind, the modes menu — so a bar can follow the compositor's state
instead of polling it.

`dispatch` takes exactly the action names the `[keys]` section uses, so
anything you can bind you can also script. Commands that change state are
refused while the session is locked.

The socket is `$XDG_RUNTIME_DIR/fwm-$WAYLAND_DISPLAY.sock` and is also exported
as `$FWM_SOCKET`, which children inherit — a program spawned from a keybind can
talk back to the compositor that started it without being told where it is.
Naming the socket after the Wayland display means a nested dev instance and
your real session never collide.

### Reacting to things — `fwmctl subscribe`

Polling tells you what is true now; `subscribe` tells you when it changes. It
keeps the connection open and streams one JSON object per line until you kill
it:

```sh
fwmctl subscribe                      # everything
fwmctl subscribe window_open,desktop  # just these
```

```json
{"event":"window_open","id":7,"title":"nvim","app_id":"foot","desktop":2}
{"event":"desktop","desktop":2,"mode":"tiling"}
{"event":"gravity","gravity":1.000}
```

| event | fires when |
|---|---|
| `window_open` / `window_close` | a window maps / unmaps |
| `window_focus` | focus moves (`"id":null` when it lands nowhere) |
| `window_title` | a mapped window renames itself |
| `desktop` | the camera settles on a different desktop |
| `mode` | a desktop switches physics / tiling / floating |
| `gravity` | the gravity mode is cycled |
| `config_reload` | the config was re-read, so anything cached is stale |
| `palette` | the UI colours changed — a new wallpaper, or a reload that moved them |

An unknown event name is refused outright rather than ignored, since a typo
that silently subscribed you to nothing looks exactly like an event that never
fires.

**This is the extension mechanism.** A "plugin" for fwm is any process that
subscribes at one end and calls `dispatch` at the other — in any language,
with no ABI to track and no shared address space, so a script that crashes
takes nothing down with it:

```sh
# float every mpv window the moment it opens
fwmctl subscribe window_open | while read -r ev; do
    echo "$ev" | jq -e 'select(.app_id=="mpv")' >/dev/null &&
        fwmctl dispatch toggle_float
done
```

Panels and widgets need nothing new either: fwm implements `wlr-layer-shell`,
so waybar, eww, ags and quickshell already work — with `ext-workspace` for the
desktop strip, `wlr-foreign-toplevel-management` for a taskbar and
`ext-session-lock` for a lock screen — and `subscribe` is how a module reads
the things only fwm has: gravity mode, per-desktop mode, the window strip. Run
such a panel from your session rather than from a Flatpak: a sandboxed client
declares itself over `security-context-v1`, and fwm keeps every privileged
protocol out of the registry it is sent.

An external shell can also take fwm's chrome over rather than sit beside it —
if you say so. With `[decor] tray_yield`, a bar that reserves space along the
top of a screen makes fwm's own status strip stand down on that monitor; and
`global:<app_id>:<name>` hands a keybind to a client that registered one over
hyprland-global-shortcuts, so `Super+Space` can open the shell's launcher
instead of the built-in one. Both are off until asked for: a client should not
be able to take fwm's own interface off the screen by requesting it. See
[keybindings](docs/keybindings.md#giving-a-key-to-an-external-shell).

The colours travel the same way. With `[decor] color_source = "wallpaper"` fwm
derives its palette from the image behind everything; `fwmctl theme` prints that
palette in hex and the `palette` event says when it moved. fwm dresses its own
chrome and stops there — your GTK theme and your terminal config are yours — but
that is everything `matugen` or `pywal` needs to take the same colours the rest
of the way. The loop is in [fwmctl.md](docs/fwmctl.md#the-palette).

fwm deliberately has no in-process plugin API. wlroots has no stable ABI, so
loadable modules would break on every wlroots release and every crash in one
would be a lost session; the socket costs a few microseconds per event and
neither is true of it.

Subscribers are never allowed to slow the compositor down: writes are queued
and flushed asynchronously, and a subscriber that stops reading is disconnected
once its backlog passes 256 KiB rather than being waited on.

## Session restore

Because a compositor crash takes every client with it, fwm keeps a note of what
is running — the command line of each application and the desktop it is on — in
`~/.local/state/fwm/session`, refreshed every few seconds. `install.sh`
registers `fwm-session` as your display-manager entry: it starts the compositor,
and if it dies unexpectedly, starts it again and lets the note put your
applications back.

Applications are **relaunched, not resumed**. Anything unsaved inside them is
still gone; what you get back is the layout, not the state.

By default this only happens after an unclean exit. fwm deletes the note on a
normal shutdown, so a file that survived is itself the evidence that the last
run died — a deliberate logout gives you an empty desktop, as it should.

```toml
[session]
restore = "crash"    # default: only after an unclean exit
# restore = "always" # every start, including a normal login
# restore = "never"  # nothing recorded, nothing relaunched
```

Three failures within a minute and `fwm-session` gives up rather than spinning
in front of a user with no way to intervene; the reason lands in
`~/.local/state/fwm/crash.log`.

Two known limits: an application whose window belongs to a different process
than the one launched (some browsers, Electron apps) will come back on the
current desktop rather than its old one, and at most 64 applications are
recorded.

---

## Configuration

Everything lives in `~/.config/fwm/config.toml`. All sections are optional — missing values fall back to sane defaults. What follows is a tour of the interesting parts; **[docs/configuration.md](docs/configuration.md) is the complete reference**, key by key.

```toml
[physics]
friction              = 0.985   # zero-g glide brake (per-frame factor)
restitution           = 0.3     # bounciness: 0 = dead, 1 = superball
gravity               = 981.0   # px/s^2; 981 = Earth at 100 px/m
mass_density          = 0.0005  # window mass = area * density
mass                  = "size"  # or "ram": weight follows memory use, not size
mass_ram_ref          = 300.0   # MB that weighs a normal window
mass_ram_max          = 20.0    # ceiling, x normal — uncapped, a 6GB browser
                                # is not a heavy window, it is a wall
throw_speed_multiplier = 0.65
max_throw_speed       = 1800.0   # the world's ONE speed limit: nothing dynamic
                                 # goes faster, however it was set moving
stop_speed_threshold  = 1.0     # below this a window is considered at rest
tick_rate             = 60.0    # physics steps per second
#solid_bars           = true    # a bar's reserved strip becomes floor/ceiling
#hp_break_speed       = 0.0     # breakable windows: how fast a window must hit
                                # one of its OWN mass to destroy it. 0 follows
                                # max_throw_speed. Switched on in the modes
                                # menu only — never from the config

[input]
# Several layouts + a grp:* option gives you layout switching for free.
# Keep a Latin layout FIRST: binds fall back to it, so ctrl+c and super+q
# keep working while you are typing in another script.
kbd_layout   = "us,ru"
kbd_options  = "grp:alt_shift_toggle"
kbd_variant  = ""
repeat_rate  = 25
repeat_delay = 600
# Touchpad, via libinput. Everything except `tap` keeps libinput's own
# per-model default unless you set it; fwm turns tap-to-click ON because
# libinput ships it off and a laptop with no mouse then cannot click at all.
# A pad that cannot do one of these ignores it — `libinput list-devices` shows
# which: "disabled" means it can, "n/a" means it cannot.
tap = true
#tap_drag         = true            # tap, then slide = drag
#drag_lock        = false
#natural_scroll   = false           # content follows the fingers
#dwt              = true            # ignore the pad while typing
#middle_emulation = false
#left_handed      = false
#accel_speed      = 0.0             # -1 (slow) .. 1 (fast)
#accel_profile    = "adaptive"      # or "flat"
#scroll_method    = "two_finger"    # or "edge", "button", "none"
#click_method     = "button_areas"  # or "clickfinger", "none"

# Touchpad gestures: "swipe<2..5>+left|right|up|down", "pinch<2..5>+in|out",
# and any action [binds] accepts. Nothing is bound unless you bind it — without
# this section fwm claims no gesture and every one reaches the application under
# the cursor. This is the set worth starting from.
[gestures]
sensitivity    = 1.0   # camera px per finger px
natural        = true  # the desktop strip follows your fingers, as on a phone
"swipe3+left"  = "pan_desktop"      # live pan across the strip; bind BOTH
"swipe3+right" = "pan_desktop"      # directions — it is one gesture
"swipe3+up"    = "launcher"
"swipe3+down"  = "toggle_tray"
"swipe4+left"  = "move_to_view:prev"  # take the focused window one desktop over
"swipe4+right" = "move_to_view:next"
#"pinch3+in"   = "calm_all"          # leave two-finger pinch to the apps

[tiling]
gaps_in    = 6       # px between tiles
gaps_out   = 14      # px between tiles and screen edges
anim_speed = 12.0    # tile glide speed (1/s); 0 = instant
pickup     = 0.28    # the size a tile comes off the layout at, x the screen

[camera]
anim_ms    = 350.0   # desktop-switch slide (ease-in-out); 0 = instant snap
free_speed = 14.0    # how tightly the camera follows a held move_camera: bind
wrap       = false   # a ring: past the last desktop is the first (next/prev,
                     # a held move_camera:, the tray wheel, a window dragged
                     # into the screen edge; view:N is still a destination)

[effects]
rubber       = 1.0   # a hand-resized window follows the cursor instead of
                     # stepping along with the client; 0 disables
camera_shake = 0.0   # jolt the view on hard impacts; off by default, 1.0 to enable
squash       = 1.0   # windows deform on impact, scaled by speed; 0 disables
jelly        = 1.0   # how far a dragged window bends (wobbly windows); 0 disables
droplet      = 1.0   # a tile rounds into a drop as it leaves the layout; 0 = off
spin         = 1.0   # strength of the spin_window kick (experimental); 0 disables
shot_fly     = 1.0   # region screenshot peels off and flies away; 0 disables
live         = 1.0   # keep the client drawing while an effect hides it;
                     # 0 = a still frame, cheaper on tired hardware

[grass]
enabled    = false
height     = 100     # the size knob: everything else scales against it
density    = 42      # blades per 100px of screen width
width      = 5       # px across the base of a front-row blade
opacity    = 1.0
color      = "#4f7a34"
wind       = 0.35    # 0 = a still lawn drawn once; past 1 is a storm
wind_speed = 260     # px/s the gusts travel across the screen
fps        = 24      # repaint ceiling while it sways — the main cost dial

[focus]
# When an app asks to be raised (xdg-activation): "never" ignores it,
# "same_desktop" (default) focuses it only if it is already on screen,
# "always" also pans the camera to whichever desktop it lives on.
on_activate = "same_desktop"

[session]
restore = "crash"    # "crash" (default) | "always" | "never" — see above

[idle]
# The screens after ten minutes with nobody at the keyboard; 0 = never, and the
# question goes back to swayidle. Any input lights them again, and that first
# press is spent waking rather than reaching the window under it.
blank_after = 600
#lock_after = 900             # and the locker after fifteen; 0 = never
#lock       = "swaylock -f"   # fwm serves the protocol, it does not draw a lock

[clipboard]
# Keep the last copied TEXT after the window that copied it closes — Wayland's
# clipboard is a promise by that window, so closing it would empty the board.
persist = true
max_kb  = 1024               # bigger selections are left alone, not truncated

[battery]
# A line at the bottom of the screen at 15%, a red one at 5%. Once per
# discharge; 0 turns either off. `command` runs at the critical one only.
low      = 15
critical = 5
#command = "systemctl suspend"

# Per-window rules, applied once when the window opens. app_id and title are
# POSIX extended regexes; a rule with both needs both to match, and later rules
# override earlier ones field by field.
# There is deliberately no per-window "float": tiling here is a property of the
# DESKTOP, not of the window.
[[rule]]
app_id    = "^mpv$"
nocollide = true     # video should not get shoved around by physics
# pin     = true     # immovable: physics never pushes it
# desktop = 3        # always open on desktop 4

[decor]
border_width = 2
col_active   = "#7aa2f7"   # "#RRGGBB" or "#RRGGBBAA"
col_inactive = "#3b4261"
fade_in_ms   = 260.0       # window appear/close animation; 0 disables
wallpaper_fade_ms = 420.0  # cross-fade on runtime wallpaper swap; 0 = cut
tray_opacity     = 0.92    # island fill opacity (0..1)
launcher_opacity = 0.92
icon_theme   = ""          # launcher icons; "" = auto (gtk settings, hicolor)
# Where the UI palette comes from:
#   "config"    — the colours above plus the built-in dark scheme (default)
#   "wallpaper" — tint the tray/panels toward the wallpaper's dominant hue and
#                 take the accent (focus border, desktop marker, tab underline)
#                 from its most vivid colour. Islands stay dark, so text keeps
#                 its contrast whatever the image looks like.
color_source  = "config"
tint_strength = 0.4        # 0..1: how far the islands move toward that hue
inactive_opacity = 0.92    # unfocused windows fall back a step; 1.0 = off
dim_ms           = 140.0   # how long that takes; 0 = a cut

# One light over the desktop; every window casts a shadow from it. On the clock
# it rises, crosses, and sets — after which there are simply no shadows. By hand
# it stays where you point it, and the sun_* actions move it.
[sun]
enabled        = true
mode           = "clock"   # or "manual"
sunrise        = 7.0       # clock: local hours
sunset         = 21.0
noon_elevation = 65.0      # how high it gets at midday, degrees
#azimuth       = 20.0      # manual: degrees clockwise from the top of the screen
#elevation     = 55.0      # manual: degrees above the horizon; <= 0 is night
length         = 22.0      # shadow length at 45 degrees, px
length_max     = 90.0      # however low the sun gets
opacity        = 0.5
blur           = 10.0      # penumbra px; 0 = a hard-edged cast shadow

# Where the built-in wallpaper picker (super+shift+p) looks for images and
# videos (a video's icon is a random frame). The choice is remembered in
# ~/.local/state/fwm/wallpaper and overrides the first [[wallpaper]] layer below
# on the next start — your config file is never rewritten.
# fps: base cap applied to any video picked here (0/unset = the clip's own
# rate). One knob for everything you pick; lower it to cut CPU on weak hardware.
[wallpaper_picker]
dir = "~/Pictures"
#fps = 20

# Wallpaper layers, drawn back-to-front.
# fit = "cover" (fill+crop) | "contain" (letterboxed) | "pan" (walk across)
#     | "video" (looping video, scaled to cover)
[[wallpaper]]
path = "/path/to/image.png"
fit  = "pan"
# "pan" moves only images wide enough to stick out past the screen at native
# scale; those pan with nothing cropped. A narrower one is shown still, since
# travel would have to be bought by cropping its height. Opt in per layer:
# pan_crop = 0.25   # trade 25% of the height for some travel
# zoom     = 1.6    # or set the render width directly (screen_w * zoom)

# Animated wallpaper: any video ffmpeg can decode (mp4/mkv/webm…) loops
# forever. Software decode on its own thread; the compositor renders at the
# clip's fps (not 60), skips the H.264 loop filter, and pauses while a
# real-fullscreen window covers it. fit = "video" is optional: a path with a
# video extension is detected on its own. It pauses whenever any fullscreen
# window (real or fake) covers it. fps caps the rate; set it to ~half the clip's
# rate (e.g. 15 for a 30fps clip) to also drop B-frames and cut the decode
# itself (~30% on 1080p, ~35% on 4K), at the cost of choppier motion. Prefer a
# 1080p clip over 4K on a 1080p screen (4K costs ~2x for nothing).
#[[wallpaper]]
#path = "/path/to/wallpaper.mp4"
#fit  = "video"
#fps  = 15

[binds]
"super+Return"       = "terminal"
"super+space"        = "launcher"
"super+q"            = "killclient"
"super+t"            = "toggle_tiling"
"super+alt+space"    = "toggle_floating"
"super+d"            = "fake_fullscreen"
"super+f"            = "real_fullscreen"
"super+h"            = "move_camera:-50"
"super+l"            = "move_camera:50"
"super+p"            = "pin_window"
"super+n"            = "toggle_nocollide"
"super+g"            = "cycle_gravity"
"super+j"            = "toggle_tray"
"super+r"            = "spin_window"
"super+s"            = "toggle_split"
"super+shift+c"      = "calm_all"
"super+shift+n"      = "toggle_nocollide_all"
"super+shift+t"      = "toggle_tiling_all"
"super+a"            = "expo"
"super+shift+slash"  = "show_hints"
"super+shift+r"      = "reload_config"
"super+shift+p"      = "wallpaper_picker"
"Print"              = "screenshot"
"super+shift+s"      = "screenshot_region"
"super+shift+l"      = "spawn:hyprlock"
"super+shift+Escape" = "EXIT"
"super+Left"         = "tile_focus:l"    # Right/Up/Down likewise
"super+shift+Left"   = "tile_move:l"
"super+w"            = "group_toggle"    # tab-stacks
"super+Tab"          = "group_next"
"super+shift+w"      = "group_add"
"super+1"            = "view:0"          # ... "super+0" = "view:9"
"super+ctrl+Left"    = "view:prev"       # one over; wraps at the ends on a ring
"super+ctrl+Right"   = "view:next"
"super+shift+1"      = "move_to:0"       # ... "super+shift+0" = "move_to:9"
```

### Actions

| Action | Meaning |
|---|---|
| `spawn:<cmd>` | run a command |
| `killclient` | close focused window |
| `toggle_tiling` | physics ⇄ BSP tiling for the current desktop |
| `toggle_floating` | physics ⇄ floating (windows stay put and overlap) |
| `fake_fullscreen` / `real_fullscreen` | fullscreen where a single tile would sit, gaps and all / whole output |
| `move_camera:<px>` | scroll the camera (repeats while held) |
| `star_spawn` / `star_off` | light a star where the pointer is, on the desktop you are looking at / put it out |
| `star_collapse` | collapse `[star]` now instead of waiting out its fuel; what it ends as is still the mass it was fed |
| `view:<0-9>` | jump to desktop; `view:next` / `view:prev` for the one beside it |
| `view:back` | the desktop this screen showed before — the bind for the one you are on does this too, unless `[camera] back_and_forth` is off |
| `move_to:<0-9>` | send the focused window to a desktop, camera stays (`next`/`prev` too) |
| `move_to_view:<0-9>` | send it there and follow, keeping it focused (`next`/`prev` too) |
| `swap_desktop:<0-9>` | trade the desktop you are on with that one — its windows, its layout tree and its mode change places, while the places themselves do not: the camera stays put and each monitor goes on showing the desktop it was showing, with other windows on it (`next`/`prev` too, which walks a desktop along the strip) |
| `pan_desktop` | **gestures only:** pan across the strip with your fingers, settling on a desktop when they lift |
| `tile_focus:l\|r\|u\|d` | focus tile in direction (the pointer follows it there) |
| `tile_move:l\|r\|u\|d` | swap tile in direction |
| `toggle_split` | flip split orientation of the focused tile |
| `toggle_tray` | hide/show the tray — it stops reserving its strip, so windows fill the top |
| `pin_window`, `toggle_nocollide`, `calm_all`, `cycle_gravity` | physics toggles |
| `toggle_sun` / `sun_mode` | shadows on or off / the sun follows the clock or your hand, taking hold of it where it stands |
| `sun_azimuth:<deg>` / `sun_elevation:<deg>` | move the light: `+15` / `-15` steps, a bare number points it there. Below the horizon is night |
| `volume:+N` / `volume:-N` / `volume:mute` | the system volume, through wpctl or pactl (configurable in `[volume]`), with `Volume 62%` and a bar on screen while it moves — what `spawn:wpctl` cannot do, because fwm never learns the number that way |
| `set:<option><op><value>` | turn any runtime option from a key: `set:sun.blur+2` steps, `set:physics.gravity=981` puts it there. Everything `fwmctl config` lists, clamped to its range rather than refused at the end of it, with the value shown on screen while it moves |
| `spin_window` / `spin_all` | **experimental:** set the focused window (or every window) spinning, picture and collision box alike; press again to settle |
| `toggle_nocollide_all` / `toggle_tiling_all` / `toggle_floating_all` | same, but every window / every desktop at once |
| `group_toggle`, `group_add`, `group_next`, `group_prev` | tab-stacks: make a stack, join it, cycle tabs |
| `launcher` | built-in app launcher |
| `radial_menu` | the ring of actions from `[radial]`: turn a knob to choose a petal, press it to fire |
| `mixer` | the sound panel: every application's volume in a list, master at the top. Turn the knob to walk it, press to take hold of a row, and a held row is what turning moves |
| `toggle_wrap` | close the desktop strip into a ring: stepping past the last desktop arrives on the first (`x` inside expo) |
| `expo` | the desktop strip: the camera pulls back over the neighbouring desktops — click a window to go to it, super+drag to move it between desktops, right-click for its menu, `z` for a wider view and, from there, middle-drag (or alt+drag) to fly around the ring. The keys are listed along the bottom while it is open |
| `show_hints` | keybind cheat-sheet overlay |
| `reload_config` | re-read the config file and apply it without restarting |
| `wallpaper_picker` | built-in wallpaper browser; Enter applies the image at once |
| `screenshot` | the whole monitor the pointer is on, as a PNG on the clipboard |
| `screenshot_region` | drag a rectangle out with the mouse and copy that; Escape (or a click with no drag in it) cancels |
| `show_errors` | open the config-problem panel (same as clicking the tray's ⚠ pill) |
| `modes_menu` | open the modes menu (same as clicking the tray's modes pill) |
| `stats_menu` | open the stats menu (same as clicking the tray's stats pill) |
| `focus_output:<n>` | move the session to monitor `n`, counted left to right and then top to bottom with the primary always 1: the pointer goes to the middle of it and the keyboard follows to whatever is there. A number past the last monitor means the last monitor, so `focus_output:2` through `:9` all mean "the other screen" on a two-monitor desk and a third one takes over `:3` the moment it is plugged in |
| `output_off` | turn off the monitor the pointer is on — it leaves the layout, hands its desktop back and the pointer moves to a screen that is still lit. The last lit screen is never turned off |
| `toggle_internal_output` | the same for the built-in laptop panel (eDP/LVDS/DSI) whichever screen the pointer is on. Closing the lid does this by itself, as long as another monitor is plugged in |
| `outputs_on` | every monitor back on — the way out when you turned off the screen you were looking at |
| `EXIT` | quit the compositor |
| `RESTART` | restart the compositor from the binary on disk and relaunch the saved session, as after a crash |

### Mouse

| Gesture | Effect |
|---|---|
| `Super+LeftDrag` | move / throw a window (floating) — or take a tile out of the layout and put it down elsewhere (tiling) |
| `Super+Shift+LeftDrag` | move through windows (no collision) — or swap tiles when tiling |
| `Super+RightDrag` | resize from the corner nearest your hand — a floating window or a tile alike. A floating window is drawn at the size you are asking for while the client catches up underneath, so it follows the cursor instead of stepping along in whatever the client's own unit happens to be |

---

## License

GPLv2 — see [LICENSE](LICENSE).
