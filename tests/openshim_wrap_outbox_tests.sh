#!/usr/bin/env bash
# Parked-bundle queue in upload/openshim_wrap.sh: a bundle the server refuses
# (HTTP 4xx) is counted and deleted after OUTBOX_MAX_REJECTIONS launches, the
# bundles behind it still go out, and a network failure (no HTTP answer)
# stops the flush without counting.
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

if (( failures )); then
    echo "$failures failure(s)" >&2
    exit 1
fi
echo "openshim_wrap outbox tests passed"
