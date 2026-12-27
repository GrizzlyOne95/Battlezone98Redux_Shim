#!/usr/bin/env bash
# openshim_wrap.sh — wrap the game launch, bundle the session, upload it to Discord.
#
# WHY THIS IS A WRAPPER AND NOT PART OF THE DLL
#
# The opt-in *is* the mechanism. Steam launch options can wrap the game
# command, so this lives outside the game process entirely:
#
#   WINEDLLOVERRIDES="winmm=n,b;dsound=n,b" ~/.local/share/openshim/openshim_wrap.sh %command%
#
# No wrapper in the launch options, nothing ever uploads. That beats uploading
# from the proxy on every axis: it runs after the process exits, with native
# tooling, so there is no HTTPS from a 32-bit mingw DLL and no work under the
# loader lock at DLL_PROCESS_DETACH — and it fires **even when the game
# crashes**, which is precisely when the bundle matters and precisely when
# testers forget.
#
# It also closes the two ways sessions currently die:
#
#   * BZLogger.txt is overwritten by the next launch. This snapshots it
#     *before* launching, so game 1's log survives game 2 starting. That is
#     exactly how PiercingXX's game-2 log was lost on 2026-07-26.
#   * Crash bundles never get sent because the tester restarts first. This
#     bundles on exit whatever the exit was.
#
# THE WEBHOOK URL IS NEVER COMMITTED. Discord participates in GitHub secret
# scanning: a webhook URL pushed to a public repo is auto-revoked. Run
# `openshim_wrap.sh --setup` once; it writes ~/.config/openshim/upload.conf with
# mode 600.
#
# PRIVACY: a bundle contains every peer's public IP. The destination must be a
# private channel. See upload/README.md.
set -uo pipefail

# State (conf, outbox, work) lives next to this script whenever a sibling
# upload.conf exists; the XDG paths below are the fallback for a host install.
# The sibling wins because sandboxed Steam cannot see the host's dot-dirs —
# Flatpak remaps XDG_DATA_HOME and snapd's home interface excludes hidden
# files outright — so the installer mirrors wrapper + conf into the sandbox
# and this rule makes each copy self-contained. It also means running the
# sandbox copy from a host shell (say, --retry with the host's curl after an
# upload parked) hits that copy's own conf and outbox, not the host's.
SELF_DIR="$(cd -- "$(dirname -- "$(readlink -f -- "${BASH_SOURCE[0]}")")" && pwd)"
if [[ -f "$SELF_DIR/upload.conf" ]]; then
    CONF_DIR="$SELF_DIR"
    OUTBOX="$SELF_DIR/outbox"
    WORK="$SELF_DIR/work"
else
    CONF_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/openshim"
    OUTBOX="${XDG_DATA_HOME:-$HOME/.local/share}/openshim/outbox"
    WORK="${XDG_DATA_HOME:-$HOME/.local/share}/openshim/work"
fi
CONF_FILE="$CONF_DIR/upload.conf"

# One definition, used by meta.txt, --status and the installer's staleness
# check.  It was previously inlined in the meta.txt heredoc only, which is why
# a tester running V4.91-harvest against a V4.92-arms repo went unnoticed until
# somebody read a bundle's meta.txt after the fact (2026-08-12).
WRAPPER_VERSION="OpenShim-upload-20261227-corelist"
# Overwritten by every launch, so the previous session's copy is kept as
# <name>.prelaunch.<ext> in the bundle. Keep in step with $PrelaunchLogFiles
# in openshim_wrap.ps1.
PRELAUNCH_LOG_FILES=(BZOgreLogfile.log openshim_crash.log crc32host.log crc32mission.log openshim_boot_stall.log)
PRELAUNCH_DIR=""

# Discord's webhook attachment cap is ~10 MB for an unboosted server. Stay
# under it with room for the multipart envelope.
MAX_PART_BYTES=$((9 * 1024 * 1024))

# Where the wrapper's own account of itself goes.
#
# log() used to write to stderr and nowhere else.  Under a sandboxed Steam that
# stderr is unreachable, so on 2026-08-12 the question "why did his logs take
# five minutes?" could not be answered from anything the tester was able to
# hand over — the bundle does not carry it and no file existed.  The answer
# turned out to be ordinary (the snap runtime has no curl or python3, so the
# wrapper parked and a 10-minute timer drained it), but nothing on that
# machine could say so.  Now it can.
LOG_FILE="$CONF_DIR/openshim_wrap.log"
LOG_MAX_BYTES=$((256 * 1024))

log() {
    printf '[openshim_wrap] %s\n' "$*" >&2
    # Best effort, always: a wrapper that dies because it could not write its
    # own log would be worse than one that logs nothing.  CONF_DIR may not
    # exist yet on the very first run.
    {
        # Only reach for mkdir when the directory is genuinely absent. In the
        # sandbox layout CONF_DIR is the wrapper's own directory and always
        # exists, and the environments where logging matters most are exactly
        # the toolless ones — needing a binary to record that no binaries are
        # available is how this stays undiagnosable.
        [[ -d "$CONF_DIR" ]] || mkdir -p "$CONF_DIR" 2>/dev/null || return 0
        # Single-file rotation, so an unattended machine cannot fill its disk
        # with retry chatter. Best-effort for the same reason as above: if wc
        # or mv is absent the log keeps growing, which beats not writing it.
        if [[ -f "$LOG_FILE" ]]; then
            local sz
            sz="$(wc -c <"$LOG_FILE" 2>/dev/null || echo 0)"
            if [[ "$sz" =~ ^[0-9]+$ ]] && (( sz > LOG_MAX_BYTES )); then
                mv -f "$LOG_FILE" "$LOG_FILE.1" 2>/dev/null || true
            fi
        fi
        printf '%s [%s] %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ 2>/dev/null || echo '?')" \
               "$$" "$*" >>"$LOG_FILE" 2>/dev/null || true
    } 2>/dev/null || true
}

usage() {
    cat <<'EOF'
Usage:
  openshim_wrap.sh --setup            configure the webhook and player name
  openshim_wrap.sh --retry            send anything parked in the outbox and exit
  openshim_wrap.sh --status           show configuration and outbox state
  openshim_wrap.sh %command% [args...] launch the game, then bundle and upload

Steam launch options (Linux):
  native / Flatpak:
    WINEDLLOVERRIDES="winmm=n,b;dsound=n,b" "${XDG_DATA_HOME:-$HOME/.local/share}/openshim/openshim_wrap.sh" %command%
  Snap:
    WINEDLLOVERRIDES="winmm=n,b;dsound=n,b" "$SNAP_USER_COMMON/.local/share/openshim/openshim_wrap.sh" %command%

Steam evaluates launch options through a shell. Flatpak remaps XDG_DATA_HOME
into its sandbox, so the first line finds the wrapper at
~/.local/share/openshim/ on a native install and at
~/.var/app/com.valvesoftware.Steam/data/openshim/ under Flatpak. Snap
remaps HOME itself and its sandbox cannot read the host's dot-dirs at all —
with the XDG line the exec target does not exist and the game never launches
— so its line uses $SNAP_USER_COMMON, which snapd always sets inside the
sandbox, and the wrapper must live at
~/snap/steam/common/.local/share/openshim/ (the installer puts it there).

Everything before %command% is an environment variable; everything after it is
an argument to the game. The wrapper itself goes immediately before %command%.
EOF
}

# ── Configuration ────────────────────────────────────────────────────────────

load_conf() {
    OPENSHIM_WEBHOOK=""
    OPENSHIM_PLAYER=""
    OPENSHIM_INCLUDE_PROTON=0
    # Menu-only uploads default ON: a skipped bundle and a broken uploader look
    # identical from the Discord channel, and testers reported the uploader as
    # broken when it had just decided their session was uninteresting. The
    # bundles are a few kB. OPENSHIM_UPLOAD_MENU=0 in upload.conf restores the skip.
    OPENSHIM_UPLOAD_MENU=1
    BZ_WEBHOOK=""
    BZ_PLAYER=""
    BZ_INCLUDE_PROTON=0
    BZ_UPLOAD_MENU=""
    if [[ -f "$CONF_FILE" ]]; then
        # shellcheck disable=SC1090
        source "$CONF_FILE"
    fi
    [[ -z "$OPENSHIM_WEBHOOK" && -n "${BZ_WEBHOOK:-}" ]] && OPENSHIM_WEBHOOK="$BZ_WEBHOOK"
    [[ -z "$OPENSHIM_PLAYER" && -n "${BZ_PLAYER:-}" ]] && OPENSHIM_PLAYER="$BZ_PLAYER"
    [[ -z "${OPENSHIM_INCLUDE_PROTON:-}" && -n "${BZ_INCLUDE_PROTON:-}" ]] && OPENSHIM_INCLUDE_PROTON="$BZ_INCLUDE_PROTON"
    [[ -n "${BZ_UPLOAD_MENU:-}" ]] && OPENSHIM_UPLOAD_MENU="$BZ_UPLOAD_MENU"
    OPENSHIM_WEBHOOK="${OPENSHIM_UPLOAD_WEBHOOK:-${BZ_UPLOAD_WEBHOOK:-$OPENSHIM_WEBHOOK}}"
}

