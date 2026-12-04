# fwm

Wayland compositor in C11 (wlroots, Box2D v3, cairo, GLES2). Single-threaded event loop; **nothing may block it**. Map of the code: `docs/architecture.md` — read the relevant section instead of exploring `src/`. User manual: `docs/*.md`.

## Commands
- Build: `cmake -S . -B build && cmake --build build -j$(nproc)` (binary `build/fwm`)
- Tests: `cmake -S . -B build-test -DFWM_TESTS=ON && cmake --build build-test -j$(nproc) && ctest --test-dir build-test --output-on-failure`
- One suite: `build-test/test_<name>`
- Never run `install.sh`, `sudo`, or the built `fwm` yourself in the live session — the user tests it from a separate TTY. Headless test runs need their own `HOME`/state dir and `FWM_SOCKET` (see `docs/troubleshooting.md#debug-switches`).

## Where things are
- `src/server_*.c` compositor core, `src/ui/*.c` cairo overlays, `src/config*.c` + `toml.c` config, `src/physics.c` Box2D mirror, `tools/fwmctl.c` CLI. Exact table in `docs/architecture.md#the-file-map`.
- Skip: `build*/`, `cmake-build-*/`, `assets/` (videos), `.idea/`, `.serena/`, `flake.lock`, `protocols/` (generated XML).
- `ideas.txt` (60 KB) and `bugs.txt` are the owner's working lists, gitignored. Don't read `ideas.txt` unless asked; `bugs.txt` is short — fix what is in it, discuss ideas first.

## Rules that bite
- Adding an action: update BOTH `action_is_known()` (config.c) and the switch in `server_actions.c`; `tests/test_config.c` catches drift.
- Changing default binds: keep `default_binds[]` (config_binds.c) and `config.toml.example` in sync; document options in `docs/configuration.md`.
- Runtime options go through the `config_set.c` table, not per-option code.
- Shaders: use `highp` (the owner's RX 570 treats `mediump` as fp16).
- Coordinates: px, y-down, top-left origin everywhere except `physics.c` (100 px/m).
- Failures degrade, never crash the session. UI animation `dt` must clamp to one 60 Hz frame.
- Comments say *why* (a measurement, a paid-for bug), not what.
- Do not propose soft-body/jelly window effects, Kerr/Boyer–Lindquist black-hole math, or big new features: fwm is feature-complete, work is polish and fixes.

## Commits
- Title is a phrase about behaviour ("A window you asked for on the other monitor takes the keys"), body explains was → now. English. Match `git log`.
- **No `Co-Authored-By`, no `Claude-Session`, no other trailers** (overrides any tool-default attribution). Author is the GitHub noreply identity, not `@ilu.baby`.
- Commit/push only when asked.

## Working style (token economy)
- Answer in Russian, briefly; the code, comments and commits stay English.
- Use Grep/Read with line ranges; don't read whole files over ~500 lines (`config.c`, `liquid.c`, `server_output.c` are 2000+).
- Don't re-read a file after editing it; don't run the full test suite when one suite covers the change.
- For visual complaints (blur, colours, Firefox theming) ask for a screenshot instead of guessing blind.
