# BZR Open Shim

An open-source native patch and compatibility layer for **Battlezone 98 Redux 2.2.301**. OpenShim fixes engine and gameplay bugs, restores selected Battlezone 1.5 behavior, improves multiplayer, and exposes functionality that normal Lua/ODF/Workshop mods cannot reach.

<p align="center">
  <img src="Open_Community_Patch_rel.svg" alt="Open Community Patch" width="500">
</p>

**Get the current release:** [OpenShimSetup.exe](https://github.com/GrizzlyOne95/Battlezone98Redux_Shim/releases/latest/download/OpenShimSetup.exe) · [Releases and checksums](https://github.com/GrizzlyOne95/Battlezone98Redux_Shim/releases/latest)

> **Release vs. development:** `main` changes frequently and may contain features or defaults that have not been released. The files and `openshim.ini` bundled with a release are authoritative for that release. Other Redux versions are not assumed compatible.

## Install

### Windows (Steam or GOG)

1. Download and run [OpenShimSetup.exe](https://github.com/GrizzlyOne95/Battlezone98Redux_Shim/releases/latest/download/OpenShimSetup.exe).
2. Select an install folder (Steam, GOG, or a custom game path) and an action:
   - **Install:** deploy the version embedded in the setup executable.
   - **Repair:** restore missing/changed files at the *same* installed version, preserving existing `openshim.ini` and `net.ini`.
   - **Update:** retrieve the latest published release; refuses downgrades. Use Repair for damaged files already at the latest version.
   - **Uninstall:** restore the game files saved in `openshim\stock-backup\`, then remove OpenShim's DLLs and the `openshim\` folder; keep `openshim\openshim.ini`, player data and logs by default. By hand: delete `winmm.dll`, `bzloader.dll`, `plugins\openshim.dll`, `openshim\` and `logs\` (optionally copy `openshim\stock-backup\*` back to the game folder first). An unchecked cleanup option can also remove OpenShim settings, logs, dumps, and uploader data.
3. Close the game before any of these actions. Start Redux normally afterward; no Windows launch option is needed.

OpenShim 1.0.0.91 and newer need no Visual C++ redistributable. Version 1.0.0.90 and older, and Extra Utilities (EXU) 1.3.5 and older, still need the x86 [Visual C++ 2015-2022 Redistributable](https://aka.ms/vs/17/release/vc_redist.x86.exe).

**Note:** Normal Install/Update can replace `net.ini` after backing up the old file; Repair preserves an existing one. The full cleanup option removes current-user OpenShim data shared across installations, but retains shared `net.ini`, `BZLogger.txt`, and unrelated mods.

### Linux (Steam/Proton)

For native Steam or Flatpak Steam:

```bash
curl -fsSL https://raw.githubusercontent.com/GrizzlyOne95/Battlezone98Redux_Shim/main/scripts/install_linux.sh | bash -s -- --native
```

For Snap Steam:

```bash
curl -fsSL https://raw.githubusercontent.com/GrizzlyOne95/Battlezone98Redux_Shim/main/scripts/install_linux.sh | bash -s -- --snap
```

Set Steam's **Launch Options** to:

```text
WINEDLLOVERRIDES="winmm=n,b;dsound=n,b" %command%
```

Keep the quotes: the semicolon otherwise splits the shell command. Remove `;dsound=n,b` if you do not use the separate `dsound` netcode proxy. Linux/GOG under a compatible Wine/Proton prefix is also in the support matrix, but needs an explicit game path; see [Installation and troubleshooting](Docs/INSTALLATION.md).

The installer downloads and verifies a matched release suite. **The same Win32 binaries run through Proton/Wine; OpenShim does not have a native Linux `.so` build.**

For Windows PowerShell alternatives, uninstall commands, Linux cleanup, offline setup, security notes, and troubleshooting, see [Installation and troubleshooting](Docs/INSTALLATION.md).

## Compatibility and loading

| Host | Distribution | Executable / runtime |
| --- | --- | --- |
| Windows | Steam | `battlezone98redux.exe` (Win32) |
| Windows | GOG | `BZR.exe` (the installer also detects `battlezone98redux.exe`) |
| Linux | Steam | Windows game/DLLs through Proton (native, Flatpak, or Snap Steam) |
| Linux | GOG | Windows game/DLLs through a compatible Wine/Proton prefix |

See the [shared platform compatibility policy](Docs/BZR_PLATFORM_COMPATIBILITY.md). Support policy is not proof that every current development commit has passed every runtime smoke test.

OpenShim does **not** modify the game's executable on disk. Its load chain is:

```text
Redux executable
  -> winmm.dll                 (Windows multimedia forwarding / bootstrap)
  -> bzloader.dll              (plugin host)
  -> plugins/openshim.dll      (runtime patches and hooks)
       + openshim/patches.json (version-specific patch definitions)
```

These files form a matched set; a lone `winmm.dll` does not provide OpenShim's runtime. The project is independently developed and does not require any closed-source patch DLL.

## What it changes

The core patch layer and most player-facing features are implemented. Some are configurable, and some enabled fixes are restricted to single-player to avoid multiplayer simulation differences.

| Area | Examples |
| --- | --- |
| **Engine and gameplay** | AI/build-state fixes (APC, tug, constructor, howitzer, etc.); mission load/restart and briefing fixes; resource/material collision guards; DX11 device-loss recovery; sound-channel capacity; Battlezone 1.5 jump-sniping restoration |
| **Player options** | Native OpenShim Options/keybinding screens; raw mouse input; headlights; smart reticles and targeted/targetless weapon convergence; optional HUD, voice, turbo, and turret behavior |
| **Multiplayer** | Map-list preservation; host controls and persistent bans; vehicle flags (with optional high-res local art) and lobby selection; nickname/network preferences; socket/buffer tuning; guarded reliable-send backlog fix and route diagnostics |
| **Modding** | Lua/ExtraUtilities bridge; gameplay-state and music controls; mission briefing media overrides; Ogre integration; native death-chunk generation; experimental producer build-menu extensions |

An optional `ChunkMeshes` feature can generate destruction pieces directly from the source model and skeleton; **it does not require a separate chunk asset pack**. Existing authored assets remain fallback inputs for unsupported models. See [Native chunk meshes](Docs/NATIVE_CHUNK_MESHES.md).

OpenShim also supports installation without the Campaign Reimagined/Workshop asset pack. Native fixes and networking remain available; **Enhanced renderer resources and other asset-backed effects are enabled only when their required files are detected**. The settings UI reports missing or incompatible resources. Asset-pack installation is separate from the required DLL/patch load chain.

## Defaults, configuration, and current limitations

Open **Options → OpenShim Options** in game, or edit the installed `openshim\openshim.ini` and restart where a setting requires it. `openshim.ini.example` is the detailed reference for allowed values, compatibility variables, and live/restart behavior. `net.ini` holds lower-level network values.

- Confirmed and qualified fixes may default **on**; optional and experimental features are not universally off. **Check the exact preset shipped with your release.** Current `main` selects DX11 Enhanced, enables terrain micro-relief, and enables HD-terrain manifest auto-discovery; missing HD assets degrade to stock behavior. A released build can have different defaults.
- `RawMouseInput = 1` bypasses the legacy mouse-message smoothing/acceleration path; restart required.
- `[Network] GovernorTuning = OpenShim` retains measured governor/host auto-kick tuning. Use `Stock` for strict stock-policy parity; `net.ini` remains the granular source for low-level values.
- **World Builder source-folder saves are on by default** (`EditorSaveToSourceFolder = 1`) and show a destination/overwrite confirmation with Cancel as the default. Set `0` for stock root-addon saves. Full editor round-trip/platform qualification is still pending; see [feature status](Docs/BZN_SAVE_SOURCE.md).

Larger active development areas include whole-map HD terrain replacement, production-menu extensions, remaining Battlezone 1.5 multiplayer UI, shutdown/lifetime testing, and opt-in UDP packet-reordering experiments. Their presence in the source tree is **not** a promise that they are completed or enabled in a published release.

Native patch sites validate supported executable identity and expected bytes and are designed to skip a mismatched site rather than patch blindly. That safeguard is not a guarantee of universal crash-free behavior. Refer to [release qualification](Docs/RELEASE_QUALIFICATION.md) for the required Steam/GOG, multiplayer, and lifecycle smoke tests.

## Opt-in test-crew logging

Ordinary installs do **not** automatically upload session logs. Testers can explicitly install the private-channel logging configuration and launch through a separate wrapper. Multiplayer peers' public IP addresses can appear in those bundles because Redux uses peer-to-peer networking; share bundles only through a trusted private channel.

On Windows, configuring the uploader may also cause its installer to **attempt a Microsoft Defender exclusion for the current user's dedicated OpenShim uploader folder**. Review that behavior before opting in. The wrapper launch option is the upload opt-in, and any leftover Steam launch option must be removed manually after uninstalling.

Full setup, privacy, and platform-specific wrapper instructions: [Automatic session upload](upload/README.md).

## Build and contribute

- **Windows:** Visual Studio 2022+ with C++ tools. Run `./setup-dev.ps1` to fetch pinned Ogre 1.10 reference headers, open `BZROpenShim.sln`, and build **Release | Win32**. Deploy all three DLLs with matching `scripts/patches.json`; Redux remains a 32-bit executable.
- **Linux host tests:** run `./setup-dev.sh`, then `cmake -S tests -B tests/build`, `cmake --build tests/build -j`, and `ctest --test-dir tests/build --output-on-failure`. Linux does not build the full Windows proxy/runtime.
- The runtime integrates with the game's loaded Ogre module; it does not ship a replacement `OgreMain.dll`. The game's Ogre ABI differs in places from stock Ogre 1.10, so runtime hooks require actual Redux validation.

CI exercises the engine-independent suite, INI/config and network safety checks, shader compilation, and Win32 build/package checks. These automated gates complement, rather than replace, real-game release qualification. Detailed reverse-engineering research, diagnostic scripts, and ABI probes live in `Docs/` and `reverse_engineering/`.

## Security, scope, and license

- OpenShim is an unofficial community extension, not a replacement game engine. It requires a legitimate Battlezone 98 Redux installation and is not affiliated with the game's publisher or original developers.
- The release binaries are currently unsigned. SmartScreen or antivirus may warn about native proxy/hooking DLLs; **verify the release and SHA-256 hashes before deciding whether to allow a flagged file**. Do not disable antivirus globally.
- Project-owned code is licensed under **MIT**; see [LICENSE](LICENSE). This does not grant rights to the proprietary game or third-party assets.

## Credits

These cover OpenShim, Extra Utilities, and Campaign Reimagined.

- **UltraKen:** Provided some initial insight into stock bugs. How much work he has put into the game over the years as an official developer cannot be overstated; we would not have modernized BZ without Ken.
- **Piercing:** Network patch research and initial implementation, and lots of testing. Mutual collaboration, help with Linux compatibility, and help resolving conflicts with the popular BZP mod.
- **Kingfurykiller:** Technical troubleshooting, feedback, ideas, testing, bug squashing and reporting.
- **VTrider:** Initial creation of the Extra Utilities scripting runtime, and the initial subtitle and bzfile DLLs. Reverse engineering of some key patch sites. Technical ideas and help with writing C++ and DLLs, matching Ogre headers, and dumpbin.
- **Business Lawyer:** As always, the initial modder who inspired me to work on the game again. Many BZP scripting ideas were used as inspiration for native fixes. Stock bug identification.
- **GoombaBZ:** Stock bug identification, technical feedback and assistance. English transcriptions of all stock WAV audio files. Help with the splinter and sniper credit bugs. Some great script extender ideas.
- **Janne / mario:** Pioneer of DLL hooking in BZ. Provided early implementation templates.
- **DivisionByZero:** Helped figure out RequireFix and package loading, EXU loading, reverse engineering, and stock bug finding.
- **Kindrad:** Provided the first demo of a modded shader, a clear starting point for rewriting all the core shaders.
- **GroovySphinx / BzoneLord:** Extensive artistic feedback on lighting and textures, feature ideas and implementation, and technical consulting for features such as windshields, tessellation, ambient occlusion, and more.
- **JJ173:** Inspiration for campaign co-op, and help with Lua.
- **Bisonkuts, Swedish killer, karlopitek, Wolf Vantage:** Bug squashing and reporting, feedback.
- **Maverick Zero:** Fixed the German localization ([German translation fix](https://steamcommunity.com/sharedfiles/filedetails/?id=3081850199)).
- **Psycho37089:** OpenShim Extended features and fixes.
- **GrizzlyOne95 (myself):** OpenShim DLL and related binaries. Large overhauls of VTrider's EXU and BZFile projects. Campaign Reimagined (single-player and co-op) scripts, assets, design, ideas, implementation, troubleshooting, ongoing maintenance and bug fixes. Decompilation of various game executables with Ghidra. New feature implementation and testing.
- **Clankers:** Claude, Codex, and Gemini at different development stages, for reverse engineering, documentation, C++ implementation, automated testing, adversarial code review, bug fixes, and long tedious tasks. Some textures and modeling were done with Python-based AI tools, as conservatively as possible. A few small textures and sprites were made with generative AI and will be replaced if I find better sources.

### AI-assisted development

AI tools, including Claude Fable / Opus 5.5 and Codex, assist with code, analysis, documentation, and tests; Claude Fable notably helped resolve native destruction-chunk blockers. Maintainers review and integrate the work. Native addresses, patch sites, ABI claims, and gameplay behavior require evidence from binaries, tests, traces, or real-client testing rather than acceptance of AI output alone.
