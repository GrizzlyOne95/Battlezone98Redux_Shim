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

# Fake curl: the file name decides the answer (bad = 400, net = no answer).
cat >"$test_root/bin/curl" <<'SH'
#!/usr/bin/env bash
for a in "$@"; do
    case "$a" in
        file1=@*bad*) printf '400'; exit 22 ;;
        file1=@*net*) printf '000'; exit 7 ;;
        file1=@*) printf '200'; exit 0 ;;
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

flush_outbox 2>/dev/null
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

if (( failures )); then
    echo "$failures failure(s)" >&2
    exit 1
fi
echo "openshim_wrap outbox tests passed"