do_setup() {
    # Under `curl | bash` stdin holds the piped script itself; prompts must
    # talk to the terminal or read would eat installer text as answers.  A
    # permission check on /dev/tty is not enough: without a controlling
    # terminal the node is "readable" but opening it fails.
    if [[ ! -t 0 ]]; then
        if { : < /dev/tty; } 2>/dev/null; then
            exec < /dev/tty
        else
            log "no interactive terminal; run --setup from a terminal"
            return 1
        fi
    fi
    mkdir -p "$CONF_DIR"
    load_conf

    cat <<'EOF'

openshim_wrap setup
-----------------
The webhook URL is pinned in the private Discord channel the bundles land in.
It is a weak secret: anyone holding it can post to that one channel, nothing
more. It is never written to the repo, and it must not be pasted anywhere
public - Discord auto-revokes webhook URLs that appear on GitHub.

EOF
    local url player proton
    read -r -p "Discord webhook URL${OPENSHIM_WEBHOOK:+ [keep existing]}: " url
    [[ -z "$url" ]] && url="$OPENSHIM_WEBHOOK"
    if [[ -z "$url" ]]; then
        log "no webhook URL given; nothing saved"
        return 1
    fi
    if [[ "$url" != https://discord.com/api/webhooks/* \
       && "$url" != https://discordapp.com/api/webhooks/* ]]; then
        log "that does not look like a Discord webhook URL"
        log "expected https://discord.com/api/webhooks/<id>/<token>"
        return 1
    fi

    read -r -p "Your player name (empty = your in-game name, read from BZLogger at upload time)${OPENSHIM_PLAYER:+ [$OPENSHIM_PLAYER]}: " player
    [[ -z "$player" ]] && player="$OPENSHIM_PLAYER"

    read -r -p "Include Proton logs? They are large. [y/N] " proton
    if [[ "$proton" == "y" || "$proton" == "Y" ]]; then proton=1; else proton=0; fi

    umask 077
    cat >"$CONF_FILE" <<EOF
# Written by openshim_wrap.sh --setup. Do not commit this file.
OPENSHIM_WEBHOOK='$url'
OPENSHIM_PLAYER='$player'
OPENSHIM_INCLUDE_PROTON=$proton
EOF
    chmod 600 "$CONF_FILE"
    log "saved $CONF_FILE (mode 600)"

    echo
    echo "Now set your Steam launch options for Battlezone 98 Redux to:"
    echo
    # The standardized line: identical for native and Flatpak, because Steam
    # evaluates launch options through a shell and Flatpak remaps
    # XDG_DATA_HOME into its sandbox. The Snap copy needs its own line —
    # snap remaps HOME and blocks the host's dot-dirs, so only
    # $SNAP_USER_COMMON resolves reliably inside that sandbox. Fall back to
    # this script's real path only when it is installed somewhere
    # non-standard.
    local self_real
    self_real="$(readlink -f "$0")"
    if [[ "$self_real" == "$HOME/snap/steam/common/"* ]]; then
        echo '  WINEDLLOVERRIDES="winmm=n,b;dsound=n,b" "$SNAP_USER_COMMON/.local/share/openshim/openshim_wrap.sh" %command%'
    elif [[ "$self_real" == "$(readlink -f "${XDG_DATA_HOME:-$HOME/.local/share}/openshim/openshim_wrap.sh" 2>/dev/null || true)" ]]; then
        echo '  WINEDLLOVERRIDES="winmm=n,b;dsound=n,b" "${XDG_DATA_HOME:-$HOME/.local/share}/openshim/openshim_wrap.sh" %command%'
    else
        echo "  WINEDLLOVERRIDES=\"winmm=n,b;dsound=n,b\" $self_real %command%"
    fi
    echo
    echo "Order matters. Everything before %command% is an environment variable;"
    echo "everything after it is an argument handed to the game."
    echo
    echo "What gets sent: openshim.log, openshim_crash.log, the proxy log,"
    echo "BZLogger (before and after), multi.ini, the loader and Ogre logs,"
    echo "the game's file-check logs, any netcode traces you turned on, and a"
    echo "meta file."
    echo "Bundles contain every peer's public IP, which is why the destination"
    echo "is a private channel."
    echo
    echo "Copy the launch line printed above. Don't guess between native/Flatpak"
    echo "and Snap: a wrapper path that does not exist inside the sandbox kills"
    echo "the launch instead of starting the game."
}

do_status() {
    load_conf
    # First line, because "which version is this tester on?" is the question
    # that has to be answerable before any of the others mean anything.
    echo "wrapper     : $WRAPPER_VERSION"
    echo "             $(readlink -f -- "${BASH_SOURCE[0]}")"
    echo "config file : $CONF_FILE $( [[ -f "$CONF_FILE" ]] && echo '(present)' || echo '(MISSING - run --setup)')"
    echo "webhook     : $( [[ -n "$OPENSHIM_WEBHOOK" ]] && echo 'configured' || echo 'NOT SET')"
    echo "player      : ${OPENSHIM_PLAYER:-<auto: in-game name, read from BZLogger at upload time>}"
    echo "proton logs : $( [[ "${OPENSHIM_INCLUDE_PROTON:-0}" == "1" ]] && echo included || echo skipped)"
    echo "outbox      : $OUTBOX"
    if [[ -d "$OUTBOX" ]]; then
        local n
        n="$(find "$OUTBOX" -maxdepth 1 -type f \( -name '*.tar.xz*' -o -name '*.tar.gz*' \) ! -name '*.msg' 2>/dev/null | wc -l)"
        echo "              $n bundle(s) waiting"
    else
        echo "              empty"
    fi
    echo "uploader    : $(command -v curl >/dev/null 2>&1 && echo 'curl' \
                          || { command -v python3 >/dev/null 2>&1 && echo 'python3 (stdlib)'; } \
                          || echo 'NONE here - bundles park for the host-side drain')"
    echo "log         : $LOG_FILE $( [[ -f "$LOG_FILE" ]] && echo '(present)' || echo '(nothing logged yet)')"
    if [[ -f "$LOG_FILE" ]]; then
        echo "last lines  :"
        tail -n 5 "$LOG_FILE" 2>/dev/null | sed 's/^/              /'
    fi
}

# ── Helpers ──────────────────────────────────────────────────────────────────

# Steam runs launch options inside its runtime environment: LD_PRELOAD
# injects gameoverlayrenderer.so into every child and LD_LIBRARY_PATH points
# at Steam's own libraries, which breaks host binaries — observed 2026-07-28
# in the Flatpak, where the post-game curl failed and the bundle parked while
# the identical retry outside that environment sailed through.  The game must
# keep Steam's environment; the wrapper's helpers must not.
clean_env() { env -u LD_PRELOAD -u LD_LIBRARY_PATH -u LD_AUDIT "$@"; }

resolve_hostname() {
    local h=""
    command -v hostnamectl >/dev/null 2>&1 && h="$(hostnamectl --static 2>/dev/null || true)"
    [[ -z "$h" ]] && command -v hostname >/dev/null 2>&1 && h="$(hostname 2>/dev/null || true)"
    [[ -z "$h" && -r /etc/hostname ]] && h="$(tr -d '\n' </etc/hostname 2>/dev/null || true)"
    [[ -z "$h" ]] && h="${HOSTNAME:-unknown-host}"
    printf '%s' "$h" | tr -c 'A-Za-z0-9._-' '-'
}

# The name the bundle carries must be the name the game itself uses — the
# one every peer's BZLogger prints in its Adding Player lines, so bundles
# and cross-log analysis agree on who is who. The session's own log states
# it outright:
#   Authenticated to BZRNet As S<steamid>:<name>
# and unlike the Adding Player lines this one only ever names the LOCAL
# player. Field-tested the hard way: the Steam persona in loginusers.vdf is
# a login-time snapshot that matched nobody's in-game name.
# OpenShim writes logs/name; the stock game writes name in the game root.
harvested_path() {
    local game_dir="$1" name="$2"
    [[ -n "$game_dir" ]] || return 1
    if [[ -f "$game_dir/logs/$name" ]]; then
        printf '%s' "$game_dir/logs/$name"
        return 0
    fi
    if [[ -f "$game_dir/$name" ]]; then
        printf '%s' "$game_dir/$name"
        return 0
    fi
    return 1
}

game_player_name() {
    local game_dir="$1" log
    log="$(harvested_path "$game_dir" "BZLogger.txt" || true)"
    [[ -n "$log" ]] || return 1
    # OpenShim's repeat limiter quotes the line and appends a count; that
    # suffix is not part of the name.
    sed -n 's/.*Authenticated to BZRNet As S[0-9]*://p' "$log" | tail -1 |
        sed 's/ x[0-9]* in the last [0-9]*s (OpenShim rate-limits repeats)[[:space:]]*$//'
}

# Fallback only, for a session that died before authenticating: the Steam
# persona of the "MostRecent" "1" block in Steam's config/loginusers.vdf.
# The Steam root is wherever steamapps/ hangs off, which works unchanged for
# native, Flatpak and Snap installs.
steam_player_name() {
    local game_dir="$1"
    [[ -n "$game_dir" ]] || return 1
    local vdf="${game_dir%/steamapps/*}/config/loginusers.vdf"
    [[ -f "$vdf" ]] || return 1
    # Single-account files often carry no MostRecent flag at all; fall back
    # to the last account in the file.
    awk -F'"' '
        tolower($2) == "personaname" && $4 != "" { name = $4 }
        tolower($2) == "mostrecent" && $4 == "1" && name != "" { print name; found = 1; exit }
        END { if (!found && name != "") print name }
    ' "$vdf"
}

# What would catch a crash dump on this machine, if anything. Report-only:
# the 2026-08-03 Windows map-load crash produced no dump and nobody knew none
# could exist until the bundle was already the only evidence.
crash_capture_status() {
    local pattern
    if [[ -n "${OPENSHIM_CORE_PATTERN+x}" ]]; then
        pattern="$OPENSHIM_CORE_PATTERN"
    else
        pattern="$(cat /proc/sys/kernel/core_pattern 2>/dev/null || true)"
    fi
    case "$pattern" in
        *systemd-coredump*) echo "systemd-coredump" ;;
        \|*)                echo "piped:${pattern%% *}" ;;
        "")                 echo "unknown" ;;
        *)
            if [[ "$(ulimit -c 2>/dev/null || echo 0)" == "0" ]]; then
                echo "NONE (core_pattern=$pattern but ulimit -c is 0)"
            else
                echo "file:$pattern"
            fi
            ;;
    esac
}

