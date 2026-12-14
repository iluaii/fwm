#!/usr/bin/env bash
# fwm — install / update script.
#
#   ./install.sh                install dependencies, build, install
#   ./install.sh update         git pull, rebuild, reinstall
#   ./install.sh update config  merge new options into your config.toml
#   ./install.sh uninstall      remove installed files (config is kept)
#
# The package manager is only run when something is actually missing, so a
# rebuild does not wait on a repository sync. FWM_SKIP_DEPS=1 skips the check
# as well.
#
# Supported package managers: pacman (Arch), apt (Debian/Ubuntu),
# dnf (Fedora), xbps (Void), emerge (Gentoo). Box2D v3 and wlroots 0.20
# are built from source when the distro does not ship them — Debian's
# libbox2d-dev is 2.4, and only some releases carry the 0.20 branch of
# wlroots.

set -eu

REPO_DIR="$(cd "$(dirname "$0")" && pwd)"
PREFIX="${PREFIX:-/usr/local}"
BOX2D_VERSION="v3.1.1"
WLROOTS_VERSION="0.20.2"

# ── privilege helper (Void users often have doas instead of sudo) ──────
if [ "$(id -u)" -eq 0 ]; then
    SUDO=""
elif command -v sudo >/dev/null 2>&1; then
    SUDO="sudo"
elif command -v doas >/dev/null 2>&1; then
    SUDO="doas"
else
    echo "error: need root, sudo, or doas" >&2
    exit 1
fi

msg()  { printf '\033[1;33m==>\033[0m %s\n' "$*"; }
warn() { printf '\033[1;31mwarning:\033[0m %s\n' "$*" >&2; }

