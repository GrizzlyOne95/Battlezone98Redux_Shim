# Agent patch workflow

Read this document for work that changes OpenShim patch sites, named address resolution, signatures, patch registration, test deployment, or their validation. It is intentionally separate from the always-loaded root instructions.

## Address configuration

`scripts/patches.json` is the source for build-specific patterns and offsets:

- `patches` and `globals` describe sites the shim overwrites.
- `resolves` describes addresses the shim only calls or reads. Resolve these with `HookEngine::ResolveNamedAddress("Name")` instead of adding feature-local pattern/mask arrays.
- A resolve supports `pattern` (IDA syntax with `??` wildcards), signed `offset`, `mode` (`address`, `rel32_target`, or `abs32_operand` for a data global read out of a code site that uses it; `include/engine_globals.h` is where feature code gets those), `fallback`, `prefer` (`scan` by default or `fallback`), `require_unique`, and a mandatory `identity` note.
- A `patches` entry without `require_unique` takes its `fallback` after a signature miss only when its own pattern is present at `fallback - offset`; the byte guard is then the `expected_size` bytes observed there, so the window may sit on wildcards such as a rel32 operand. The `[FALLBACK]` line reports the verdict. `require_unique` entries never fall back.

A unique byte sequence is not identity proof. Record independent evidence such as a call site, xref, or decompile in `identity`, then inspect the emitted `[RESOLVE]` line for match count, scanned address, fallback, selected source, and agreement. A sigmaker can produce a robust signature for the wrong function.

### Literal addresses and build overlays

A new exe build is supported by adding a `build_overlays` block (from `reverse_engineering/build_port/port_patches.py`); only `patches.json` addresses follow it. Code that still writes an engine address as a literal, or identifies the exe by SHA-256, must ask `ReferenceBuild::LiteralAddressesApply("Subsystem")` (`include/reference_build.h`) before it installs: true on the base build only, and on any other build it logs one `[BUILD] <Subsystem> stands down` line. Do not add timestamp or hash checks elsewhere.

Do not add new literals. CTest `engine_literal_ratchet` (`scripts/check_engine_literals.py`) scans `src/` and `include/` code (not comments or strings) for hex values inside the exe image and fails on any `file:literal` missing from `scripts/engine_literal_allowlist.txt`; add a `patches.json` `engine_addresses`/`resolves` row and use `BindEngineRows` instead. When you remove literals, rerun the script with `--write` (stale entries also fail). In-range values that are not addresses (masks, colours, hashes) go in its reviewed `NON_ADDRESS_VALUES` list with a reason. Byte-literal initializers are scanned too: any 4 consecutive bytes that decode (little-endian) to an in-image value are keyed `file:bytes:0xVALUE`, so a guard or signature that spells an address as bytes (`0x68, 0x18, 0x3C, 0x87, 0x00`) fails unless allowlisted; build such bytes from a bound address at runtime instead.

## Patch registration checklist

Adding a patch normally requires both:

1. A `scripts/patches.json` entry: `patches` for a scanned site or `globals` for a direct address.
2. An entry in the patch list in `include/patches.h`.

Also add the patch's row to `Docs/STRESS_COVERAGE.md` in the same PR; CTest `stress_coverage_manifest_check` fails without it.

If the patch needs a hook target, add its `p.name == "..."` branch in `src/engine/patcher.cpp`. Every `HookEngine::ResolveNamedAddress("Name")` call also needs a matching `resolves` entry.

An entry present only in `patches.json` is never walked and produces no runtime diagnostic. An entry present only in `patches.h` resolves to zero and logs `[STALE-CONFIG]`. `tests/patch_registration_tests.cpp` checks both directions for `patches` and `globals` entries, and every `ResolveNamedAddress` literal anywhere under `src/`; run the test suite after changing either file. A `globals` entry kept deliberately unwalked carries a `"parked"` key giving the reason; the test fails if a parked entry is also listed.

A vtable-slot hook only runs for objects whose class uses that vtable, and subclasses (for example the AI `*Friend`/`*Enemy` processes) carry their own copies. After adding or changing one, add it to `HOOKS` in `scripts/audit_vtable_hooks.py` and run `python -I scripts/audit_vtable_hooks.py`: it lists every vtable in the GOG exe that holds the same function in the same slot and exits 1 while any copy is unhooked without a stated reason. CTest runs it as `vtable_hook_audit`; without the GOG exe (CI) it only checks that every `HOOKS` row is in `patches.json` and reports skipped, so run ctest locally after changing a vtable hook.

## Deploying a test build

Deploy the complete current load chain and configuration with `scripts/Deploy-OpenShim.ps1`; do not hand-copy only `winmm.dll`. At minimum, the deployed `openshim\patches.json` (older installs: `scripts\patches.json`) must match the DLL because the binary does not embed patch addresses.

Build `BZROpenShim.sln` (Release | Win32) before deploying. Patch code lives in `Plugin_OpenShim.vcxproj` (`bin\Release\plugins\openshim.dll`); building `BZROpenShim.vcxproj` alone produces only `winmm.dll` (not the plugin or `bzloader.dll`). The deploy script refuses a DLL older than any file its project compiles, but it does not check headers, so after a header-only edit confirm that the run's `openshim.log` contains a log line your change adds.

The CR suite updater can replace a development build with its bundled files. A development DLL often has the same `version.rc` version as the release, so the downgrade guard cannot distinguish it. After the game exits, redeploy and confirm the deployed artifacts before trusting another run. `verify_windows.ps1 -GamePath <install>` verifies the source `patches.json` and checks the last session for `[STALE-CONFIG]`.

## Targeted validation

Run the lanes touched by the change during iteration; run the complete applicable set before pushing a stable patch milestone.

| Change | Required check |
|---|---|
| New or edited `openshim.ini` key | `./scripts/run_ini_tests.ps1` |
| `src/patches/net_*`, `bzrnet_*`, or `netcode_*` | `./tools/validate-network-baseline.ps1` |
| New/edited test or covered behavior | `cmake -S tests -B build/tests -A Win32`; build Release; `ctest --test-dir build/tests -C Release --output-on-failure` |
| `shaders/dx11_enhanced_fxaa.hlsl` | Compile `VSMain` and `PSMain` with `fxc` as shown in `.github/actions/build-win32/action.yml` (shared by `build-win32.yml` and `release.yml`) |
| `shaders/dx11_enhanced_refraction.hlsl` | Compile `VSMain` (`vs_5_0`) and `PSMain` (`ps_5_0`) with `fxc` as in the same action's special refraction step |

`openshim.ini` ships conservatively. Values that read as enabled fail validation unless their `Section/Key` is in the documented allowlist in `scripts/run_ini_tests.ps1`; default new settings to disabled, or add an explained allowlist entry. Keep `openshim.ini` and `openshim.ini.example` synchronized.

Tests that compare real paths must canonicalize them. CI can expose `TEMP` through an 8.3 path, making `GetTempPathW` and `GetFinalPathNameByHandleW` disagree even when local long paths appear equal.