# systemd-coredump can be configured even when the wrapper cannot inspect it
# (for example, coredumpctl is absent from a Steam sandbox). Keep that distinct
# from a host where the kernel is not routing cores to systemd at all.
coredump_capture_availability() {
    if [[ "$(crash_capture_status)" != "systemd-coredump" ]]; then
        echo "unavailable:not-systemd-coredump"
    elif ! command -v "${OPENSHIM_COREDUMPCTL_BIN:-coredumpctl}" >/dev/null 2>&1; then
        echo "unavailable:coredumpctl-not-found"
    else
        echo "available"
    fi
}

coredump_permission_error() {
    grep -Eqi 'permission denied|access denied|not permitted|insufficient permissions' "$1" 2>/dev/null
}

# Score coredumpctl's human-readable `info` output without accepting a generic
# Wine crash on the same machine. The session time window is enforced by every
# coredumpctl query; this adds process/executable identity. Exact game path is
# strongest, the game executable name is still strong (Wine command lines use
# Windows paths on some hosts), and the truncated Linux comm plus a Wine/Proton
# executable is the conservative fallback.
coredump_match_score() {
    local info_file="$1" game_dir="$2" expected_uid="${3:-$(id -u)}" info_lower game_lower
    if ! grep -Eq "^[[:space:]]*UID:[[:space:]]*$expected_uid([[:space:](]|$)" "$info_file" 2>/dev/null; then
        echo 0
        return 0
    fi
    info_lower="$(tr '[:upper:]' '[:lower:]' <"$info_file" 2>/dev/null || true)"
    game_lower="$(printf '%s' "$game_dir" | tr '[:upper:]' '[:lower:]')"

    if [[ -n "$game_lower" && "$info_lower" == *"$game_lower"* \
       && "$info_lower" == *"battlezone98redux.exe"* ]]; then
        echo 100
    elif [[ "$info_lower" == *"battlezone98redux.exe"* ]]; then
        echo 80
    elif grep -Eqi '^[[:space:]]*PID:.*\(battlezone98r(edux)?' "$info_file" 2>/dev/null \
      && grep -Eqi '^[[:space:]]*Executable:.*(wine|proton)' "$info_file" 2>/dev/null; then
        echo 60
    else
        echo 0
    fi
}

bounded_copy() {
    local src="$1" dest="$2" limit="${3:-524288}" size
    size="$(stat -c %s "$src" 2>/dev/null || echo 0)"
    head -c "$limit" "$src" >"$dest" 2>/dev/null || cp -f "$src" "$dest"
    if [[ "$size" =~ ^[0-9]+$ ]] && (( size > limit )); then
        printf '\n[OpenShim: output truncated at %s bytes]\n' "$limit" >>"$dest"
    fi
}