# ── dependencies ───────────────────────────────────────────────────────
install_deps() {
    if command -v pacman >/dev/null 2>&1; then
        msg "Installing dependencies (pacman)"
        $SUDO pacman -S --needed --noconfirm \
            gcc make cmake pkgconf git \
            wayland wlroots0.20 libxkbcommon cairo pango gdk-pixbuf2 box2d \
            ffmpeg libpipewire libpulse xorg-xwayland
    elif command -v apt-get >/dev/null 2>&1; then
        msg "Installing dependencies (apt)"
        $SUDO apt-get update
        $SUDO apt-get install -y \
            gcc make cmake pkg-config git meson ninja-build \
            libwayland-dev libxkbcommon-dev libcairo2-dev \
            libpango1.0-dev libgdk-pixbuf-2.0-dev \
            libavformat-dev libavcodec-dev libavutil-dev libswscale-dev \
            libpipewire-0.3-dev libpulse-dev xwayland
        # wlroots: only the 0.20 branch will do. Debian carries the branch in
        # the -dev name, and the older ones are a different ABI, so installing
        # 0.19 does not get anyone a build — it gets them this script reporting
        # success and cmake failing afterwards on a package it cannot use.
        local ok=0
        for p in libwlroots-0.20-dev libwlroots0.20-dev; do
            if $SUDO apt-get install -y "$p" 2>/dev/null; then ok=1; break; fi
        done
        if [ "$ok" != 1 ]; then
            warn "no wlroots 0.20 -dev package on this release; fwm needs that"
            warn "branch specifically and 0.19 or earlier will not build. Build"
            warn "it from source, then re-run:"
            warn "  https://gitlab.freedesktop.org/wlroots/wlroots"
        fi
        # NOTE: libbox2d-dev on Debian is v2.4 — do not install it; v3 is
        # handled by ensure_box2d below.
    elif command -v dnf >/dev/null 2>&1; then
        msg "Installing dependencies (dnf)"
        # wlroots-devel is the only name Fedora has — there is no
        # wlroots0.20-devel — and which branch it holds depends on the
        # release: 0.20 on 44 and newer, 0.19 on 43 and older. The check
        # after install_deps is what catches the second case.
        $SUDO dnf install -y \
            gcc make cmake pkgconf-pkg-config git meson ninja-build \
            wayland-devel wlroots-devel libxkbcommon-devel \
            cairo-devel pango-devel gdk-pixbuf2-devel ffmpeg-free-devel \
            pipewire-devel pulseaudio-libs-devel xorg-x11-server-Xwayland
    elif command -v xbps-install >/dev/null 2>&1; then
        msg "Installing dependencies (xbps/Void)"
        # "already installed" lines are noise; a real failure is usually a
        # partial upgrade — installing deps pulls a newer shlib that some
        # already-installed package was not rebuilt against yet.
        if ! $SUDO xbps-install -Sy \
            gcc make cmake pkg-config git \
            wayland-devel wlroots0.20-devel libxkbcommon-devel \
            cairo-devel pango-devel gdk-pixbuf-devel ffmpeg6-devel seatd \
            pipewire-devel pulseaudio-devel xorg-server-xwayland
        then
            warn "xbps aborted (unresolved shlibs?) — bring the system up to date first:"
            warn "  $SUDO xbps-install -Su"
            warn "then re-run this script"
            exit 1
        fi
        # Void has no systemd-logind: wlroots needs seatd for DRM/input access.
        if [ ! -e /var/service/seatd ]; then
            warn "enable seatd before starting fwm from a TTY:"
            warn "  $SUDO ln -s /etc/sv/seatd /var/service"
            warn "  $SUDO usermod -aG _seatd \$USER   (then re-login)"
        fi
    elif command -v emerge >/dev/null 2>&1; then
        msg "Installing dependencies (emerge/Gentoo)"
        # wlroots' X flag is off unless the profile sets it (desktop does), and
        # cmake refuses a wlroots without Xwayland only after portage has spent
        # the time compiling it.
        local out
        if ! out=$(emerge --ignore-default-opts --color=n --pretend --nodeps \
            --verbose gui-libs/wlroots:0.20 2>&1); then
            warn "portage cannot resolve gui-libs/wlroots:0.20 — see why with:"
            warn "  emerge --pretend --verbose gui-libs/wlroots:0.20"
            exit 1
        fi
        if ! printf '%s\n' "$out" | grep -Eq 'USE="([^"]* )?X[*%]*[ "]'; then
            warn "gui-libs/wlroots:0.20 would be built without USE=X, which fwm needs"
            warn "for Xwayland. Add this line to /etc/portage/package.use, then re-run:"
            warn "  gui-libs/wlroots X"
            exit 1
        fi
        # gcc and make are @system, and naming them would record them in
        # @world. --changed-use, because a wlroots already installed without X
        # has to be rebuilt, not skipped.
        if ! $SUDO emerge --changed-use \
            dev-build/cmake dev-util/pkgconf dev-vcs/git \
            dev-build/meson dev-build/ninja \
            dev-libs/wayland gui-libs/wlroots:0.20 x11-libs/libxkbcommon \
            x11-libs/cairo x11-libs/pango x11-libs/gdk-pixbuf \
            media-video/ffmpeg x11-base/xwayland
        then
            warn "emerge failed — fix what it reports above, then re-run this script"
            exit 1
        fi
        # [sound] needs libpulse; pipewire[sound-server] does not pull it in.
        if portageq has_version / 'media-video/pipewire[sound-server]' \
            || portageq has_version / media-sound/pulseaudio-daemon; then
            if ! $SUDO emerge --noreplace media-libs/libpulse; then
                warn "media-libs/libpulse not installed — [sound] will be disabled"
            fi
        else
            warn "no PipeWire sound server or PulseAudio installed — [sound] will be disabled"
        fi
        # OpenRC without elogind: wlroots needs the seatd daemon, which the
        # ebuild installs only with USE=server.
        if [ -d /run/openrc ] && ! pgrep -x elogind-daemon >/dev/null 2>&1 \
            && [ ! -S /run/seatd.sock ]; then
            warn "no elogind or seatd running — enable seatd before starting fwm from a TTY:"
            if [ ! -e /etc/init.d/seatd ]; then
                warn "  add 'sys-auth/seatd server' to /etc/portage/package.use, then"
                warn "  $SUDO emerge --oneshot sys-auth/seatd"
            fi
            warn "  $SUDO rc-update add seatd default && $SUDO rc-service seatd start"
            warn "  $SUDO usermod -aG seat \$USER   (then re-login)"
        fi
    else
        warn "unknown package manager — install deps manually:"
        warn "  wayland, wlroots-0.20, xkbcommon, cairo, pango, gdk-pixbuf, box2d v3, ffmpeg (libav*), xwayland"
        warn "  wlroots 0.20 and Box2D v3 are built from source if meson/ninja and cmake are here"
        warn "  optional: pipewire and/or pulseaudio (headers) — the [cava] visualiser"
        warn "  picks whichever sound server is actually running; with neither it is left out"
    fi
}

