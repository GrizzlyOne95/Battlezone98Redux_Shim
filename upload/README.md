# Automatic session upload

Opt-in tooling for the test crew. It is not part of the player install.
Adding the wrapper to Steam launch options is the consent step: **no wrapper
in the launch options, nothing ever uploads.**

The wrapper runs outside the game process, so it still fires after a crash.
It snapshots `BZLogger.txt` and `openshim.log` *before* launch because both
are overwritten on the next start.

## Setup

The webhook URL is pinned in the private Discord channel the bundles land in.
It is never written to this repo. Discord auto-revokes webhook URLs that
appear on GitHub.

Test-crew job:

1. Paste the pinned install command from the private channel (the normal
   `GrizzlyOne95/Battlezone98Redux_Shim` install plus `OPENSHIM_WEBHOOK`).
2. Copy the **one** launch-option line the installer prints. Don't guess.

Or configure by hand after copying the wrapper:

```bash
# Linux
mkdir -p ~/.local/share/openshim
cp upload/openshim_wrap.sh ~/.local/share/openshim/
~/.local/share/openshim/openshim_wrap.sh --setup
```

```powershell
# Windows
mkdir "$env:LOCALAPPDATA\openshim"
copy upload\openshim_wrap.ps1,upload\openshim_wrap.bat "$env:LOCALAPPDATA\openshim\"
powershell -ExecutionPolicy Bypass -File "$env:LOCALAPPDATA\openshim\openshim_wrap.ps1" -Setup
```

Then set Steam launch options (Steam → Battlezone 98 Redux → Properties →
Launch Options).

```text
Windows:
  cmd /c ""%LOCALAPPDATA%\openshim\openshim_wrap.bat" %command%"

Linux native / Flatpak:
  WINEDLLOVERRIDES="winmm=n,b;dsound=n,b" "${XDG_DATA_HOME:-$HOME/.local/share}/openshim/openshim_wrap.sh" %command%

Linux Snap:
  WINEDLLOVERRIDES="winmm=n,b;dsound=n,b" "$SNAP_USER_COMMON/.local/share/openshim/openshim_wrap.sh" %command%
```

The doubled quotes on the Windows line are load-bearing. A console window
stays open while the game runs — that is the wrapper waiting to bundle on
exit. Closing it kills the upload, not the game.

The Linux native line also covers Flatpak: Steam evaluates launch options
through a shell, and Flatpak remaps `XDG_DATA_HOME` into its sandbox.

Snap needs its own line. Snap remaps `HOME` and cannot read the host's
dot-dirs. `$SNAP_USER_COMMON` is set by snapd inside the sandbox. The Steam
snap runtime has neither curl nor python3, so bundles park in the outbox
and a host-side systemd user path/timer (`openshim-retry`) drains them.

`install_linux.sh` mirrors the wrapper and `upload.conf` into the Snap
(`~/snap/steam/common/.local/share/openshim/`) and Flatpak
(`~/.var/app/com.valvesoftware.Steam/data/openshim/`) dirs whenever those
Steams exist.

## Staying current

The Linux wrapper updates itself. It starts the game with
`OPENSHIM_UPLOAD_WRAPPER_VERSION` set to its own version. An OpenShim build
that carries a newer wrapper writes it to `openshim/tools/upload/` in the game
folder, and the wrapper replaces itself with that copy when the game exits
(or before the next launch). It logs `wrapper updated A -> B` to
`openshim_wrap.log`, and OpenShim logs a `[WRAP]` line to `openshim.log`.

- Only a newer copy is taken: a later date in its version, or the same date
  under another name. A wrapper installed by hand from `main` is never
  replaced by an older build's copy.
- A copy that is not a whole bash script (wrong first line, a CR line ending,
  or a parse error) is refused and logged.
- The copy is deleted from the game folder once taken. Going back to an older
  wrapper does not stick: a build carrying a newer one writes it again on the
  next launch.
- Nothing is written for a game that was not launched through the wrapper.