# Add coredump evidence for an abnormal just-finished session. No raw core is
# exported: coredumpctl info and a bounded batch debugger trace are sufficient
# for a support bundle and avoid turning one crash into a multi-gigabyte upload.
collect_systemd_coredump() {
    local bundle="$1" meta="$2" game_dir="$3" session_start="$4" session_end="$5" termination="$6"
    local availability tool query_start query_until query_out query_err session_uid
    availability="$(coredump_capture_availability)"
    echo "coredump_capture=$availability" >>"$meta"

    case "$termination" in
        clean|clean-with-exception|clean-with-handled-faults)
            echo "coredump_match=not-attempted-clean-termination" >>"$meta"
            echo "coredump_metadata=not-captured" >>"$meta"
            echo "coredump_backtrace=not-attempted" >>"$meta"
            return 0
            ;;
    esac

    if [[ "$availability" != "available" ]]; then
        echo "coredump_match=not-attempted-capture-unavailable" >>"$meta"
        echo "coredump_metadata=not-captured" >>"$meta"
        echo "coredump_backtrace=not-attempted" >>"$meta"
        return 0
    fi

    tool="${OPENSHIM_COREDUMPCTL_BIN:-coredumpctl}"
    query_start=$(( session_start > 5 ? session_start - 5 : 0 ))
    query_until=$(( session_end + 15 ))
    session_uid="$(id -u)"
    query_out="$bundle/.coredump-pids"
    query_err="$bundle/.coredump-query.err"
    {
        echo "query_since_epoch=$query_start"
        echo "query_until_epoch=$query_until"
        echo "query_uid=$session_uid"
        echo "game_dir=$game_dir"
        echo "termination_kind=$termination"
    } >"$bundle/systemd-coredump.query.txt"
    echo "coredump_query_since_epoch=$query_start" >>"$meta"
    echo "coredump_query_until_epoch=$query_until" >>"$meta"

    # The verb is required: "list" is only implied when nothing else follows, so
    # without it coredumpctl takes the match for a verb and fails (#1900).
    if ! LC_ALL=C clean_env "$tool" --no-pager --no-legend --reverse \
            --since "@$query_start" --until "@$query_until" \
            --field=COREDUMP_PID list "COREDUMP_UID=$session_uid" >"$query_out" 2>"$query_err"; then
        bounded_copy "$query_err" "$bundle/.coredump-query-bounded"
        cat "$bundle/.coredump-query-bounded" >>"$bundle/systemd-coredump.query.txt"
        if coredump_permission_error "$query_err"; then
            echo "coredump_match=permission-denied" >>"$meta"
        elif grep -Eqi 'no coredumps found|no matching.*core|no entries' "$query_err" 2>/dev/null; then
            echo "coredump_match=no-matching-dump" >>"$meta"
        else
            echo "coredump_match=query-failed" >>"$meta"
        fi
        echo "coredump_metadata=not-captured" >>"$meta"
        echo "coredump_backtrace=not-attempted" >>"$meta"
        rm -f "$query_out" "$query_err" "$bundle/.coredump-query-bounded"
        return 0
    fi

    if [[ ! -s "$query_out" ]]; then
        echo "No coredumps were listed in the session time window." >>"$bundle/systemd-coredump.query.txt"
        echo "coredump_match=no-matching-dump" >>"$meta"
        echo "coredump_metadata=not-captured" >>"$meta"
        echo "coredump_backtrace=not-attempted" >>"$meta"
        rm -f "$query_out" "$query_err"
        return 0
    fi

    local pid info_file info_err score best_score=0 best_pid="" best_info="" saw_permission=0
    while IFS= read -r pid; do
        [[ "$pid" =~ ^[0-9]+$ ]] || continue
        info_file="$bundle/.coredump-info-$pid"
        info_err="$bundle/.coredump-info-$pid.err"
        if ! LC_ALL=C clean_env "$tool" --no-pager -1 --since "@$query_start" --until "@$query_until" \
                info "COREDUMP_PID=$pid" >"$info_file" 2>"$info_err"; then
            coredump_permission_error "$info_err" && saw_permission=1
            rm -f "$info_file" "$info_err"
            continue
        fi
        score="$(coredump_match_score "$info_file" "$game_dir" "$session_uid")"
        if [[ "$score" =~ ^[0-9]+$ ]] && (( score > best_score )); then
            best_score="$score"
            best_pid="$pid"
            best_info="$info_file"
        fi
        rm -f "$info_err"
    done <"$query_out"

    if [[ -z "$best_pid" ]]; then
        if (( saw_permission )); then
            echo "Some candidate metadata could not be read: permission denied." >>"$bundle/systemd-coredump.query.txt"
            echo "coredump_match=permission-denied" >>"$meta"
        else
            echo "Candidates existed, but none matched Battlezone/Wine/Proton identity." >>"$bundle/systemd-coredump.query.txt"
            echo "coredump_match=no-matching-dump" >>"$meta"
        fi
        echo "coredump_metadata=not-captured" >>"$meta"
        echo "coredump_backtrace=not-attempted" >>"$meta"
        rm -f "$query_out" "$query_err" "$bundle"/.coredump-info-*
        return 0
    fi

    bounded_copy "$best_info" "$bundle/systemd-coredump.metadata.txt"
    echo "matched_pid=$best_pid" >>"$bundle/systemd-coredump.query.txt"
    echo "match_score=$best_score" >>"$bundle/systemd-coredump.query.txt"
    echo "coredump_match=found" >>"$meta"
    echo "coredump_pid=$best_pid" >>"$meta"
    echo "coredump_match_score=$best_score" >>"$meta"
    echo "coredump_metadata=captured" >>"$meta"

    if grep -Eqi 'Stack trace of thread|(^|[[:space:]])#[0-9]+[[:space:]]' "$best_info" 2>/dev/null; then
        echo "coredump_backtrace=captured" >>"$meta"
        echo "coredump_backtrace_source=metadata" >>"$meta"
    else
        local bt_tmp="$bundle/.coredump-backtrace" bt_status bt_value
        if LC_ALL=C clean_env "$tool" --no-pager --since "@$query_start" --until "@$query_until" \
                --debugger-arguments="-batch -nx -ex 'set pagination off' -ex 'thread apply all bt'" \
                debug "COREDUMP_PID=$best_pid" >"$bt_tmp" 2>&1; then
            bt_status=0
        else
            bt_status=$?
        fi
        bounded_copy "$bt_tmp" "$bundle/systemd-coredump.backtrace.txt"
        if grep -Eq '(^|[[:space:]])#[0-9]+[[:space:]]' "$bt_tmp" 2>/dev/null; then
            bt_value="captured"
        elif coredump_permission_error "$bt_tmp"; then
            bt_value="permission-denied"
        elif grep -Eqi 'core.*(not available|missing|not found)|no such file|cannot access.*core' "$bt_tmp" 2>/dev/null; then
            bt_value="unavailable:core-not-accessible"
        elif (( bt_status != 0 )); then
            bt_value="unavailable:debugger-failed"
        else
            bt_value="unavailable:no-stack"
        fi
        echo "coredump_backtrace=$bt_value" >>"$meta"
        echo "coredump_backtrace_source=debugger" >>"$meta"
        rm -f "$bt_tmp"
    fi

    rm -f "$query_out" "$query_err" "$bundle"/.coredump-info-*
}

# The game directory is wherever the executable Steam handed us lives.
game_dir_from_command() {
    local arg
    for arg in "$@"; do
        case "$arg" in
            */battlezone98redux.exe|*/Battlezone98Redux.exe|*battlezone98redux.exe)
                dirname "$arg"; return 0 ;;
        esac
    done
    # Proton command lines bury the game path mid-list, after Steam's own
    # helpers (reaper, steam-launch-wrapper, proton).  Any argument containing
    # steamapps/common/<Game>/ names the install even when the exe pattern
    # missed — observed 2026-07-28, when the fallback below bundled Steam's
    # ubuntu12_32 runtime dir instead of the game.
    # Steam's own helpers (SteamLinuxRuntime, Proton) live under
    # steamapps/common too, so prefer the candidate that holds the game exe
    # and fall back to the first that exists at all.
    local first_dir=""
    for arg in "$@"; do
        case "$arg" in
            */steamapps/common/*/*)
                local rest="${arg#*/steamapps/common/}"
                local dir="${arg%%/steamapps/common/*}/steamapps/common/${rest%%/*}"
                [[ -d "$dir" ]] || continue
                if [[ -f "$dir/battlezone98redux.exe" || -f "$dir/BZLogger.txt" \
                   || -f "$dir/logs/openshim.log" ]]; then
                    printf '%s' "$dir"; return 0
                fi
                [[ -z "$first_dir" ]] && first_dir="$dir"
                ;;
        esac
    done
    if [[ -n "$first_dir" ]]; then
        printf '%s' "$first_dir"
        return 0
    fi
    # Last resort: the first argument that is an existing file — useful for a
    # hand-run wrapper, wrong for Steam launches (it finds Steam's reaper).
    for arg in "$@"; do
        if [[ -f "$arg" ]]; then dirname "$arg"; return 0; fi
    done
    return 1
}

# A BZLogger that never wrote "Exiting Game With Return Code" ended abruptly.
# This is the same rule tools/analyze_drops.py uses.
detect_crash() {
    local logfile="$1"
    [[ -f "$logfile" ]] || return 1
    if tail -c 200000 "$logfile" 2>/dev/null | grep -q 'Exiting Game With Return Code'; then
        return 1
    fi
    return 0
}

# Describe how the wrapped command ended without promoting every abrupt stop
# to a game crash. In particular, bash reports SIGINT as 128 + 2 = 130; that
# is what a terminal Ctrl+C produced in PiercingXX's 2026-09-13 bundle while
# the game was still writing normal lobby telemetry. A non-empty, session-fresh
# OpenShim crash report is independent evidence and gets its own classification.
# A crash log holding only [FIRST-CHANCE] lines records faults that were
# handled: with exit 0, no [CRASH] record and no fresh dump the session is not
# a crash (KingFurykiller's 2026-11 bundles ran on for 15-20 minutes).
classify_termination() {
    local exit_code="$1" logfile="$2" exception_evidence="$3" crash_record="${4:-$3}"

    # Only this session's BZLogger is bundled, so none means the game never
    # got as far as writing one. Exit codes and crash evidence still count.
    if [[ -f "$logfile" ]] && ! detect_crash "$logfile"; then
        if [[ "$exception_evidence" == "1" ]]; then
            echo "clean-with-exception"
        else
            echo "clean"
        fi
        return 0
    fi

    if [[ "$exception_evidence" == "1" ]]; then
        if [[ "$crash_record" != "1" && "$exit_code" == "0" ]]; then
            echo "clean-with-handled-faults"
        else
            echo "crash-with-exception"
        fi
        return 0
    fi

    case "$exit_code" in
        130) echo "interrupted-sigint" ;;
        143) echo "terminated-sigterm" ;;
        137) echo "killed-sigkill" ;;
        *)
            if [[ -f "$logfile" ]]; then echo "abrupt-exit"; else echo "game-not-started"; fi ;;
    esac
}