# ── what the build needs ───────────────────────────────────────────────
# Every module CMakeLists.txt asks pkg-config for, spelled the way it spells
# them. wlroots-0.20 is the branch in the module name, so its presence is the
# version check as well. Box2D is not here: ensure_box2d handles it.
PC_REQUIRED="wayland-server wlroots-0.20 xkbcommon cairo pango pangocairo
gdk-pixbuf-2.0 glib-2.0 pixman-1 libinput egl glesv2 libdrm
libavformat libavcodec libavutil libswscale"

# Prints what is missing, empty when nothing is. Asking pkg-config costs
# milliseconds; asking the package manager costs a repository sync, which is
# most of the wait when all anyone wanted was a new binary.
missing_deps() {
    local miss="" p
    command -v pkg-config >/dev/null 2>&1 || { printf 'pkg-config'; return; }
    for p in $PC_REQUIRED; do
        pkg-config --exists "$p" 2>/dev/null || miss="$miss $p"
    done
    # cmake refuses a wlroots built without Xwayland, so one that merely
    # exists skipped the package manager and failed a minute later. Named
    # without spaces so ensure_deps does not take it for a missing wlroots
    # and build a second one that pkg-config may not even prefer.
    if pkg-config --exists wlroots-0.20 2>/dev/null \
        && [ "$(pkg-config --variable=have_xwayland wlroots-0.20)" != true ]; then
        miss="$miss wlroots-0.20[xwayland]"
    fi
    command -v cc >/dev/null 2>&1 || command -v gcc >/dev/null 2>&1 || miss="$miss a C compiler"
    for p in cmake git; do
        command -v "$p" >/dev/null 2>&1 || miss="$miss $p"
    done
    printf '%s' "${miss# }"
}

# Runs the package manager only for a machine that needs it, and says plainly
# when it did not fix things — an unmet dependency named here is worth more
# than the same one found by cmake a minute later.
ensure_deps() {
    local miss
    if [ "${FWM_SKIP_DEPS:-0}" = 1 ]; then
        msg "FWM_SKIP_DEPS=1 — not checking or installing dependencies"
        return 0
    fi
    miss="$(missing_deps)"
    if [ -z "$miss" ]; then
        msg "Dependencies already present — skipping the package manager"
        return 0
    fi
    msg "Missing: $miss"
    install_deps
    # The package manager cannot always finish this one: a release that
    # packages 0.19 has nothing to offer, so the source build is the answer
    # rather than a message telling the reader to go and do it themselves.
    case " $(missing_deps) " in
    *" wlroots-0.20 "*) ensure_wlroots || return 1 ;;
    esac
    miss="$(missing_deps)"
    case " $miss " in
    *" wlroots-0.20[xwayland] "*)
        warn "the installed wlroots-0.20 was built without Xwayland, which fwm"
        warn "needs. Rebuild or reinstall it with Xwayland enabled, then re-run." ;;
    esac
    [ -z "$miss" ] || { warn "still missing after the package manager ran: $miss"; return 1; }
}

# Fetch a URL to stdout. curl on most systems, wget where it is not.
fetch() {
    if command -v curl >/dev/null 2>&1; then
        curl -fsSL "$1"
    elif command -v wget >/dev/null 2>&1; then
        wget -qO- "$1"
    else
        warn "neither curl nor wget is installed"
        return 1
    fi
}

