# BZR-OpenShim

Native `winmm.dll` shim for Battlezone 98 Redux. This repository owns low-level engine hooks, patch policy, SDK/native integration, trampolines, and reverse engineering. Keep this root file short; read task-specific references only when their trigger applies.

## Repository boundaries

- Sibling BZR repositories normally live under `%USERPROFILE%\Documents\GIT`; verify `origin` and branch before relying on them. Campaign Reimagined's canonical checkout is `%USERPROFILE%\Documents\GIT\Campaign-Reimagined` (stays on `main`); per-workstream `Campaign-Reimagined-<topic>` worktrees follow the cleanup rule in CR's `AGENTS.md`.
- Route reusable Lua/native runtime APIs to **EXU**, campaign content and packaging to **CR**, and Lua file/update primitives to **bzfile**. Read a sibling's `AGENTS.md` before editing it.
- The GOG install at `C:\Program Files (x86)\GOG Galaxy\Games\Battlezone 98 Redux` is the normal test copy. Never use Steam's Workshop cache as a development target.
- Some co-op test instances under `C:\BZRCoop\instances\` junction `plugins\` to that GOG install (Instance2 and Instance3 when this was written) and so load the same `plugins\openshim.dll` as GOG; `openshim\patches.json` and `openshim\openshim.ini` are per-instance (older installs keep them at `scripts\patches.json` and `openshim.ini`). Before running tests with different DLLs in parallel, check `(Get-Item '<instance>\Battlezone 98 Redux\plugins').LinkType`: a junction means one at a time, an own folder can run alongside.

## Load only when relevant

- CodebaseAudit continuation or session recovery: read `Docs/AUDIT_BACKLOG_STATUS.md`.
- Lua behavior or Lua-facing APIs: read `Docs/BZR_LUA_AGENT_REFERENCE.md`.
- Native loading, paths, filesystem/process behavior, discovery, installers, deployment, packaging, or updates: read `Docs/BZR_PLATFORM_COMPATIBILITY.md` and account for the full Windows/GOG, Windows/Steam, Proton, and Wine matrix.
- Patch entries, named resolves, signatures, registration, test deployment, or patch-related CI: read `Docs/AGENT_PATCH_WORKFLOW.md`.
- Binary analysis, Ghidra, debugger, PDB, signature investigation, or native-hook research: read `AGENT_TOOLING.md`. Read `Docs/AGENT_TOOLING_SETUP.md` only when installing or repairing that toolchain.
- Private leaked-PDB hints: read `reverse_engineering/notes/private_pdb_semantic_ranking.md`. The PDB itself is not in this repository: it lives in the private `Battlezone_Source` repository as `BZ1/Redux/bzrpdb.zip`; extract `battlezone98redux.pdb` locally (the root copy is git-ignored). The decompile corpus is likewise private and git-ignored here; `reverse_engineering/Restore-ReCorpus.ps1` copies it from `Battlezone_Source`. Never commit decompiler output, PDB-derived data or game binaries to this public repository; never treat matching RVAs or leaked-build register/stack locations as released-build proof.
- Any game launch or harness work: dot-source `reverse_engineering/BZRHarness.ps1`, which serializes launches machine-wide, and stop via `Stop-BZRGame` (prefer `-Id`). Force-kill only your own windowed, harness-launched test game, by PID (`Stop-BZRGame -Id <pid> -Force`), after a plain `Stop-BZRGame` fails; never force-kill a fullscreen game or one you did not launch, since killing the exclusive-fullscreen D3D device can hard-lock the workstation. Use `BZR_FORCE_WINDOWED=1` except for timing comparisons; it only takes effect when `$GameRoot` is set before dot-sourcing the harness, otherwise the game opens exclusive fullscreen. A background launch keeps the sim advancing through RunInBackground: `OPENSHIM_NEVER_ACTIVATE=1` (the harness default) turns it on by itself, even over `[Testing] RunInBackground = 0`; without NEVER_ACTIVATE, set `OPENSHIM_RUN_IN_BACKGROUND=1` and make sure that copy's `openshim.ini` does not set `RunInBackground = 0`, which overrides the env var. Before each launch, hash `plugins\openshim.dll`: CR's bundled `mods\3686673790\openshim.dll` can replace it between launches. For screenshots or visual checks, use `OPENSHIM_FRAME_CAPTURE` (`AGENT_TOOLING.md`, "For a screenshot of a live run"); PrintWindow/CopyFromScreen return black frames while the user's session is disconnected or the window is in the background. If another session holds `bzr_livetest.lock`, run `reverse_engineering/Wait-BZRLiveTestLock.ps1` instead of reporting "blocked"; wait and take the lock before dot-sourcing the harness, which touches the shared `ogre.cfg`.
- The shared Lua and platform documents must remain byte-identical across OpenShim, EXU, CR, and bzfile; update all four in one workstream if either changes.
  CTest `shared_bzr_docs_check` (`tests/shared_bzr_docs_check.cmake`) pins their hashes; update the pins in all four repositories with the change.
- Terrain format questions (`.trn`/`.hg2`/`.mat`/`.lgt`): consult `Battlezone98Redux_WorldBuilder`, especially `docs/MAT_FORMAT_VALIDATION.md` and `mat_codec.py`/`hg2_codec.py`, before inferring byte layout from hex dumps.

## Architecture guardrails

- Put build-specific sites and addresses in `scripts/patches.json`; do not scatter raw addresses through feature code. Native hooks must fail closed when identity or build assumptions are not satisfied.
- Before writing a naked `__asm` hook or thunk at a game address, grep the sibling ExtraUtilities repo (`%USERPROFILE%\Documents\GIT\ExtraUtilities`) for the same address; it may already have a verified contract (example: EXU `TurboGateThunk.h` for 0x00601C92).
- Write the entry contract in a comment, verified against the bytes before the site: which registers and stack slots hold what. Never assume eax/ecx hold the object; a preceding call leaves them as garbage.
- Run the stolen instructions first, and check that nothing branches into the overwritten range.
- Shipped native binaries link the VC++ runtime statically (`/MT`, Debug `/MTd`), so players never need a redistributable. `scripts/Test-PackageShape.ps1` checks the projects and the built DLLs; add each new shipped binary to it. Never pass CRT objects (`FILE*`, `std::` types, memory one side frees) between our DLLs.
- System DLLs such as `ws2_32.dll` and `gdiplus.dll` remain delay-loaded.
- Preserve ownership and lifetime boundaries. Consult the relevant architecture document for the subsystem rather than loading unrelated historical research.
- For Steam/GOG executable comparisons, allow SteamStub/runtime bytes to settle before declaring a mismatch. GOG remains valid for static reverse engineering unless concrete divergence is found.

## Working and validation style

- Inspect `git status -sb` and the relevant diff before editing. Preserve unrelated work.
- Use one `agent/<short-description>` branch per workstream. Do not reuse finished branches or mix unrelated follow-ups.
- The canonical checkout (`%USERPROFILE%\Documents\GIT\BZR-OpenShim`) is often on another agent's branch. Check `git status -sb` before building it. For a build of `main` (for example, CR's native pin), use a detached worktree at `origin/main` instead of switching or pulling it.
- A new worktree has no Ogre headers until you link them: `New-Item -ItemType Junction <worktree>\third_party\ogre-1.10.0-bzr\_work -Target <canonical>\third_party\ogre-1.10.0-bzr\_work`. Without it the build fails with C1083. Before `git worktree remove`, unlink the junction with `[IO.Directory]::Delete(<path>)` so the canonical `_work` survives, and run the removal from outside the worktree.
- Two DLLs: `BZROpenShim.vcxproj` builds the game-root `winmm.dll` (bootstrap and DllMain-time code, e.g. `bootstrap_file_io`, `startup_backend_seam`, `early_addresses`, `cli_multiparam_parser`, `editor_view_order`); `Plugin_OpenShim.vcxproj` builds `plugins\openshim.dll`. Grep the `.vcxproj` files for a changed source to know which project to build and which DLL to deploy for a live test. Find MSBuild with `vswhere -latest -products * -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe'` (without `-products *` it misses the BuildTools install), then build `/p:Configuration=Release /p:Platform=Win32`.
- `origin/main` is not always the newest code: open integration PRs and other agents' branches can hold days of work it lacks. Before cutting a branch, run `gh pr list --state open` and `git log --all --since="3 weeks ago" --oneline -- <files you will touch>`. If an open PR or recent branch changes those files, base on it as a stacked PR or ask the user; otherwise branch from `origin/main`. Tell the user which base you chose and why.
- Never leave pushed work invisible. A workstream ends with a PR (draft is fine), or a line in the handoff or final report naming the branch and why it has no PR. Abandoned experiments are deleted or labelled as such, not left looking like pending work.
- Start with the smallest implementation and targeted checks. Expand validation only when the change, a failure, or a release gate requires it. A green build does not replace the task-specific pre-build checks listed in `Docs/AGENT_PATCH_WORKFLOW.md`.
- Before asking to merge a risky native change (hooks, D3D state, memory, threads, shutdown, multiplayer), get an independent review from an agent that sees only the diff and the touched files.
- Stage only task-owned files. Never blanket-stage, clean, restore, or overwrite unrelated changes. Do not rewrite shared history or force-push unless explicitly requested.
- Agents may commit and push coherent task-owned checkpoints. PR merges, releases/tags, Workshop publication, and public deployment require explicit user instruction.
- Do not commit secrets, credentials, transient build/runtime output, crash dumps, or scratch reverse-engineering artifacts.