session_summary() {
    local logfile="$1"
    local map="unknown"
    if [[ -f "$logfile" ]]; then
        map="$(grep -o 'Launching Network Game .*, Map [^,]*' "$logfile" 2>/dev/null \
               | tail -1 | sed 's/.*Map //' || true)"
        [[ -z "$map" ]] && map="unknown"
    fi
    printf '%s' "$map"
}

# ── Self-refresh ─────────────────────────────────────────────────────────────

# Nothing but install_linux.sh used to replace the installed wrapper, so an
# OpenShim update left it as it was: in 2026-12 two testers still ran wrappers
# from September and November, and one of those lost a crash bundle to an
# outbox bug main had fixed weeks before (#1647).
#
# Now OpenShim itself carries this file. The game is launched with
# OPENSHIM_UPLOAD_WRAPPER_VERSION set (see Main), and a build that ships a
# newer wrapper writes it to openshim/tools/upload/ in the game folder. That
# copy replaces the installed one here, after the checks below.

# The YYYYMMDD of an "OpenShim-upload-YYYYMMDD-tag" version; nothing otherwise.
wrapper_version_date() {
    [[ "$1" =~ ^OpenShim-upload-([0-9]{8})(-[A-Za-z0-9._-]*)?$ ]] && printf '%s' "${BASH_REMATCH[1]}"
}

wrapper_version_of_file() {
    sed -n 's/^WRAPPER_VERSION="\([A-Za-z0-9._-]*\)"$/\1/p' "$1" 2>/dev/null | head -n 1
}

