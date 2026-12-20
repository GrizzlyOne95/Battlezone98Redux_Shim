#!/usr/bin/env bash
# Parked-bundle queue in upload/openshim_wrap.sh: a bundle the server refuses
# (HTTP 4xx) is counted and deleted after OUTBOX_MAX_REJECTIONS launches, the
# bundles behind it still go out, and a network failure (no HTTP answer)
# stops the flush without counting.
#
# Also the wrapper's self-refresh (#1647): an installed wrapper replaces
# itself with a newer copy OpenShim left in the game folder, and with nothing
# older or damaged.
set -euo pipefail

repo_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
test_root="$(mktemp -d)"
trap 'rm -rf "$test_root"' EXIT

export HOME="$test_root/home"
export XDG_CONFIG_HOME="$test_root/config"
export XDG_DATA_HOME="$test_root/data"
mkdir -p "$HOME" "$test_root/bin"

# Fake curl: the file name decides the answer (bad = 400, net = no answer,
# once = 429 the first time, limited = always 429).
cat >"$test_root/bin/curl" <<'SH'
#!/usr/bin/env bash
for a in "$@"; do
    case "$a" in
        file1=@*bad*) printf '{"message":"made-up reason"}\n400'; exit 0 ;;
        file1=@*net*) printf '\n000'; exit 7 ;;
        file1=@*once*)
            if [[ -e "$HOME/limited_once" ]]; then printf '\n200'; exit 0; fi
            : >"$HOME/limited_once"
            printf '{"retry_after": 0.5}\n429'; exit 0 ;;
        file1=@*limited*) printf '{"retry_after": 0.5}\n429'; exit 0 ;;
        file1=@*) printf '\n200'; exit 0 ;;
    esac
done
exit 2
SH
chmod +x "$test_root/bin/curl"
export PATH="$test_root/bin:$PATH"

# shellcheck source=../upload/openshim_wrap.sh
source "$repo_root/upload/openshim_wrap.sh"
set +e  # the wrapper runs without -e; its functions expect that
mkdir -p "$CONF_DIR"
printf 'OPENSHIM_WEBHOOK="https://example.invalid/hook"\n' >"$CONF_FILE"

failures=0
fail() { echo "FAIL: $*" >&2; failures=$((failures + 1)); }

mkdir -p "$OUTBOX"
: >"$OUTBOX/a_bad.tar.xz"
: >"$OUTBOX/b_good.tar.xz"
: >"$OUTBOX/e_bad.tar.xz.part00"

first_log="$(flush_outbox 2>&1)"
[[ "$first_log" == *"HTTP 400"*"made-up reason"* ]] || fail "HTTP status and answer not logged"
[[ -f "$OUTBOX/a_bad.tar.xz" ]] || fail "refused bundle deleted after one refusal"
[[ "$(cat "$OUTBOX/a_bad.tar.xz.tries" 2>/dev/null)" == 1 ]] || fail "refusal not counted"
[[ ! -e "$OUTBOX/b_good.tar.xz" ]] || fail "bundle behind a refused one was not sent"

for _ in $(seq 2 "$OUTBOX_MAX_REJECTIONS"); do flush_outbox 2>/dev/null; done
[[ ! -e "$OUTBOX/a_bad.tar.xz" && ! -e "$OUTBOX/a_bad.tar.xz.tries" ]] ||
    fail "refused bundle kept after $OUTBOX_MAX_REJECTIONS refusals"
[[ ! -e "$OUTBOX/e_bad.tar.xz.part00" && ! -e "$OUTBOX/e_bad.tar.xz.part00.tries" ]] ||
    fail "refused split part (or its .tries counter) kept"

: >"$OUTBOX/c_net.tar.xz"
: >"$OUTBOX/d_good.tar.xz"
flush_outbox 2>/dev/null
[[ -f "$OUTBOX/c_net.tar.xz" && ! -e "$OUTBOX/c_net.tar.xz.tries" ]] ||
    fail "network failure was counted as a refusal"
[[ -f "$OUTBOX/d_good.tar.xz" ]] || fail "flush did not stop on a network failure"

