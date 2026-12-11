#!/usr/bin/env bash
# Fixture test for scripts/install_linux.sh on a Steam Deck style layout.
# Builds a fake $HOME with a Steam root under ~/.local/share/Steam, the
# ~/.steam/steam link SteamOS keeps beside it, and a libraryfolders.vdf that
# lists an SD-card library (/run/media/... on a Deck; here under the test
# folder). Runs the installer with --dll against a matched fixture artifact
# set, so nothing is downloaded, and checks where the files went and that the
# closing note prints the Proton launch option. No game install or network
# access required: the checkout's own steam_game_paths.sh is used.
set -euo pipefail

repo_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
installer="$repo_root/scripts/install_linux.sh"
test_root="$(mktemp -d)"
trap 'rm -rf "$test_root"' EXIT

failures=0
check() {
    local ok="$1" message="$2"
    if [[ "$ok" == "0" ]]; then
        echo "FAIL: $message" >&2
        failures=$((failures + 1))
    fi
}
present() { [[ -e "$1" ]] && echo 1 || echo 0; }
absent() { [[ -e "$1" ]] && echo 0 || echo 1; }
contains() { [[ "$1" == *"$2"* ]] && echo 1 || echo 0; }

write_fixture() {
    local path="$1" content="${2:-fixture}"
    mkdir -p "$(dirname "$path")"
    printf '%s' "$content" > "$path"
}

# A post-split bootstrap names bzloader.dll inside its image, so the installer
# demands the loader and the plugin beside it.
artifacts="$test_root/artifacts"
write_fixture "$artifacts/winmm.dll" 'MZ....OpenShimGetVersion....bzloader.dll....'
write_fixture "$artifacts/bzloader.dll" 'MZ....OpenShim loader....'
write_fixture "$artifacts/plugins/openshim.dll" 'MZ....OpenShim plugin....'
write_fixture "$artifacts/patches.json" '{"patches":[{"name":"fixture_patch"}]}'
write_fixture "$artifacts/openshim.ini" '[Shipped]'
write_fixture "$artifacts/net.ini" '[OpenShimNetwork]'

game_name="Battlezone 98 Redux"
home="$test_root/home"
steam_root="$home/.local/share/Steam"
sd_library="$test_root/run/media/mmcblk0p1"

new_deck_home() {
    rm -rf "$home" "$test_root/run"
    mkdir -p "$steam_root/steamapps" "$home/.steam" "$sd_library/steamapps/common"
    # SteamOS keeps ~/.steam/steam and ~/.steam/root as links to the real root.
    ln -s "$steam_root" "$home/.steam/steam"
    ln -s "$steam_root" "$home/.steam/root"
    cat > "$steam_root/steamapps/libraryfolders.vdf" <<EOF
"libraryfolders"
{
	"0"
	{
		"path"		"$steam_root"
		"label"		""
		"apps"
		{
		}
	}
	"1"
	{
		"path"		"$sd_library"
		"label"		""
		"apps"
		{
			"301650"		"1234567890"
		}
	}
}
EOF
}

run_installer() {
    # Every path the installer may write outside the game folder is pinned
    # under the fixture home, and no webhook means no uploader set-up.
    env -u OPENSHIM_WEBHOOK -u OPENSHIM_PLAYER -u BZR_GAME_PATH -u STEAM_ROOT \
        -u OPENSHIM_DLL -u OPENSHIM_RESET_INI \
        HOME="$home" XDG_DATA_HOME="$home/.local/share" XDG_CONFIG_HOME="$home/.config" \
        bash "$installer" "$@" 2>&1
}

launch_line='WINEDLLOVERRIDES="winmm=n,b;dsound=n,b" %command%'

# --- game on the SD card only --------------------------------------------------
new_deck_home
sd_game="$sd_library/steamapps/common/$game_name"
write_fixture "$sd_game/battlezone98redux.exe" "MZ game"
write_fixture "$sd_game/net.ini" "[Stock]"
output="$(run_installer --native --dll "$artifacts/winmm.dll")" && ok=1 || ok=0
check "$ok" "SD-card install exits cleanly: $output"
check "$(contains "$output" "Installing OpenShim to: $sd_game")" "the SD-card library from libraryfolders.vdf is found"
installs="$(grep -c '^Installing OpenShim to: ' <<<"$output" || true)"
check "$([[ "$installs" == "1" ]] && echo 1 || echo 0)" "the SD-card game is installed once although two Steam links reach the vdf (got $installs)"
for relative in winmm.dll bzloader.dll plugins/openshim.dll openshim/patches.json \
        openshim/openshim.ini openshim/openshim.ini.canonical openshim/stock-backup/net.ini; do
    check "$(present "$sd_game/$relative")" "deployed on the SD card: $relative"