# ── wlroots 0.20 ───────────────────────────────────────────────────────
# CMakeLists pins the 0.20 branch, and whether a distribution has it is a
# matter of when the release was cut: Arch and Void package it beside the
# older branches, Fedora 43 and Debian stable do not have it at all. The
# tarball is the release the distributions build from, from the project's own
# GitLab — wlroots is not developed on GitHub, and the mirror there is stale.
ensure_wlroots() {
    pkg-config --exists wlroots-0.20 2>/dev/null && return 0

    if ! command -v meson >/dev/null 2>&1 || ! command -v ninja >/dev/null 2>&1; then
        warn "wlroots 0.20 is missing and meson/ninja are not here to build it."
        warn "Install them and re-run, or install wlroots 0.20 yourself."
        return 1
    fi

    msg "wlroots 0.20 not found — building $WLROOTS_VERSION from source"
    local tmp src
    tmp=$(mktemp -d)
    src="$tmp/wlroots-$WLROOTS_VERSION"
    if ! fetch "https://gitlab.freedesktop.org/wlroots/wlroots/-/archive/$WLROOTS_VERSION/wlroots-$WLROOTS_VERSION.tar.gz" \
         | tar -xz -C "$tmp"; then
        warn "could not download wlroots $WLROOTS_VERSION"
        rm -rf "$tmp"
        return 1
    fi

    # Nothing is left on "auto". A dependency missing under auto is not an
    # error there — meson drops the piece that needed it and builds a wlroots
    # that cannot open a display, or has no seat, or no X11, and the failure
    # then arrives at the first login with nothing pointing back here.
    # Everything named is something fwm cannot run without: cmake refuses a
    # wlroots built without Xwayland, and a session-less one cannot take DRM
    # from a TTY.
    #
    # /usr/local, not /usr: a distribution's own wlroots stays where it is,
    # and the two branches carry different pkg-config names anyway.
    if ! meson setup "$src/build" "$src" \
            --prefix=/usr/local --libdir=lib --buildtype=release \
            -Dexamples=false -Dxwayland=enabled -Dsession=enabled \
            -Dbackends=drm,libinput,x11 -Drenderers=gles2 -Dallocators=gbm; then
        warn "meson could not configure wlroots. The lines above name what it"
        warn "is missing — those are wlroots' own build dependencies (wayland-"
        warn "protocols, libseat, gbm/mesa, libinput, hwdata, libdisplay-info,"
        warn "xcb), not fwm's. Install them and re-run."
        rm -rf "$tmp"
        return 1
    fi
    ninja -C "$src/build"
    $SUDO ninja -C "$src/build" install
    # Installed outside the default library path on some distributions, and a
    # binary that links against it will not start until the cache knows.
    if command -v ldconfig >/dev/null 2>&1; then $SUDO ldconfig || true; fi
    rm -rf "$tmp"

    if ! pkg-config --exists wlroots-0.20 2>/dev/null; then
        warn "wlroots built and installed, but pkg-config still does not see"
        warn "wlroots-0.20. Add it to the search path and re-run:"
        warn "  export PKG_CONFIG_PATH=/usr/local/lib/pkgconfig:\$PKG_CONFIG_PATH"
        return 1
    fi
}