rm -f "$OUTBOX"/*
: >"$OUTBOX/f_once.tar.xz"
: >"$OUTBOX/g_limited.tar.xz"
flush_outbox 2>/dev/null
[[ ! -e "$OUTBOX/f_once.tar.xz" ]] || fail "bundle not retried after a 429"
[[ -f "$OUTBOX/g_limited.tar.xz" && ! -e "$OUTBOX/g_limited.tar.xz.tries" ]] ||
    fail "rate limit was counted as a refusal"
[[ "$(retry_after_seconds '{"retry_after": 900}')" == 60 ]] || fail "retry_after not capped"
[[ "$(retry_after_seconds '')" == 5 ]] || fail "retry_after default wrong"

mkdir -p "$test_root/game"
printf '%s\n' 'x Authenticated to BZRNet As S1:Some Player' \
    'x Authenticated to BZRNet As S1:Some Player x1 in the last 6s (OpenShim rate-limits repeats)' \
    >"$test_root/game/BZLogger.txt"
[[ "$(game_player_name "$test_root/game")" == "Some Player" ]] || fail "repeat-limiter suffix kept in the player name"

# ── Self-refresh ─────────────────────────────────────────────────────────────
# Everything here runs the installed copy as its own process. Calling
# refresh_self_from_game from this shell would replace the sourced file, which
# is the repository's own wrapper.
[[ "$(wrapper_version_date "$WRAPPER_VERSION")" =~ ^[0-9]{8}$ ]] ||
    fail "WRAPPER_VERSION ($WRAPPER_VERSION) is not OpenShim-upload-YYYYMMDD-tag; self-refresh cannot order it"
[[ -z "$(wrapper_version_date 'OpenShim-upload-2026122-x')" && -z "$(wrapper_version_date 'V4.92-arms')" ]] ||
    fail "a version without an 8-digit date was given one"

installed_dir="$XDG_DATA_HOME/openshim"
installed="$installed_dir/openshim_wrap.sh"
game="$test_root/steamapps/common/Battlezone 98 Redux"
shipped="$game/openshim/tools/upload/openshim_wrap.sh"
old_version="OpenShim-upload-20260101-old"
mkdir -p "$installed_dir" "$game/openshim/tools/upload"
: >"$game/battlezone98redux.exe"
printf 'OPENSHIM_WEBHOOK="https://example.invalid/hook"\nOPENSHIM_PLAYER="tester"\n' >"$CONF_FILE"

# with_version <version> <dest>: the repository wrapper under another version.
with_version() {
    sed "s/^WRAPPER_VERSION=\".*\"\$/WRAPPER_VERSION=\"$1\"/" "$repo_root/upload/openshim_wrap.sh" >"$2"
    chmod +x "$2"
}

# Stands in for the game. It records what the wrapper handed it and, like an
# OpenShim build that carries a newer wrapper, can leave one in the game folder.
cat >"$test_root/bin/fakegame" <<'SH'
#!/usr/bin/env bash
game_dir="$(dirname "$1")"
printf '%s' "${OPENSHIM_UPLOAD_WRAPPER_VERSION-unset}" >"$HOME/seen_version"
if cmp -s "$FAKE_INSTALLED" "$FAKE_CURRENT"; then echo current; else echo stale; fi >"$HOME/installed_at_launch"
if [[ -n "${FAKE_SHIP:-}" ]]; then
    cp -f "$FAKE_SHIP" "$game_dir/openshim/tools/upload/openshim_wrap.sh"
fi
echo 'Exiting Game With Return Code 0' >"$game_dir/BZLogger.txt"
exit 0
SH
chmod +x "$test_root/bin/fakegame"
export FAKE_INSTALLED="$installed" FAKE_CURRENT="$repo_root/upload/openshim_wrap.sh"
launch() { "$installed" "$test_root/bin/fakegame" "$game/battlezone98redux.exe" >/dev/null 2>&1; }

# An old wrapper, a newer copy that appears while the game runs (the session
# an OpenShim update first runs in), and a bundle parked behind it.
with_version "$old_version" "$installed"
rm -f "$shipped" "$OUTBOX"/*
: >"$OUTBOX/h_good.tar.xz"
FAKE_SHIP="$repo_root/upload/openshim_wrap.sh" launch || fail "wrapped launch failed"
[[ "$(cat "$HOME/seen_version")" == "$old_version" ]] ||
    fail "the game was not told which wrapper launched it (got $(cat "$HOME/seen_version"))"
cmp -s "$installed" "$repo_root/upload/openshim_wrap.sh" ||
    fail "installed wrapper does not match the shipped copy after one wrapped launch"
[[ -x "$installed" ]] || fail "refreshed wrapper is not executable"
[[ -z "$(find "$OUTBOX" -type f 2>/dev/null)" ]] || fail "outbox did not drain: $(ls "$OUTBOX")"
grep -q "wrapper updated $old_version -> $WRAPPER_VERSION" "$CONF_DIR/openshim_wrap.log" ||
    fail "the update was not logged"
[[ -z "$(find "$installed_dir" -maxdepth 1 -name 'openshim_wrap.sh.new.*')" ]] || fail "temporary copy left behind"
[[ ! -e "$shipped" ]] || fail "the shipped copy was left in the game folder after it was taken"

# A copy left by a session that never reached the check after the game is
# picked up before the next launch.
with_version "$old_version" "$installed"
cp -f "$repo_root/upload/openshim_wrap.sh" "$shipped"
launch || fail "wrapped launch failed"
[[ "$(cat "$HOME/installed_at_launch")" == current ]] || fail "newer shipped copy was not taken before launch"

# Two versions cut on one day: the copy OpenShim carries replaces the other.
same_day="${WRAPPER_VERSION%-*}-sameday"
[[ "$same_day" != "$WRAPPER_VERSION" ]] || same_day="${WRAPPER_VERSION}-sameday"
with_version "$same_day" "$installed"
cp -f "$repo_root/upload/openshim_wrap.sh" "$shipped"
launch || fail "wrapped launch failed"
cmp -s "$installed" "$repo_root/upload/openshim_wrap.sh" || fail "same-day copy under another name was not taken"

# Not newer: an older copy never replaces a newer installed wrapper, and the
# same version is not copied again.
with_version "$old_version" "$shipped"
launch || fail "wrapped launch failed"
cmp -s "$installed" "$repo_root/upload/openshim_wrap.sh" || fail "installed wrapper was downgraded"
updates_before="$(grep -c 'wrapper updated' "$CONF_DIR/openshim_wrap.log")"
cp -f "$repo_root/upload/openshim_wrap.sh" "$shipped"
launch || fail "wrapped launch failed"
[[ "$(grep -c 'wrapper updated' "$CONF_DIR/openshim_wrap.log")" == "$updates_before" ]] ||
    fail "the same version was copied again"

# Newer but damaged. Each is refused by its own check and logged; the launch
# and the installed wrapper are unaffected.
refused() {  # refused <what>: the copy now at $shipped is turned away
    local before
    before="$(grep -c 'failed its checks' "$CONF_DIR/openshim_wrap.log")"
    launch || fail "wrapped launch failed with $1"
    cmp -s "$installed" "$repo_root/upload/openshim_wrap.sh" || fail "$1 replaced the installed wrapper"
    [[ "$(grep -c 'failed its checks' "$CONF_DIR/openshim_wrap.log")" -gt "$before" ]] || fail "$1 was not logged as refused"
}
with_version "OpenShim-upload-20991231-crlf" "$shipped"
sed -i '/^set -uo pipefail$/s/$/\r/' "$shipped"
grep -q $'\r' "$shipped" || fail "test setup: no CR was added"
refused "a copy with a CR line ending"
with_version "OpenShim-upload-20991231-shebang" "$shipped"
sed -i '1s|.*|#!/bin/sh|' "$shipped"
refused "a copy with another first line"
with_version "OpenShim-upload-20991231-broken" "$shipped"
printf 'if [[ unterminated\n' >>"$shipped"
refused "an unparsable copy"

# The version is what decides whether a tester's wrapper gets replaced, so a
# change to the wrapper has to change it. 98e5f5c changed the wrapper 84
# minutes after ea4a20d set its version and kept the version; with
# self-refresh that change would have reached nobody.
pin_file="$repo_root/tests/fixtures/openshim_wrap.pin"
read -r pin_version pin_sha <"$pin_file" || true
now_sha="$(sha256sum "$repo_root/upload/openshim_wrap.sh" | cut -d' ' -f1)"
if [[ "$pin_sha" != "$now_sha" || "$pin_version" != "$WRAPPER_VERSION" ]]; then
    fail "upload/openshim_wrap.sh changed. Give WRAPPER_VERSION a new date or tag (was $pin_version at the last pin), then write '$WRAPPER_VERSION $now_sha' to tests/fixtures/openshim_wrap.pin"
fi

if (( failures )); then
    echo "$failures failure(s)" >&2
    exit 1
fi
echo "openshim_wrap outbox tests passed"