done
check "$([[ "$(cat "$sd_game/net.ini")" == "[OpenShimNetwork]" ]] && echo 1 || echo 0)" "net.ini is the shipped one"
check "$([[ "$(cat "$sd_game/openshim/stock-backup/net.ini")" == "[Stock]" ]] && echo 1 || echo 0)" "the stock net.ini is kept in openshim/stock-backup"
check "$(absent "$steam_root/steamapps/common/$game_name")" "nothing is written into the internal library"
check "$(contains "$output" "  $launch_line")" "the closing note prints the Proton launch option"
check "$(contains "$output" "Log uploader: not requested")" "no webhook means no uploader"
check "$(absent "$home/.local/share/openshim")" "no uploader wrapper is installed without a webhook"

# --- a second run keeps the player's ini ----------------------------------------
write_fixture "$sd_game/openshim/openshim.ini" "[Player] edited"
output="$(run_installer --native --dll "$artifacts/winmm.dll")" && ok=1 || ok=0
check "$ok" "SD-card reinstall exits cleanly: $output"
check "$([[ "$(cat "$sd_game/openshim/openshim.ini")" == "[Player] edited" ]] && echo 1 || echo 0)" "the player's openshim.ini survives a reinstall"
check "$(contains "$output" "preserved existing openshim.ini")" "the reinstall says it kept the ini"

# --- --game-path points at the SD card directly --------------------------------
output="$(run_installer --game-path "$sd_game" --dll "$artifacts/winmm.dll")" && ok=1 || ok=0
check "$ok" "--game-path on the SD card exits cleanly: $output"
check "$(contains "$output" "Installing OpenShim to: $sd_game")" "--game-path installs to the given folder"

# --- --snap finds nothing on a Deck ---------------------------------------------
output="$(run_installer --snap --dll "$artifacts/winmm.dll")" && ok=1 || ok=0
check "$([[ "$ok" == "0" ]] && echo 1 || echo 0)" "--snap on a Deck layout is refused"
check "$(contains "$output" "Use the Native/Flatpak paste command")" "the --snap refusal points to the native command"

# --- game in the internal library, reachable through the ~/.steam links --------
new_deck_home
internal_game="$steam_root/steamapps/common/$game_name"
write_fixture "$internal_game/battlezone98redux.exe" "MZ game"
write_fixture "$internal_game/winmm.dll" 'MZ....OpenShimGetVersion....previous release....'
detected="$(HOME="$home" bash -c 'source "$1"; detect_bzr_game_paths; printf "%s\n" "${BZR_GAME_PATHS[@]}"' _ "$repo_root/scripts/steam_game_paths.sh")"
check "$([[ "$detected" == "$internal_game" ]] && echo 1 || echo 0)" "one internal install is detected once, by its first spelling (got: $detected)"
output="$(run_installer --native --dll "$artifacts/winmm.dll")" && ok=1 || ok=0
check "$ok" "internal install exits cleanly: $output"
installs="$(grep -c '^Installing OpenShim to: ' <<<"$output" || true)"
check "$([[ "$installs" == "1" ]] && echo 1 || echo 0)" "the internal game is installed once (got $installs)"
backups=("$internal_game"/winmm.dll.bak-*)
check "$([[ ${#backups[@]} == 1 && -f "${backups[0]}" ]] && echo 1 || echo 0)" "one winmm.dll backup is made"
check "$([[ -f "${backups[0]}" && "$(cat "${backups[0]}")" == *"previous release"* ]] && echo 1 || echo 0)" "the backup holds the previous release, not the one just deployed"

# --- a foreign winmm.dll stops the whole run before anything is written ------------
new_deck_home
write_fixture "$sd_game/battlezone98redux.exe" "MZ game"
write_fixture "$sd_game/winmm.dll" "MZ....SomeOtherProxy...."
output="$(run_installer --native --dll "$artifacts/winmm.dll")" && ok=1 || ok=0
check "$([[ "$ok" == "0" ]] && echo 1 || echo 0)" "a foreign winmm.dll is refused"
check "$(contains "$output" "Nothing was installed.")" "the refusal says nothing was installed"
check "$([[ "$(cat "$sd_game/winmm.dll")" == "MZ....SomeOtherProxy...." ]] && echo 1 || echo 0)" "the foreign winmm.dll is untouched"
check "$(absent "$sd_game/openshim")" "no openshim folder is created after a refusal"

# --- a bootstrap without its loader and plugin is refused ---------------------------
new_deck_home
write_fixture "$sd_game/battlezone98redux.exe" "MZ game"
partial="$test_root/partial"
rm -rf "$partial"
cp -R "$artifacts" "$partial"
rm -rf "$partial/bzloader.dll" "$partial/plugins"
output="$(run_installer --native --dll "$partial/winmm.dll")" && ok=1 || ok=0
check "$([[ "$ok" == "0" ]] && echo 1 || echo 0)" "a split bootstrap without bzloader.dll is refused"
check "$(contains "$output" "Refusing to mix versions.")" "the refusal names the reason"
check "$(absent "$sd_game/winmm.dll")" "nothing is deployed from a partial set"

if [[ "$failures" -ne 0 ]]; then
    echo "install_linux_tests: $failures check(s) failed" >&2
    exit 1
fi
echo "install_linux_tests: PASS"