# ── Box2D v3 (cmake package `box2d`) ───────────────────────────────────
have_box2d3() {
    # box2d v3 installs a cmake config; v2.4 packages don't provide box2dConfig
    # with the b2WorldId C API, so also reject anything without box2d/box2d.h.
    # Named paths rather than a find over all of /usr/lib: this runs on every
    # rebuild, and the one directory cmake will look in is known.
    local d c
    [ -e /usr/include/box2d/box2d.h ] || [ -e /usr/local/include/box2d/box2d.h ] || return 1
    for d in /usr/lib /usr/lib64 /usr/local/lib /usr/local/lib64; do
        [ -d "$d" ] || continue
        # The second glob is Debian's multiarch (/usr/lib/x86_64-linux-gnu).
        for c in "$d"/cmake/box2d/box2dConfig.cmake \
                 "$d"/*/cmake/box2d/box2dConfig.cmake; do
            [ -e "$c" ] && return 0
        done
    done
    return 1
}

ensure_box2d() {
    if have_box2d3; then
        msg "Box2D v3 found"
        return
    fi
    msg "Box2D v3 not found — building $BOX2D_VERSION from source"
    local tmp
    tmp=$(mktemp -d)
    git clone --depth 1 --branch "$BOX2D_VERSION" \
        https://github.com/erincatto/box2d.git "$tmp/box2d"
    cmake -S "$tmp/box2d" -B "$tmp/box2d/build" \
        -DCMAKE_BUILD_TYPE=Release -DBOX2D_SAMPLES=OFF -DBOX2D_UNIT_TESTS=OFF \
        -DBUILD_SHARED_LIBS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON
    cmake --build "$tmp/box2d/build" -j"$(nproc)"
    $SUDO cmake --install "$tmp/box2d/build"
    rm -rf "$tmp"
}

# ── build + install ────────────────────────────────────────────────────
build() {
    msg "Building fwm"
    cmake -S "$REPO_DIR" -B "$REPO_DIR/build" -DCMAKE_BUILD_TYPE=Release
    cmake --build "$REPO_DIR/build" -j"$(nproc)"
}

install_files() {
    msg "Installing to $PREFIX"
    $SUDO install -Dm755 "$REPO_DIR/build/fwm" "$PREFIX/bin/fwm"
    # The compositor used to install as fwm-wayland. Left alone it stays on
    # PATH forever as a stale build, and anything still pointing at it keeps
    # silently running the old binary instead of the one just installed.
    if [ -e "$PREFIX/bin/fwm-wayland" ]; then
        msg "Removing the old fwm-wayland binary (it is now just fwm)"
        $SUDO rm -f "$PREFIX/bin/fwm-wayland"
    fi
    # The control-socket CLI. Without it on PATH, scripting fwm means finding
    # the binary in a build directory, which nobody will do.
    $SUDO install -Dm755 "$REPO_DIR/build/fwmctl" "$PREFIX/bin/fwmctl"
    # Supervisor: restarts fwm after a crash and lets session restore put the
    # applications back. The session entry below launches this, not the
    # compositor directly.
    $SUDO install -Dm755 "$REPO_DIR/session/fwm-session" "$PREFIX/bin/fwm-session"
    # Keyboard backlight bridge. fwm-session starts it when it is on PATH, and
    # it waits for a keyboard it recognises rather than failing without one, so
    # installing it costs nothing on a machine that has no such keyboard.
    $SUDO install -Dm755 "$REPO_DIR/tools/fwm-kbd.py" "$PREFIX/bin/fwm-kbd"
    # Substitute the real binary path rather than shipping a bare "fwm-session":
    # display managers run sessions with a trimmed PATH that need not contain
    # $PREFIX/bin, and the failure mode is the worst kind — the session shows up
    # in the list, you pick it, and it drops straight back to the login screen
    # with nothing to explain why.
    $SUDO install -d /usr/share/wayland-sessions
    sed "s|^Exec=.*|Exec=$PREFIX/bin/fwm-session|" "$REPO_DIR/session/fwm.desktop" \
        | $SUDO tee /usr/share/wayland-sessions/fwm.desktop >/dev/null
    $SUDO chmod 644 /usr/share/wayland-sessions/fwm.desktop

    # Portal routing: sends screen capture to the wlroots backend. Harmless if
    # xdg-desktop-portal-wlr is not installed — the frontend falls back — but
    # without the file screen sharing silently picks a backend that cannot see
    # fwm's outputs.
    # Note the directory: portals/ holds .portal files describing backends,
    # while the routing config belongs one level up, next to portals.conf.
    $SUDO install -Dm644 "$REPO_DIR/session/fwm-portals.conf" \
        /usr/share/xdg-desktop-portal/fwm-portals.conf

    # User config: never overwrite an existing one. `update config` is what
    # brings an existing one up to date.
    local cfg_dir
    cfg_dir="$(config_dir)"
    if [ ! -e "$cfg_dir/config.toml" ]; then
        mkdir -p "$cfg_dir"
        cp "$REPO_DIR/config.toml.example" "$cfg_dir/config.toml"
        msg "Default config written to $cfg_dir/config.toml"
    fi
    msg "Done. Log in via your display manager (fwm session) or run: fwm"
}

# ── the config ─────────────────────────────────────────────────────────
# fwm reads $HOME/.config/fwm/config.toml — HOME, not XDG_CONFIG_HOME; see
# server_config_path() in src/server_config.c. Everything here follows it, so
# the file this script writes is the file the compositor opens.
config_dir() { printf '%s/.config/fwm' "$HOME"; }

# A yes/no question, default in $2. Read from the terminal rather than stdin:
# this script is often piped into a shell, and then stdin is the script itself.
# With no terminal at all the default stands and says so.
ask() {
    local q="$1" def="${2:-y}" hint ans
    if [ "$def" = y ]; then hint="[Y/n]"; else hint="[y/N]"; fi
    # Opened, not stat'd: /dev/tty exists in every container and cron job, and
    # only opening it says whether anyone is there.
    if ! { : < /dev/tty; } 2>/dev/null; then
        msg "$q $hint -> $def (nothing to ask on)"
        [ "$def" = y ]
        return
    fi
    printf '\033[1;33m==>\033[0m %s %s ' "$q" "$hint" > /dev/tty
    read -r ans < /dev/tty || ans=""
    [ -n "$ans" ] || ans="$def"
    case "$ans" in [Yy]*) return 0 ;; *) return 1 ;; esac
}

# Copy the config aside, in the .bak / .bak2 / .bak3 convention the directory
# already uses. An existing backup is never quietly replaced: it may be the one
# good copy of a config someone spent an evening on.
backup_config() {
    local cfg="$1" newest="" target="" n=2 f
    for f in "$cfg".bak*; do [ -e "$f" ] && newest="$f"; done

    if [ -n "$newest" ]; then
        if ask "A backup exists ($(basename "$newest")). Overwrite it? No keeps it and makes another." n; then
            target="$newest"
        else
            while [ -e "$cfg.bak$n" ]; do n=$((n + 1)); done
            if [ -e "$cfg.bak" ]; then target="$cfg.bak$n"; else target="$cfg.bak"; fi
        fi
    else
        target="$cfg.bak"
    fi

    cp -- "$cfg" "$target"
    msg "Backed up to $target"
}

# Bring a config written against an older fwm up to the current example: the
# example's comments, ordering and new options, your values and your own binds.
# See tools/config-merge.awk for what exactly survives.
merge_config() {
    local dir cfg example merged stats mine kept extra sections fresh
    dir="$(config_dir)"
    cfg="$dir/config.toml"
    example="$REPO_DIR/config.toml.example"

    [ -r "$example" ] || { warn "no config.toml.example in $REPO_DIR"; return 1; }

    if [ ! -e "$cfg" ]; then
        mkdir -p "$dir"
        cp "$example" "$cfg"
        msg "No config here yet — wrote the default to $cfg"
        return 0
    fi

    if ask "Back up $cfg before merging?" y; then
        backup_config "$cfg"
    else
        warn "No backup taken."
    fi

    merged="$(mktemp)"
    stats="$(mktemp)"
    awk -f "$REPO_DIR/tools/config-merge.awk" -v stats="$stats" "$cfg" "$example" > "$merged"

    # A merge that came out empty, or lost the section every config has, is a
    # merge that goes in the bin rather than over the only copy of your config.
    if [ ! -s "$merged" ] || ! grep -q '^\[binds\]' "$merged"; then
        warn "merge produced nothing usable — $cfg left untouched"
        rm -f "$merged" "$stats"
        return 1
    fi

    cat "$merged" > "$cfg"      # keeps the file's own permissions
    read -r mine kept extra sections fresh < "$stats" || true
    rm -f "$merged" "$stats"

    msg "Merged into $cfg"
    msg "  $kept of your $mine settings kept in place, $extra kept aside, $sections whole sections kept"
    msg "  $fresh option(s) here that your config did not have yet"
    msg "Read it over before the next login: a value written across several"
    msg "lines is the one thing the merge cannot see."
}

# ── commands ───────────────────────────────────────────────────────────
case "${1:-install}" in
install)
    ensure_deps || exit 1
    ensure_box2d
    build
    install_files
    ;;
update)
    case "${2:-}" in
    "")
        msg "Updating from git"
        git -C "$REPO_DIR" pull --ff-only
        ensure_deps || exit 1
        ensure_box2d
        build
        install_files
        ;;
    config)
        merge_config
        ;;
    *)
        echo "usage: $0 update [config]" >&2
        exit 1
        ;;
    esac
    ;;
uninstall)
    msg "Uninstalling"
    $SUDO rm -f "$PREFIX/bin/fwm" "$PREFIX/bin/fwm-wayland" "$PREFIX/bin/fwmctl" "$PREFIX/bin/fwm-session" \
        "$PREFIX/bin/fwm-kbd" \
                /usr/share/wayland-sessions/fwm.desktop \
                /usr/share/xdg-desktop-portal/fwm-portals.conf
    msg "Removed (user config in ~/.config/fwm kept)"
    ;;
*)
    echo "usage: $0 [install|update [config]|uninstall]" >&2
    exit 1
    ;;
esac