# refresh_self_from_game <game dir>
# Best effort and silent when there is nothing to do: no failure in here may
# stop the game from launching or a bundle from going out.
refresh_self_from_game() {
    local game_dir="$1" shipped self own_ver shipped_ver own_date shipped_date tmp
    # Only as the launched script. In a shell that sourced this file (the
    # tests do) "self" would be the sourced file, which nobody asked to replace.
    [[ "${BASH_SOURCE[0]}" == "$0" ]] || return 0
    [[ -n "$game_dir" ]] || return 0
    shipped="$game_dir/openshim/tools/upload/openshim_wrap.sh"
    [[ -f "$shipped" && -s "$shipped" ]] || return 0
    self="$(readlink -f -- "${BASH_SOURCE[0]}" 2>/dev/null || true)"
    [[ -n "$self" && -f "$self" ]] || return 0

    # Compare with the file on disk, not with the code that is running: after
    # a refresh the two differ until the next launch, and the second check of
    # the same launch must not copy again.
    own_ver="$(wrapper_version_of_file "$self")"
    [[ -n "$own_ver" ]] || own_ver="$WRAPPER_VERSION"
    shipped_ver="$(wrapper_version_of_file "$shipped")"
    own_date="$(wrapper_version_date "$own_ver")"
    shipped_date="$(wrapper_version_date "$shipped_ver")"
    # A later date, or the same date under another name (two versions cut on
    # one day; the copy OpenShim carries is taken as the later). Never an
    # earlier date: a tester who installed a newer wrapper by hand keeps it
    # over an older OpenShim build's copy. Keep in step with Decide in
    # include/upload_wrapper_ship_policy.h.
    [[ -n "$own_date" && -n "$shipped_date" ]] || return 0
    (( 10#$shipped_date > 10#$own_date )) ||
        { (( 10#$shipped_date == 10#$own_date )) && [[ "$shipped_ver" != "$own_ver" ]]; } || return 0

    # The copy becomes the thing Steam executes, so refuse anything that is
    # not plainly a whole bash wrapper: a truncated write, CRLF line endings
    # (bash would look for "bash\r"), or a file that does not parse.
    if [[ "$(head -n 1 "$shipped" 2>/dev/null)" != '#!/usr/bin/env bash' ]] \
       || grep -q $'\r' "$shipped" 2>/dev/null \
       || ! clean_env "${BASH:-bash}" -n "$shipped" 2>/dev/null; then
        log "wrapper update skipped: the copy shipped with OpenShim ($shipped_ver) failed its checks"
        return 0
    fi

    # A new file moved into place, never a write over this one: bash reads a
    # running script as it goes, and this script is running.
    tmp="$self.new.$$"
    if cp -f "$shipped" "$tmp" 2>/dev/null && chmod +x "$tmp" 2>/dev/null \
       && mv -f "$tmp" "$self" 2>/dev/null; then
        log "wrapper updated $own_ver -> $shipped_ver (from the copy shipped with OpenShim; used from the next launch)"
        # Taken, so gone: left behind it would undo a tester's later return
        # to an older wrapper. OpenShim writes it again whenever it is needed.
        rm -f "$shipped" 2>/dev/null
    else
        rm -f "$tmp" 2>/dev/null
        log "wrapper update skipped: could not replace $self"
    fi
    return 0
}

# ── Upload ───────────────────────────────────────────────────────────────────

# Pure bash on purpose: the message is generated by this script, so only the
# characters it can actually contain need escaping. This used to shell out to
# python3 for json.dumps, which silently added python3 to the upload's
# requirements — see post_file for why every dependency here matters.
json_escape() {
    local s="$1"
    s=${s//\\/\\\\}
    s=${s//\"/\\\"}
    s=${s//$'\n'/\\n}
    s=${s//$'\t'/\\t}
    printf '%s' "$s"
}

# Discord needs multipart/form-data. curl is the natural tool but is NOT a
# given: the Steam snap's runtime ships neither curl nor python3, and stock
# Ubuntu desktop ships python3 but not curl. So: curl if present, else a
# python3 stdlib uploader (covers a stock Ubuntu host shell, where --retry
# drains bundles the snap sandbox had to park), else park.
# Seconds to wait before retrying a 429, from the answer's retry_after:
# rounded up, 5 when absent, at most 60 so a launch is never held up for long.
retry_after_seconds() {
    local s
    s="$(printf '%s' "$1" | sed -n 's/.*"retry_after"[[:space:]]*:[[:space:]]*\([0-9]\{1,6\}\).*/\1/p')"
    s=$(( 10#${s:-4} + 1 ))
    (( s > 60 )) && s=60
    echo "$s"
}

# post_file <file> <message> [1 = this is the retry after a 429]
post_file() {
    local file="$1" message="$2" retried="${3:-0}"
    load_conf
    if [[ -z "$OPENSHIM_WEBHOOK" ]]; then
        return 1
    fi
    local payload
    payload="{\"content\": \"$(json_escape "$message")\"}"
    # Which uploader ran, and how long it took, are the two facts every upload
    # question so far has turned on.  Record them before and after, so a
    # timeout leaves the "starting" line behind even when nothing returns.
    local t0 rc
    t0="$(date +%s 2>/dev/null || echo 0)"
    local sz
    sz="$(wc -c <"$file" 2>/dev/null || echo '?')"
    if command -v curl >/dev/null 2>&1; then
        log "upload: curl, $(basename "$file") ($sz bytes)"
        # No --fail: it drops the body, which is where the server says why it
        # refused. The status is the last line of the output instead.
        local out code answer=""
        out="$(clean_env curl --silent --show-error --max-time 300 \
             -w '\n%{http_code}' \
             --form-string "payload_json=$payload" \
             -F "file1=@$file" \
             "$OPENSHIM_WEBHOOK")"
        rc=$?
        code="${out##*$'\n'}"
        if [[ $rc -eq 0 && "$code" != 2* ]]; then
            rc=22
            answer="$(printf '%s' "${out%$'\n'*}" | tr -d '\000-\037' | cut -c1-300)"
        fi
        log "upload: curl finished rc=$rc HTTP $code after $(( $(date +%s 2>/dev/null || echo 0) - t0 ))s${answer:+: $answer}"
        if [[ "$code" == 429 && "$retried" != 1 ]]; then
            local wait_s
            wait_s="$(retry_after_seconds "$answer")"
            log "upload: rate limited; retrying once in ${wait_s}s"
            sleep "$wait_s"
            post_file "$file" "$message" 1
            return $?
        fi
        # The server answered and refused this bundle: retrying the same bytes
        # will not help. flush_outbox counts these. 408 and 429 are about the
        # moment, not the bundle.
        if [[ "$code" == 4* && "$code" != 408 && "$code" != 429 ]]; then UPLOAD_REJECTED=1; fi
        return $rc
    fi
    if command -v python3 >/dev/null 2>&1; then
        log "upload: python3 stdlib, $(basename "$file") ($sz bytes)"
        local pyout
        pyout="$(BZW_URL="$OPENSHIM_WEBHOOK" BZW_FILE="$file" BZW_PAYLOAD="$payload" \
        clean_env python3 - <<'PYEOF'
import json, os, sys, time, uuid, urllib.error, urllib.request

url = os.environ['BZW_URL']
path = os.environ['BZW_FILE']
payload = os.environ['BZW_PAYLOAD']
boundary = uuid.uuid4().hex
with open(path, 'rb') as fh:
    data = fh.read()
body = b''.join([
    b'--' + boundary.encode() + b'\r\n',
    b'Content-Disposition: form-data; name="payload_json"\r\n\r\n',
    payload.encode() + b'\r\n',
    b'--' + boundary.encode() + b'\r\n',
    ('Content-Disposition: form-data; name="file1"; filename="%s"\r\n'
     % os.path.basename(path)).encode(),
    b'Content-Type: application/octet-stream\r\n\r\n',
    data + b'\r\n',
    b'--' + boundary.encode() + b'--\r\n',
])
req = urllib.request.Request(
    url, data=body, method='POST',
    headers={'Content-Type': 'multipart/form-data; boundary=' + boundary})
for attempt in (0, 1):
    try:
        urllib.request.urlopen(req, timeout=300).read()
        break
    except urllib.error.HTTPError as e:
        answer = e.read().decode('utf-8', 'replace')
        shown = ''.join(c for c in answer if c.isprintable())[:300]
        print('HTTP %s: %s' % (e.code, shown))
        if e.code == 429 and attempt == 0:
            try:
                wait = float(json.loads(answer)['retry_after'])
            except Exception:
                wait = 5.0
            time.sleep(min(max(wait, 0.0) + 1, 60))
            continue
        # 408 and 429 are about the moment, not the bundle.
        sys.exit(22 if 400 <= e.code < 500 and e.code not in (408, 429) else 1)
    except Exception as e:
        print(e)
        sys.exit(1)
PYEOF
)"
        rc=$?
        if [[ $rc -eq 22 ]]; then UPLOAD_REJECTED=1; fi
        log "upload: python3 finished rc=$rc after $(( $(date +%s 2>/dev/null || echo 0) - t0 ))s${pyout:+: ${pyout//$'\n'/ | }}"
        return $rc
    fi
    # The Steam snap's runtime is exactly this case, every single time. It is
    # not a failure and must not read like one: the bundle parks and the
    # host-side drain unit sends it. See install_linux.sh.
    log "no curl and no python3 in this environment (the Steam snap runtime has"
    log "neither) — parking the bundle for the host-side drain to send"
    return 1
}

# Park a bundle for the next wrapped launch rather than losing it.
park() {
    local file="$1" message="$2"
    mkdir -p "$OUTBOX"
    mv -f "$file" "$OUTBOX/" 2>/dev/null || cp -f "$file" "$OUTBOX/"
    printf '%s' "$message" >"$OUTBOX/$(basename "$file").msg"
    log "upload failed; parked in $OUTBOX (retried on the next wrapped launch)"
}

# A bundle the server refuses (HTTP 4xx) this many times is deleted, so one
# bad bundle cannot block the queue forever (2026-12: one parked since
# 2026-11-22 was retried, and refused, on every launch).
OUTBOX_MAX_REJECTIONS=3

flush_outbox() {
    [[ -d "$OUTBOX" ]] || return 0
    local f msg tries
    for f in "$OUTBOX"/*.tar.xz "$OUTBOX"/*.tar.gz "$OUTBOX"/*.tar.xz.part* "$OUTBOX"/*.tar.gz.part*; do
        [[ -e "$f" ]] || continue
        [[ "$f" == *.msg || "$f" == *.tries ]] && continue
        msg="(retry) $(basename "$f")"
        [[ -f "$f.msg" ]] && msg="$(cat "$f.msg")"
        UPLOAD_REJECTED=0
        if post_file "$f" "$msg"; then
            log "uploaded parked bundle $(basename "$f")"
            rm -f "$f" "$f.msg" "$f.tries"
        elif [[ $UPLOAD_REJECTED -eq 1 ]]; then
            tries=$(( $(cat "$f.tries" 2>/dev/null || echo 0) + 1 ))
            if (( tries >= OUTBOX_MAX_REJECTIONS )); then
                log "parked bundle $(basename "$f") refused $tries times; deleting it (its message: ${msg//$'\n'/ })"
                rm -f "$f" "$f.msg" "$f.tries"
            else
                echo "$tries" >"$f.tries"
                log "parked bundle $(basename "$f") refused ($tries/$OUTBOX_MAX_REJECTIONS); trying the next one"
            fi
        else
            log "parked bundle still not uploadable; leaving it"
            return 0
        fi
    done
}

# Files that persist after the session that wrote them, so with logging off a
# bundle would ship YESTERDAY'S copy looking current (happened 2026-08-03 with
# the capture ring). Only take them if written during this session; the
# splitter already handles Discord's 10 MB cap.
#
#   * buffer-capture files (bz_buffer_log.*, capture_verify.txt)
#   * logs/BZOgreLogfile.log: Ogre's renderer log. Render-device and resource
#     failures land here, not in openshim.log.
#   * logs/crc32host.log, logs/crc32mission.log: the game's file-check logs,
#     the evidence for a "files do not match" multiplayer rejection.
#   * the opt-in netcode traces (bzrnet_trace.jsonl, bzrnet_session.json,
#     bz_relay_control.jsonl): present only when the tester turned them on.
#   * bzloader.log, beside the exe: the plugin host's log. When
#     plugins/openshim.dll fails to load, openshim.log is never written and
#     this is the only record of why. It is append-only across runs, so only
#     its tail rides along.
#
# The in-game troubleshooting bundle (src/engine/troubleshooting_bundle.cpp)
# already collects all of these; this keeps the uploader in step with it.
# Installed mods, so a bundle shows at once whether a map's dependency is on
# disk (2026-12-12: a BZP-T player without BZP exited at map load with nothing
# logged). Keep in step with Write-WorkshopInventory in openshim_wrap.ps1.
write_workshop_inventory() {
    local game_dir="$1" out="$2" label root dir count newest
    {
        for label in steam mods; do
            if [[ "$label" == steam ]]; then root="$game_dir/../../workshop/content/301650"; else root="$game_dir/mods"; fi
            if [[ ! -d "$root" ]]; then echo "[$label] (none)"; continue; fi
            echo "[$label] $(cd "$root" && pwd)"
            for dir in "$root"/*/; do
                [[ -d "$dir" ]] || continue
                # One walk per folder: file count and newest mtime together.
                read -r count newest < <(find "$dir" -type f -printf '%T@\n' 2>/dev/null |
                    awk '{ n++; t = int($1); if (t > m) m = t } END { print n + 0, (m ? m : "") }')
                if [[ -n "$newest" ]]; then newest="$(date -u -d "@$newest" +%Y-%m-%dT%H:%M:%SZ 2>/dev/null || echo -)"; else newest="-"; fi
                echo "$(basename "$dir") files=$count newest=$newest"
            done
        done
    } >"$out" 2>/dev/null || log "workshop inventory failed"
}

# Short causes for the Discord line from OpenShim's markers ([DEPS], [ALERT],
# [EXIT]). Keep in step with Get-DiagnosisHints in openshim_wrap.ps1.
diagnosis_hints() {
    local shim_log="$1" hints="" deps alert code
    [[ -f "$shim_log" ]] || return 0
    deps="$(grep -o 'starts without required Workshop item [0-9]*' "$shim_log" 2>/dev/null | awk '{print $NF}' | sort -u | paste -sd, - | sed 's/,/, /g')"
    [[ -n "$deps" ]] && hints+=" **MISSING MOD** $deps"
    alert="$(grep -o '\[ALERT\] engine error alert (game state -\{0,1\}[0-9]*): .*' "$shim_log" 2>/dev/null | tail -1 | sed 's/^[^:]*): //')"
    if [[ -n "$alert" ]]; then
        alert="$(printf '%s' "$alert" | sed -E 's#[A-Za-z]:[\\/](Users|home)[\\/][^\\/]+#%USERPROFILE%#Ig; s#/home/[^/]+#%HOME%#g; s/[`*_~|]/ /g' | cut -c1-140)"
        hints+=" **ALERT** \`$alert\`"
    fi
    code="$(grep -o '\[EXIT\] exit(-\{0,1\}[0-9]*)' "$shim_log" 2>/dev/null | tail -1 | grep -o -- '-\{0,1\}[0-9]*' | tail -1)"
    [[ -n "$code" && "$code" != "0" ]] && hints+=" exit($code)"
    printf '%s' "$hints"
}

SESSION_LOG_FILES=(
    bz_buffer_log.bin bz_buffer_log.meta.txt capture_verify.txt
    BZOgreLogfile.log crc32host.log crc32mission.log
    bzrnet_trace.jsonl bzrnet_session.json bz_relay_control.jsonl
    openshim_boot_stall.log
)
BZLOADER_TAIL_LINES=2000

session_fresh() {
    local src="$1"
    [[ -z "${start_epoch:-}" ]] && return 0
    (( $(stat -c %Y "$src" 2>/dev/null || echo 0) >= start_epoch ))
}

# The game's and the shim's own logs. A launch that never starts the game
# leaves the previous session's copies behind; those are not this session's.
# multi.ini is settings, so its age does not matter.
harvest_current_logs() {
    local game_dir="$1" bundle="$2" f src
    for f in BZLogger.txt dsound_proxy.log winmm_proxy.log multi.ini \
             openshim.log openshim_crash.log; do
        src="$(harvested_path "$game_dir" "$f" || true)"
        [[ -n "$src" ]] || continue
        if [[ "$f" != multi.ini ]] && ! session_fresh "$src"; then
            log "skipping stale $f (predates this session)"
            continue
        fi
        cp -f "$src" "$bundle/$f" || true
    done
}

harvest_session_files() {
    local game_dir="$1" bundle="$2" f src
    for f in "${SESSION_LOG_FILES[@]}"; do
        src="$(harvested_path "$game_dir" "$f" || true)"
        [[ -n "$src" ]] || continue
        if ! session_fresh "$src"; then
            log "skipping stale $f (predates this session)"
            continue
        fi
        cp -f "$src" "$bundle/$f"
    done
    src="$(harvested_path "$game_dir" "bzloader.log" || true)"
    if [[ -n "$src" ]]; then
        if session_fresh "$src"; then
            tail -n "$BZLOADER_TAIL_LINES" "$src" >"$bundle/bzloader.log" 2>/dev/null || true
        else
            log "skipping stale bzloader.log (predates this session)"
        fi
    fi
}

# ── Bundle ───────────────────────────────────────────────────────────────────

collect_and_upload() {
    local game_dir="$1" snapshot="$2" shim_snapshot="$3" start_utc="$4" exit_code="$5"

    load_conf
    local host player stamp bundle
    host="$(resolve_hostname)"
    # An explicit BZ_PLAYER still wins; otherwise the in-game name from this
    # session's own log, then the Steam persona, and the OS account name
    # only as a last resort. Sanitized the same way as the hostname because
    # it lands in the bundle filename.
    player="$OPENSHIM_PLAYER"
    [[ -z "$player" ]] && player="$(game_player_name "$game_dir" || true)"
    [[ -z "$player" ]] && player="$(steam_player_name "$game_dir" || true)"
    [[ -z "$player" ]] && player="$(id -un)"
    player="$(printf '%s' "$player" | tr -c 'A-Za-z0-9._-' '-')"
    stamp="$(date -u +%Y%m%dT%H%M%SZ)"
    bundle="$WORK/openshim_${player}_${stamp}"
    mkdir -p "$bundle"

    # Meta first, so even a bundle that collects nothing else is interpretable.
    {
        echo "player=$player"
        echo "hostname=$host"
        echo "start_utc=$start_utc"
        echo "overrides=${overrides# }"
        echo "crash_capture=$(crash_capture_status)"
        echo "end_utc=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
        echo "end_local=$(date +%Y-%m-%dT%H:%M:%S%z)"
        echo "utc_offset_seconds=$(date +%z | awk '{s=substr($0,1,1); h=substr($0,2,2); m=substr($0,4,2); v=(h*3600+m*60); print (s=="-"? -v : v)}')"
        echo "game_exit_code=$exit_code"
        echo "game_dir=$game_dir"
        echo "command=${GAME_CMDLINE:-}"
        echo "platform=linux-proton"
        echo "wrapper_version=$WRAPPER_VERSION"
    } >"$bundle/meta.txt"

    # The pre-launch snapshot is the whole point: this is game N-1's log,
    # which game N's launch has already overwritten. openshim.log is opened
    # with "w" each launch, so it needs the same treatment.
    if [[ -f "$snapshot" ]]; then
        cp -f "$snapshot" "$bundle/BZLogger.prelaunch.txt"
    fi
    if [[ -f "$shim_snapshot" ]]; then
        cp -f "$shim_snapshot" "$bundle/openshim.prelaunch.log"
    fi
    if [[ -n "$PRELAUNCH_DIR" && -d "$PRELAUNCH_DIR" ]]; then
        cp -f "$PRELAUNCH_DIR"/* "$bundle/" 2>/dev/null || true
    fi

    local f src
    harvest_current_logs "$game_dir" "$bundle"
    # Windows bundles already carry this. Keep Linux equivalent so a signal,
    # parking decision, or launch-chain failure can be distinguished from a
    # game exception without asking the tester for another file.
    if [[ -f "$LOG_FILE" ]]; then
        tail -n 200 "$LOG_FILE" >"$bundle/openshim_wrap.log.tail.txt" 2>/dev/null || true
    fi
    harvest_session_files "$game_dir" "$bundle"
    local fresh_dump_count=0
    if [[ -d "$game_dir/logs" ]]; then
        local dump
        for dump in "$game_dir/logs"/openshim_crash_*.dmp "$game_dir/logs"/openshim_crash_*.log; do
            [[ -f "$dump" ]] || continue
            if [[ -n "${start_epoch:-}" ]] && \
               (( $(stat -c %Y "$dump" 2>/dev/null || echo 0) < start_epoch )); then
                log "skipping stale $(basename "$dump") (predates this session)"
                continue
            fi
            cp -f "$dump" "$bundle/"
            fresh_dump_count=$((fresh_dump_count + 1))
        done
    fi

    if [[ "${OPENSHIM_INCLUDE_PROTON:-0}" == "1" ]]; then
        for f in "$HOME"/steam-*.log; do
            [[ -e "$f" ]] && cp -f "$f" "$bundle/" 2>/dev/null || true
        done
    fi

    # InstallCrashLogger creates/truncates openshim_crash.log on every launch.
    # Existence and a fresh mtime therefore prove only that OpenShim started;
    # require content (or a fresh dump) before calling it exception evidence.
    # Check the source because cp gives the bundled copy a current timestamp.
    local exception_evidence=0 crash_record=0 crash_log_source
    crash_log_source="$(harvested_path "$game_dir" "openshim_crash.log" || true)"
    if [[ -n "$crash_log_source" && -s "$crash_log_source" && -n "${start_epoch:-}" ]] && \
       (( $(stat -c %Y "$crash_log_source" 2>/dev/null || echo 0) >= start_epoch )); then
        exception_evidence=1
        grep -q '\[CRASH\]' "$crash_log_source" 2>/dev/null && crash_record=1
    fi
    (( fresh_dump_count > 0 )) && exception_evidence=1 && crash_record=1

    local termination_kind status_flag="" map duration
    termination_kind="$(classify_termination "$exit_code" "$bundle/BZLogger.txt" "$exception_evidence" "$crash_record")"
    echo "termination_kind=$termination_kind" >>"$bundle/meta.txt"
    echo "exception_evidence=$exception_evidence" >>"$bundle/meta.txt"
    collect_systemd_coredump "$bundle" "$bundle/meta.txt" "$game_dir" \
        "${start_epoch:-$(date +%s)}" "$(date +%s)" "$termination_kind"

    case "$termination_kind" in
        clean) ;;
        clean-with-exception)
            status_flag=" **EXCEPTION** (handled; game logged a clean exit)" ;;
        clean-with-handled-faults)
            status_flag=" **HANDLED FAULTS** (first-chance only; exit 0, no crash record or dump)" ;;
        interrupted-sigint)
            status_flag=" **INTERRUPTED** (SIGINT)" ;;
        terminated-sigterm)
            status_flag=" **TERMINATED** (SIGTERM)" ;;
        killed-sigkill)
            status_flag=" **KILLED** (SIGKILL; crash/OOM/manual kill undetermined)" ;;
        game-not-started)
            status_flag=" **GAME DID NOT START** (it wrote no log this session)" ;;
        crash-with-exception)
            status_flag=" **CRASH** (non-empty OpenShim crash evidence)" ;;
        *)
            status_flag=" **ABRUPT EXIT** (no clean-exit marker or crash evidence)" ;;
    esac
    map="$(session_summary "$bundle/BZLogger.txt")"
    write_workshop_inventory "$game_dir" "$bundle/workshop_inventory.txt"
    duration="$(( $(date -u +%s) - $(date -u -d "$start_utc" +%s 2>/dev/null || date -u +%s) ))"

    # Menu-only sessions (no network game launched, no crash) teach nothing
    # about the netcode, but they do prove the uploader works — so they are
    # sent unless the user opted out with OPENSHIM_UPLOAD_MENU=0. A crash without a
    # map line always goes: dying before the map loads is exactly what needs
    # evidence.
    if [[ "$map" == "unknown" && -z "$status_flag" && "${OPENSHIM_UPLOAD_MENU:-1}" == "0" ]]; then
        log "no network game this session and no crash; OPENSHIM_UPLOAD_MENU=0 is set, skipping upload"
        rm -rf "$bundle"
        return 0
    fi

    # Hints only after the menu-only gate, so they never turn a skipped session into an upload.
    status_flag+="$(diagnosis_hints "$bundle/openshim.log")"
    local message
    message="$(printf '%s' "\
**$player** on \`$host\` — map \`$map\`, $((duration / 60)) min, exit $exit_code$status_flag")"

    local tarball="$WORK/$(basename "$bundle").tar.xz"
    # xz because BZLogger runs to tens of megabytes and compresses far under
    # the webhook cap.
    if command -v xz >/dev/null 2>&1; then
        clean_env tar -cJf "$tarball" -C "$WORK" "$(basename "$bundle")"
    else
        tarball="${tarball%.xz}.gz"
        clean_env tar -czf "$tarball" -C "$WORK" "$(basename "$bundle")"
    fi
    rm -rf "$bundle"

    local size
    size="$(stat -c %s "$tarball" 2>/dev/null || echo 0)"
    log "bundle $(basename "$tarball") is $((size / 1024)) kB"

    if [[ "$size" -le "$MAX_PART_BYTES" ]]; then
        if post_file "$tarball" "$message"; then
            log "uploaded"
            rm -f "$tarball"
        else
            park "$tarball" "$message"
        fi
        return 0
    fi

    # Oversized: split. Each part uploads separately; the receiver reassembles
    # with `cat part* > bundle.tar.xz`.
    log "bundle exceeds the webhook cap; splitting"
    split -b "$MAX_PART_BYTES" -d -a 2 "$tarball" "$tarball.part"
    local part total
    total="$(find "$WORK" -maxdepth 1 -name "$(basename "$tarball").part*" | wc -l)"
    local i=0
    for part in "$tarball".part*; do
        i=$((i + 1))
        if post_file "$part" "$message — part $i of $total (\`cat *.part* > bundle.tar.xz\`)"; then
            rm -f "$part"
        else
            park "$part" "$message — part $i of $total"
        fi
    done
    rm -f "$tarball"
}

# ── Main ─────────────────────────────────────────────────────────────────────

# The Linux regression tests source the helpers and replace coredumpctl with a
# fixture. An executed/installed wrapper always follows the normal path below.
if [[ "${BASH_SOURCE[0]}" != "$0" ]]; then
    return 0
fi

case "${1:-}" in
    --setup)  do_setup; exit $? ;;
    --status) do_status; exit 0 ;;
    --retry)  flush_outbox; exit 0 ;;
    -h|--help|"") usage; exit 0 ;;
esac

mkdir -p "$WORK"

# Recorded into meta.txt so a wrong game_dir guess can be diagnosed from the
# bundle itself.
GAME_CMDLINE="$*"

game_dir="$(game_dir_from_command "$@" || true)"
if [[ -z "$game_dir" ]]; then
    log "could not work out the game directory from the command line"
    log "launching anyway; no bundle will be collected"
fi

# Pre-launch: snapshot BZLogger and openshim.log before the game truncates them.
snapshot=""
shim_snapshot=""
start_utc="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
start_epoch="$(date +%s)"

# Per-session OPENSHIM_* / BZ_* overrides, for switching A/B arms without editing the Steam
# launch line: one KEY=VALUE per line in $CONF_DIR/openshim.env (OPENSHIM_ or BZ_ keys only —
# this file is a tuning knob, not a general environment editor). The host
# switching BZ_GOV_START between 16000/40000/80000 is the use this exists for.
# Every override is logged and recorded in meta.txt so the bundle says which
# arm it was.
overrides=""
if [[ -f "$CONF_DIR/openshim.env" ]]; then
    while IFS= read -r _line; do
        case "$_line" in
            OPENSHIM_[A-Za-z0-9_]*=*|BZ_[A-Za-z0-9_]*=*)
                _k="${_line%%=*}"
                _v="${_line#*=}"
                _v="${_v%\'}"; _v="${_v#\'}"; _v="${_v%\"}"; _v="${_v#\"}"
                export "${_k}=${_v}"
                overrides="$overrides $_k=$_v"
                log "session override: $_k=$_v (from openshim.env)"
                ;;
        esac
    done <"$CONF_DIR/openshim.env"
fi
if [[ -n "$game_dir" ]]; then
    _bz_prev="$(harvested_path "$game_dir" "BZLogger.txt" || true)"
    if [[ -n "$_bz_prev" ]]; then
        snapshot="$WORK/BZLogger.prelaunch.$$"
        cp -f "$_bz_prev" "$snapshot" 2>/dev/null || snapshot=""
        [[ -n "$snapshot" ]] && log "snapshotted the previous session's BZLogger"
    fi
    _shim_prev="$(harvested_path "$game_dir" "openshim.log" || true)"
    if [[ -n "$_shim_prev" ]]; then
        shim_snapshot="$WORK/openshim.prelaunch.$$"
        cp -f "$_shim_prev" "$shim_snapshot" 2>/dev/null || shim_snapshot=""
        [[ -n "$shim_snapshot" ]] && log "snapshotted the previous session's openshim.log"
    fi
    # These are rewritten every launch too, and the session that went wrong
    # is usually the previous one (a red screen gets quit and relaunched).
    for _f in "${PRELAUNCH_LOG_FILES[@]}"; do
        _prev="$(harvested_path "$game_dir" "$_f" || true)"
        [[ -n "$_prev" ]] || continue
        PRELAUNCH_DIR="$WORK/prelaunch.$$"
        mkdir -p "$PRELAUNCH_DIR" || continue
        if cp -f "$_prev" "$PRELAUNCH_DIR/${_f%.*}.prelaunch.${_f##*.}" 2>/dev/null; then
            log "snapshotted the previous session's $_f (written $(date -r "$_prev" +%Y-%m-%dT%H:%M:%S 2>/dev/null))"
        fi
    done
    unset _bz_prev _shim_prev _f _prev
fi

# A newer wrapper left in the game folder by an earlier session (one that
# ended before the check after the game below could run).
refresh_self_from_game "$game_dir"

# Anything parked from a previous run goes now, while there is a network and
# before the game saturates it.
flush_outbox

# Tells OpenShim which wrapper launched the game, so a build that ships a
# newer one can leave it in the game folder for refresh_self_from_game.
# Wrappers older than 2026-12-20 set nothing and are never offered a copy.
export OPENSHIM_UPLOAD_WRAPPER_VERSION="$WRAPPER_VERSION"

# Run the game. Never let a wrapper failure stop someone playing.
"$@"
rc=$?
log "game exited with $rc"

if [[ -n "$game_dir" ]]; then
    collect_and_upload "$game_dir" "$snapshot" "$shim_snapshot" "$start_utc" "$rc" || \
        log "bundle collection failed; the game session itself was unaffected"
fi
# After the bundle, so this session is collected by the code that started it.
# An OpenShim update that ran just now has already written its wrapper.
refresh_self_from_game "$game_dir"
[[ -n "$snapshot" ]] && rm -f "$snapshot"
[[ -n "$shim_snapshot" ]] && rm -f "$shim_snapshot"
[[ -n "$PRELAUNCH_DIR" ]] && rm -rf "$PRELAUNCH_DIR"

exit "$rc"