Any change to `openshim_wrap.sh` needs a new `WRAPPER_VERSION` (a new date or
tag), or testers never receive it. `tests/openshim_wrap_outbox_tests.sh` fails
until `tests/fixtures/openshim_wrap.pin` holds the new version and hash.

Wrappers older than `OpenShim-upload-20261220` cannot do this. They are
replaced once by re-running the install command; `meta.txt` in each bundle
shows the `wrapper_version` a tester is on. The Windows wrapper is still
replaced only by `install_windows.ps1`.

## What it sends

On every wrapped exit it zips (Windows) or xz-compresses (Linux) and POSTs:

- `openshim.log` and `openshim_crash.log` (from `logs\`, with a game-root fallback)
- a pre-launch snapshot of `openshim.log` (the previous session)
- `BZLogger.txt` plus its pre-launch snapshot
- `winmm_proxy.log` / `dsound_proxy.log` when present
- `multi.ini`
- session-fresh buffer-capture files, `openshim_crash_*.dmp` minidumps and the `openshim_crash_*.log` report saved beside each
- session-fresh `BZOgreLogfile.log` (renderer), `crc32host.log` / `crc32mission.log`
  (the game's file-check logs), and the opt-in netcode traces `bzrnet_trace.jsonl`,
  `bzrnet_session.json` and `bz_relay_control.jsonl` when they were turned on
- pre-launch snapshots of `BZOgreLogfile.log`, `openshim_crash.log`, `crc32host.log`
  and `crc32mission.log` (the previous session's copies, as `<name>.prelaunch.<ext>`),
  since a broken session is often quit and relaunched before anyone reports it
- the last 2,000 lines of `bzloader.log` (the plugin host's append-only log; the
  only record when `plugins\openshim.dll` fails to load), when this session wrote to it
- `openshim_wrap.log.tail.txt` (the last 200 wrapper diagnostics)
- on abnormal Linux exits, the best matching `systemd-coredump` metadata and
  a bounded `coredumpctl` backtrace when accessible (never the raw core)
- `meta.txt` (UTC time, hostname, player name, exit code, termination kind,
  exception-evidence flag, wrapper version, and explicit coredump availability,
  match, metadata, and backtrace states)

The upload headline distinguishes a clean exit, a handled exception, a
signal/console interruption or termination, an unexplained abrupt exit, and a
crash with non-empty OpenShim exception evidence. `openshim_crash.log` is
created empty at every OpenShim startup; an empty file is therefore not treated
as a crash.

Linux coredump lookup is restricted to the wrapped session's time window and
requires Battlezone executable/process evidence; an unrelated Wine or system
crash is not attached merely because it is recent. Missing `coredumpctl`, a
non-systemd core handler, journal permission errors, no matching dump, and an
unavailable debugger/core are recorded in `meta.txt` and
`systemd-coredump.query.txt` rather than silently omitted. This is unprivileged
best-effort collection and does not require `sudo`.

A bundle over the ~10 MB webhook cap is split; reassemble with
`cat *.part* > bundle.tar.xz` or `copy /b` on Windows.

**Menu-only sessions are sent too** so a silent skip cannot be mistaken for
a broken uploader. Set `OPENSHIM_UPLOAD_MENU=0` in `upload.conf` to skip them.

**Upload failed or offline** → the bundle is parked in an outbox and retried
on the next wrapped launch.

## The webhook URL is never committed

`--setup` and the installer write it to `~/.config/openshim/upload.conf`
(mode 600) or `%APPDATA%\openshim\upload.conf`. `OPENSHIM_UPLOAD_WEBHOOK`
overrides it for unattended runs. `OPENSHIM_REPO` / `OPENSHIM_REF` override
where a piped install fetches the wrapper; the default is
`GrizzlyOne95/Battlezone98Redux_Shim` on `main`.

## Privacy

Bundles can contain every peer's public IP. The destination is a private
channel only. Remove the launch-option wrapper and nothing is ever sent again.

## Other commands

```bash
openshim_wrap.sh --status    # configuration and how many bundles are waiting
openshim_wrap.sh --retry     # send the outbox now and exit
```