## Policy decisions

- New gameplay options ship off by default; the player opts in.
- Never overwrite a player's existing config values in an update, installer or migration; only the defaults of absent keys may change.
- Balance-changing features run in a network game only when the mission script opts in (an SDK/EXU call), or when the host sets `[Multiplayer] LiftGatesWhenAllOpenShim = 1` and the version handshake reports every peer on the same OpenShim build (`MpGateLiftActive()`, host-authoritative so all peers agree). No other ini setting enables them there. Without either, they stay gated to single player via `IsSinglePlayerSession()`.
  Exception: the MP match modifiers (scrap/damage, `Docs/MP_MATCH_MODIFIERS.md`) are multiplayer-only by design; the host's explicit pick (lobby button or `[Network]` ini) is their opt-in, applied only when every peer confirms the same active values through the handshake, never via `MpGateLiftActive()`.
- Campaign Reimagined does not force OpenShim options from Lua; the ini owns them. Exception: gameplay fixes that are gated in multiplayer expose a mission opt-in (e.g. `exu.AllowAiStrandedCredit`), and CR's shared co-op code turns them on globally, because CR always ships OpenShim. Once a mission opts in, the network game ignores the per-player ini value so peers stay in step.

## Publication routing

- `Docs/STEAM_ROADMAP_PLAYER_BBCODE.txt` is the canonical source for the Steam Roadmap discussion (player-facing; replace the whole post body). `Docs/STEAM_ROADMAP_BBCODE.txt` is the technical progress reference it links to; it is posted nowhere. Update both when roadmap-relevant OpenShim/EXU/runtime status changes.
- `Docs/STEAM_STOCK_FIXES_BBCODE.txt` is the canonical source for the Steam stock-bug-fixes discussion. Add an entry when a fix for a confirmed stock defect merges.
- CR owns the complete Workshop publication checklist. A real CR Workshop upload is incomplete until the Roadmap and stock-fixes discussions are synchronized; dry runs are exempt.
- Keep the validated multiplayer map hop/refresh behavior intact. Map list filtering is the stock-filter extension in `src/patches/mp_map_filter_extras.cpp`; the old clean-room filter/sort port was deleted and should not be revived.
