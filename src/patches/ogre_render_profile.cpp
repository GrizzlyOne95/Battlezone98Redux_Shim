// OpenShim-owned renderer-profile runtime.
//
// Ownership model (see Docs/OPENSHIM_RENDER_PROFILE_ARCHITECTURE.md):
//   OpenShim  - renderer capability/policy state, scheme policy application,
//               user settings persistence, capability reporting.
//   EXU       - content intent; forwards requests over the optional winmm
//               bridge and mirrors the ABI in its own OpenShimBridge.h.
//   CR        - art direction; requests profiles where its content wants them.
//
// The viewport-scheme takeover intentionally replicates the mechanism proven
// by ExtraUtilities' Environment module (IAT slot 0x00869810 =
// Ogre::Viewport::setMaterialScheme; call sites 0x00681585 = the exe's ~1 Hz
// graphics-settings reassert loop, 0x00682AA0/0x00682EA7 = secondary/tertiary
// viewport creation with the literal "low-noshadow" scheme). Identity evidence
// for every address is verified at install time: each site must begin with
// FF 15 <exactly the IAT displacement> or the takeover is skipped whole and
// Enhanced/Retro report themselves unavailable rather than half-working.

#include "render_profile_runtime.h"
#include "legacy_terrain_wave_mask.h"
#include "hook_engine.h"
#include "iat_patch.h"
#include "backend_selection.h"
#include "startup_backend_seam.h"
#include "dx11_draw_guard_policy.h"
#include "soak_telemetry.h"
#include "dx11_legacy_material_compat.h"
#include "dx11_hdr_pipeline.h"
#include "enhanced_resource_bootstrap.h"
#include "openshim_assets.h"
#include "patches.h"
#include "render_profile_resources.h"
#include "render_profile_request_tracker.h"
#include "BZROpenShim.h"
#include "bzr_options_ui.h"
#include "render_profile.h"
#include "script_scheme_prune.h"
#include "shim_log.h"
#include "startup_preflight.h"
#include "vtable_owner.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <intrin.h>
#include <process.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace BZROpenShim::Hooks
{
    uintptr_t FindMainImageImportSlot(const char* dllName, const char* importName);
}

namespace BZROpenShim::RenderProfiles
{




    namespace
    {
        constexpr const char* kLogTag = "RENDER";

        void __fastcall ViewportSetMaterialSchemeHookForward(void* viewport,
                                                             void* edx,
                                                             const std::string* scheme);

        void ReplayMissedViewportSchemes();

        // ---- process state (guarded by s_stateLock) -----------------------
        SRWLOCK s_stateLock = SRWLOCK_INIT;

        RendererBackend s_requestedBackend = RendererBackend::Auto;
        ActiveBackend s_detectedBackend = ActiveBackend::DX9;
        bool s_backendDetected = false;

        // ---- backend-selection boot state (Seam A) --------------------------
        //
        // Persistent requested renderer lives in openshim.ini ([Graphics]
        // Renderer) and is NEVER derived from Ogre.cfg: stock saveConfig()
        // rewrites that file on clean exit, after in-game renderer changes,
        // and even on failed boots, so it is effective-transport only. See
        // reverse_engineering/notes/renderer_startup_backend_selection_20260825.md.
        BackendSelection::BootRequest s_bootRequest {};
        bool s_backendTransportEnabled = true;
        // Read on the render thread by the scheme hook, written under
        // s_stateLock by LoadConfigLocked; atomic so the two never tear.
        std::atomic<bool> s_enhancedSchemeFallbackEnabled { true };
        // DX11 legacy material compatibility ladder (Docs/
        // DX11_LEGACY_MATERIAL_COMPATIBILITY.md). Compat defaults ON once
        // qualified (no mod-side setting can fix abandoned content); the
        // shaderless guard defaults ON (bounded diagnostics instead of
        // exception floods); aggressive generic fallback defaults OFF (it
        // intentionally flattens unknown custom semantics).
        std::atomic<bool> s_dx11CompatEnabled { true };
        std::atomic<bool> s_dx11GuardEnabled { true };
        std::atomic<bool> s_dx11AggressiveEnabled { false };
        // Lock-free DX11 read for the render-thread compat probe. Mirrors
        // s_detectedBackend (written under s_stateLock by the observation
        // worker); DX9 sessions must never enter the compat ladder.
        std::atomic<bool> s_detectedDx11Atomic { false };
        // Lock-free mirror of s_resourcesValid for the render-thread probe.
        // Compat techniques fail closed when the deployed set is broken.
        std::atomic<bool> s_resourcesValidAtomic { false };
        bool s_transportWrittenThisBoot = false;
        // Set once the seam's record has been copied with selectionRan set;
        // until then s_bootRequest holds only what this module read itself.
        bool s_seededFromSeam = false;
        Profile s_userProfile = Profile::Enhanced;
        ContentRequest s_contentRequest = ContentRequest::Inherit;
        bool s_contentOverridePresent = false;
        ResolverResult s_effective {};
        uint32_t s_capabilityMask = 0;
        bool s_resourcesValid = false;

        // Lock-free read path for the render-thread scheme hook.
        std::atomic<uint8_t> s_effectiveProfileAtomic {
            static_cast<uint8_t>(Profile::Redux) };
        std::atomic<bool> s_schemeTakeoverInstalled { false };

        // Set by non-game-thread requesters that need viewport state applied;
        // drained ONLY by the scheme hook running on the game/render thread
        // (Ogre state mutation must stay on the engine's thread). The epoch
        // tracker is what makes OpenShimRequestRenderProfile's result
        // truthful: a request reports AppliedLive only after a drain whose
        // snapshot covered that publish actually reached viewports.
        std::atomic<bool> s_reapplyPending { false };
        RequestApplyTracker s_applyTracker;
        // The thread the engine calls setMaterialScheme on. EXU's Lua runs on
        // it too, so a mission request can be applied immediately instead of
        // waiting for the engine's next scheme call, which only viewport
        // creation and the settings-apply paths make (mid-mission it may
        // never come).
        std::atomic<DWORD> s_engineThreadId { 0 };

        const char* BackendName(ActiveBackend backend)
        {
            return backend == ActiveBackend::DX11 ? "DX11" : "DX9";
        }

        // Every deferred-apply publisher goes through here so each request
        // gets a distinct epoch (see RequestApplyTracker for the contract).
        void PublishReapplyPending()
        {
            s_applyTracker.Publish();
            s_reapplyPending.store(true, std::memory_order_release);
        }

        const char* ProfileName(Profile profile)
        {
            switch (profile)
            {
            case Profile::Enhanced: return "Enhanced";
            case Profile::Retro: return "Retro";
            default: return "Redux";
            }
        }

        // ---- openshim.ini persistence --------------------------------------

        bool EqualsNoCase(const char* a, const char* b)
        {
            return _stricmp(a, b) == 0;
        }

        bool ParseBackendText(const char* text, RendererBackend& out)
        {
            if (EqualsNoCase(text, "auto") || EqualsNoCase(text, "default"))
            {
                out = RendererBackend::Auto;
                return true;
            }
            if (EqualsNoCase(text, "dx9") || EqualsNoCase(text, "d3d9") ||
                EqualsNoCase(text, "directx9"))
            {
                out = RendererBackend::DX9;
                return true;
            }
            if (EqualsNoCase(text, "dx11") || EqualsNoCase(text, "d3d11") ||
                EqualsNoCase(text, "directx11"))
            {
                out = RendererBackend::DX11;
                return true;
            }
            return false;
        }

        bool ParseProfileText(const char* text, Profile& out)
        {
            if (EqualsNoCase(text, "redux") || EqualsNoCase(text, "default") ||
                EqualsNoCase(text, "modern"))
            {
                out = Profile::Redux;
                return true;
            }
            if (EqualsNoCase(text, "enhanced") || EqualsNoCase(text, "en"))
            {
                out = Profile::Enhanced;
                return true;
            }
            if (EqualsNoCase(text, "retro") || EqualsNoCase(text, "og") ||
                EqualsNoCase(text, "classic"))
            {
                out = Profile::Retro;
                return true;
            }
            return false;
        }

        // Inverse of the seam's wire mapping. Kept explicit rather than
        // casting: the numeric space is the contract, and a cast would
        // silently follow an enum whose values drifted.
        RendererBackend BackendFromWire(uint32_t wire)
        {
            switch (wire)
            {
            case StartupSeam::kBackendDx9:  return RendererBackend::DX9;
            case StartupSeam::kBackendDx11: return RendererBackend::DX11;
            default:                        return RendererBackend::Auto;
            }
        }

        BackendSelection::RequestSource SourceFromWire(uint32_t wire)
        {
            switch (wire)
            {
            case StartupSeam::kSourcePersistent:
                return BackendSelection::RequestSource::Persistent;
            case StartupSeam::kSourceCliOverride:
                return BackendSelection::RequestSource::CliOverride;
            default:
                return BackendSelection::RequestSource::None;
            }
        }

        void LoadConfigLocked()
        {
            std::string value;
            if (TryGetUserConfigString("Graphics", "Renderer", value))
            {
                RendererBackend parsed;
                if (ParseBackendText(TrimAsciiCopy(value).c_str(), parsed))
                {
                    s_requestedBackend = parsed;
                }
            }
            if (TryGetUserConfigString("Graphics", "RenderProfile", value))
            {
                Profile parsed;
                if (ParseProfileText(TrimAsciiCopy(value).c_str(), parsed))
                {
                    s_userProfile = parsed;
                }
            }
            // Hard kill-switch for the startup transport seam. Default is ON:
            // the seam only acts when [Graphics] Renderer is explicitly not
            // Auto, so Auto users see byte-identical stock behavior either way.
            s_backendTransportEnabled = true;
            if (TryGetUserConfigString("Startup", "BackendTransport", value))
            {
                s_backendTransportEnabled =
                    BackendSelection::ParseTransportEnabled(
                        TrimAsciiCopy(value));
            }
            // Defaults ON: without it, content that lacks enhanced
            // techniques renders black under Enhanced on DX11.
            if (TryGetUserConfigString("Fixes", "EnhancedSchemeFallback",
                                       value))
            {
                s_enhancedSchemeFallbackEnabled.store(
                    BackendSelection::ParseTransportEnabled(
                        TrimAsciiCopy(value)),
                    std::memory_order_release);
            }
            // DX11 legacy material compatibility ladder. Compat + guard
            // default ON (abandoned mods have no mod-side fix; the guard
            // only bounds diagnostics), aggressive defaults OFF (it
            // intentionally approximates unknown custom semantics).
            if (TryGetUserConfigString("Fixes", "DX11LegacyMaterialCompat",
                                       value))
            {
                s_dx11CompatEnabled.store(
                    Dx11Compat::ParseCompatFlag(TrimAsciiCopy(value), true),
                    std::memory_order_release);
            }
            if (TryGetUserConfigString("Fixes", "DX11ShaderlessDrawGuard",
                                       value))
            {
                s_dx11GuardEnabled.store(
                    Dx11Compat::ParseCompatFlag(TrimAsciiCopy(value), true),
                    std::memory_order_release);
            }
            if (TryGetUserConfigString("Fixes", "DX11LegacyMaterialAggressive",
                                       value))
            {
                s_dx11AggressiveEnabled.store(
                    Dx11Compat::ParseCompatFlag(TrimAsciiCopy(value), false),
                    std::memory_order_release);
            }
        }

        // ---- backend-selection startup seam ---------------------------------
        //
        // Evidence base: reverse_engineering/
        // renderer_startup_backend_selection_20260825.md (hardening addendum).
        // Redux resolves its backend from a global desired-name string seeded
        // from /renderer:... or Ogre.cfg's "Render System=" line; OpenShim
        // never intercepts anything downstream of that ladder.
        //
        // Execution model: the heavy transport does NOT run from DllMain
        // (loader lock) and does NOT run from a racing patch thread either.
        // DllMain only installs a narrow IAT interception of the exact Ogre
        // import through which the game's graphics bootstrap reads Ogre.cfg;
        // the transport then executes synchronously on the game thread inside
        // that load call, strictly before stock parses "Render System=", and
        // exactly once per process. Steam's ~1 s startup cannot outrun this:
        // the trigger IS the game's own configuration read.


        // Marker recording this boot's transport request. Its presence at the
        // NEXT launch proves the previous boot ended without an identified
        // renderer - the only observable signature of the device-init-failure
        // abort path (exit code -1 within seconds of Ogre initialisation).




        // Applies the transport request to the "Render System=" line of
        // <game root>\Ogre.cfg via process-unique temp file + MoveFileEx
        // replace; every other byte of the stock file is preserved.
        //
        // Missing-file bootstrap: when Ogre.cfg does not exist at all, the
        // transport previously failed open and the explicit request was lost
        // for one boot (stock recreated the file with DX9). Instead, write a
        // minimal single-line config image ("Render System=<name>"): stock's
        // own restore/default-seeding path completes every remaining section
        // on this same boot (RE matrix case cfg-missing proved the game fully
        // recreates the file even from nothing).
        //
        // Any failure leaves the stock file untouched (fail open to stock
        // selection) and cleans up this process's temp file; the temp name is
        // PID-unique so two concurrent game processes can never collide or
        // delete each other's files.

        // Resolves this boot's backend request and applies the Ogre.cfg
        // transport when an explicit, capability-validated request exists.
        //
        // Caller MUST hold s_stateLock exclusively: this runs inside
        // InitializeOgreRenderProfiles' startup critical section, before the
        // observation thread exists. SRW locks are not recursive, which is why
        // no locking happens in here despite all the s_* state mutation.

        // ---- startup configuration-load interception (the Seam A trigger) --
        //
        // Binary facts (GOG 2.2.301, image base 0x00400000; verified against
        // the import table and a full .text scan of FF 15 <IAT disp>; Steam
        // shares every .rdata/.idata fact and settles to identical .text):
        //
        //   Ogre::ConfigFile::load(const String&, const String&, bool)
        //     mangled: ?load@ConfigFile@Ogre@@QAEXABV?$basic_string@DU?$char_
        //              traits@D@std@@V?$allocator@D@2@@std@@0_N@Z
        //     IAT slot VA 0x00869D08 (RVA 0x00469D08), OgreMain.dll import.
        //
        //   Startup call chain: FUN_00663ED0 (graphics bootstrap) loads
        //   <game root>\Ogre.cfg through this import with its only call at
        //   0x006640E4 = `FF 15 08 9D 86 00` (return address 0x006640EA),
        //   then tail-continues into FUN_00664110 which reads getSetting(
        //   "Render System") — the exact seam ordering we need: our transport
        //   runs inside load(), before that read.
        //
        //   A second unrelated caller exists at 0x0066471E inside
        //   FUN_00664110; it is excluded by the return-address gate below.
        //
        // Install-time validation (DllMain, loader-lock-bounded, no .text
        // access so SteamStub-at-rest bytes are never consulted):
        //   1. main module name is battlezone98redux.exe;
        //   2. SizeOfImage matches a known qualified build
        //      (GOG 0x290F000 / Steam 0x292F000 incl. .bind);
        //   3. plaintext .rdata identity marker "Ogre.cfg\0" sits at the
        //      qualified VA 0x00892030 (identical both storefronts);
        //   4. OgreMain.dll is loaded and exports exactly the mangled import;
        //   5. IAT slot 0x469D08 is bound to that export right now.
        // Any miss fails closed: no hook, feature inert, pure stock behavior.
        //
        // Call-time validation (game thread, .text settled by definition since
        // the CPU is executing it): return address == 0x006640EA AND the six
        // call-site bytes still equal FF 15 08 9D 86 00 AND the first string
        // argument names Ogre.cfg. Only then does the one-shot transport run.




        // Loader-lock-bounded install: header/name/export/slot checks plus one
        // protected pointer swap. No CRT containers, no filesystem, no waits,
        // no .text reads and no normal logger calls (Steam-safe at attach
        // time). Failures publish only a fixed enum; the patch thread reports
        // that result later, after DllMain has released the loader lock.


        // Post-settle call-site proof: the six bytes at the known startup call
        // instruction must still be `call dword ptr [0x00869D08]`. Runs on the
        // game thread, so SteamStub has long since decrypted .text.


        // SEH boundary: the forwarder itself holds no unwinding objects, so a
        // fault anywhere in the gate/transport degrades to stock behavior.


        // Seeds this boot's request from the seam's published record. Call
        // with s_stateLock held. The copy is taken under the seam's own lock,
        // so it is never torn, but it only carries the decision once the
        // intercepted ConfigFile::load has run, and on a GOG boot that is
        // about five seconds after InitializeOgreRenderProfiles first copied
        // it. Every reader of s_bootRequest therefore seeds on the way in,
        // and the first copy that carries selectionRan holds for the boot.
        // Returns true when this call did the seeding.
        bool SeedBootRequestFromSeamLocked(const char* when)
        {
            if (s_seededFromSeam)
            {
                return false;
            }
            StartupSeam::StartupRendererResult startup = {};
            if (!StartupSeam::CopyStartupRendererResult(&startup, sizeof(startup)) ||
                startup.selectionRan == 0)
            {
                return false;
            }
            s_bootRequest.backend = BackendFromWire(startup.requestedBackend);
            s_bootRequest.source = SourceFromWire(startup.requestSource);
            s_transportWrittenThisBoot = startup.transportWritten != 0;
            s_seededFromSeam = true;
            LogShimA(LogLevel::Info, kLogTag,
                     "backend.boot record seeded at %s: requested=%s source=%s transport=%s",
                     when, RequestedBackendName(s_bootRequest.backend),
                     s_bootRequest.source == BackendSelection::RequestSource::CliOverride
                         ? "cli-override"
                     : s_bootRequest.source == BackendSelection::RequestSource::Persistent
                         ? "persistent"
                         : "none",
                     s_transportWrittenThisBoot ? "written" : "not-written");
            return true;
        }

        // Post-establishment classification. Runs on the observation worker
        // after the active render system was identified (or after the window
        // closed without identification). Pure reporting: never mutates Ogre.
        // Takes the state lock only briefly to snapshot boot request state;
        // all file reads happen outside it.
        void ReportSelectionOutcome(bool identified, bool effectiveIsDx11)
        {
            AcquireSRWLockExclusive(&s_stateLock);
            SeedBootRequestFromSeamLocked("outcome report");
            const BackendSelection::BootRequest boot = s_bootRequest;
            const bool transportWritten = s_transportWrittenThisBoot;
            ReleaseSRWLockExclusive(&s_stateLock);

            if (boot.backend == RendererBackend::Auto)
            {
                if (identified)
                {
                    LogShimA(LogLevel::Info, kLogTag,
                             "backend.selection=stock requested=Auto effective=%s "
                             "reason=stock",
                             effectiveIsDx11 ? "DX11" : "DX9");
                    StartupSeam::ClearPendingMarker();
                }
                return;
            }

            BackendSelection::OutcomeInput input;
            input.haveRequest = true;
            input.requested = boot.backend;
            input.source = boot.source;
            input.backendIdentified = identified;
            input.effective =
                effectiveIsDx11 ? ActiveBackend::DX11 : ActiveBackend::DX9;

            if (identified)
            {
                // Post-boot stock line is the signal distinguishing a ladder
                // fallback that rewrote the transport (backend-unavailable)
                // from other mismatches. Read OUTSIDE any lock.
                const auto dir = GetMainModuleDirectory();
                std::string cfgText;
                if (!dir.empty())
                {
                    FILE* file = nullptr;
                    const auto cfgPath = dir / "Ogre.cfg";
                    if (_wfopen_s(&file, cfgPath.c_str(), L"rb") == 0 && file != nullptr)
                    {
                        char buffer[2048] = {};
                        const size_t got = fread(buffer, 1, sizeof(buffer) - 1, file);
                        fclose(file);
                        cfgText.assign(buffer, got);
                    }
                }
                input.stockLineAfterBoot =
                    BackendSelection::ExtractStockRenderSystemValue(cfgText);
            }

            const auto reason = BackendSelection::ClassifyOutcome(input);
            const char* requestedText = RequestedBackendName(boot.backend);
            const char* effectiveText =
                identified ? (effectiveIsDx11 ? "DX11" : "DX9") : "none";

            LogShimA(reason == BackendSelection::SelectionReason::None ||
                             reason == BackendSelection::SelectionReason::CliOverride ||
                             reason == BackendSelection::SelectionReason::Stock
                         ? LogLevel::Info
                         : LogLevel::Warn,
                     kLogTag,
                     "backend.selection=%s requested=%s effective=%s reason=%s%s",
                     boot.source == BackendSelection::RequestSource::None ? "stock"
                                                                          : "override",
                     requestedText, effectiveText, BackendSelection::ReasonName(reason),
                     transportWritten ? " transport=written" : "");
            if (reason == BackendSelection::SelectionReason::BackendUnavailable)
            {
                LogShimA(LogLevel::Info, kLogTag,
                         "preserving requested backend=%s (openshim.ini unchanged; "
                         "stock rewrote Ogre.cfg only)",
                         requestedText);
            }

            // Establishment happened: this boot consumed its marker. On
            // non-identification the marker survives so an abnormal exit is
            // still attributed on the next launch.
            if (identified)
            {
                StartupSeam::ClearPendingMarker();
            }
        }

        // ---- deployed Enhanced renderer-resource validation -----------------

        // Thin runtime wrapper: the actual file-set contract lives in
        // src/engine/render_profile_resources.cpp (unit-tested against real
        // directory trees); this layer adds the game-directory join and the
        // log formatting.
        bool ValidateDeployedResourceSet()
        {
            const std::filesystem::path gameDir = GetMainModuleDirectory();
            if (gameDir.empty())
            {
                LogShimA(LogLevel::Warn, kLogTag,
                         "Enhanced resource set unverifiable: main module directory unknown");
                return false;
            }

            std::string problem;
            std::filesystem::path resourceDir;
            if (!Assets::ProbeEnhancedResourcesAt(
                    gameDir, problem, &resourceDir))
            {
                LogShimA(LogLevel::Warn, kLogTag,
                         "Enhanced unavailable: %s",
                         problem.c_str());
                return false;
            }

            LogShimA(LogLevel::Info, kLogTag,
                     "resource-version=%s resources compatible=yes (%zu files verified root=%s)",
                     kEnhancedResourcesVersion,
                     RequiredEnhancedResourceCount(),
                     resourceDir.string().c_str());
            return true;
        }

        // ---- resolution + diagnostics ----------------------------------------

        uint32_t ComposeCapabilityMaskLocked()
        {
            uint32_t mask = CapabilitiesForBackend(s_detectedBackend);
            if (!s_schemeTakeoverInstalled.load(std::memory_order_acquire))
            {
                mask &= ~static_cast<uint32_t>(CapSchemeRewrite);
            }
            // Resource findings only ever REMOVE base bits, then add the two
            // resource-derived bits. CapEnhancedResources is the MANDATORY
            // set (gates Enhanced itself in the resolver); CapIblResources is
            // the OPTIONAL IBL extras (never gates the profile).
            if (s_resourcesValid)
            {
                mask |= static_cast<uint32_t>(CapIblResources) |
                        static_cast<uint32_t>(CapEnhancedResources);
            }
            else
            {
                mask &= ~(static_cast<uint32_t>(CapIblResources) |
                          static_cast<uint32_t>(CapEnhancedResources));
            }
            return mask;
        }

        const char* ContentRequestName(ContentRequest request)
        {
            switch (request)
            {
            case ContentRequest::Retro: return "Retro";
            case ContentRequest::Redux: return "Redux";
            case ContentRequest::Enhanced: return "Enhanced";
            default: return "Inherit";
            }
        }

        void EmitDiagnosticsLocked()
        {
            static ResolverResult s_lastReported {};
            static uint32_t s_lastMask = 0;
            static BackendSelection::BootRequest s_lastBootReported {};
            static bool s_haveLast = false;

            SeedBootRequestFromSeamLocked("diagnostics");

            if (s_haveLast &&
                s_lastReported.effectiveProfile == s_effective.effectiveProfile &&
                s_lastReported.fellBack == s_effective.fellBack &&
                s_lastMask == s_capabilityMask &&
                s_lastBootReported.backend == s_bootRequest.backend &&
                s_lastBootReported.source == s_bootRequest.source &&
                strcmp(s_lastReported.reason, s_effective.reason) == 0)
            {
                return;
            }

            s_lastReported = s_effective;
            s_lastMask = s_capabilityMask;
            s_lastBootReported = s_bootRequest;
            s_haveLast = true;

            // Report THIS BOOT's effective request (CLI override included),
            // not just the persistent preference: requested/effective must
            // stay attributable to what was actually asked of stock selection
            // this launch.
            const char* requestedName =
                s_bootRequest.backend == RendererBackend::DX11 ? "DX11"
                : s_bootRequest.backend == RendererBackend::DX9 ? "DX9"
                                                                : "Auto";

            LogShimA(LogLevel::Info, kLogTag,
                     "backend.requested=%s backend.effective=%s",
                     requestedName, BackendName(s_effective.effectiveBackend));
            LogShimA(LogLevel::Info, kLogTag,
                     "profile.user=%s profile.content=%s profile.effective=%s profile.source=%s",
                     ProfileName(s_userProfile),
                     s_contentOverridePresent ? ContentRequestName(s_contentRequest) : "Inherit",
                     ProfileName(s_effective.effectiveProfile),
                     (s_contentOverridePresent && s_contentRequest != ContentRequest::Inherit)
                         ? "EXU" : "user");
            LogShimA(LogLevel::Info, kLogTag,
                     "enhanced.supported=%s resources.compatible=%s capabilities=0x%08X",
                     ProfileRequirementsMet(Profile::Enhanced, s_capabilityMask) ? "yes" : "no",
                     s_resourcesValid ? "yes" : "no",
                     s_capabilityMask);
            LogShimA(LogLevel::Info, kLogTag,
                     "enhanced.sharpening=%s enhanced.linearLighting=%s enhanced.pssm=%s "
                     "enhanced.lightSelection=%s",
                     HasCapability(s_capabilityMask, CapNormalSharpening) ? "yes" : "no",
                     HasCapability(s_capabilityMask, CapLinearLighting) ? "yes" : "no",
                     HasCapability(s_capabilityMask, CapModernPssm) ? "yes" : "no",
                     HasCapability(s_capabilityMask, CapLightSelection) ? "yes" : "no");

            if (s_effective.fellBack && s_effective.reason[0] != '\0')
            {
                // Before the backend is observed the resolver runs on the DX9
                // placeholder, so a fallback here is provisional, not a fault.
                if (s_backendDetected)
                    LogShimA(LogLevel::Warn, kLogTag, "fallback=%s", s_effective.reason);
                else
                    LogShimA(LogLevel::Info, kLogTag,
                             "fallback=%s (provisional: backend not observed yet)",
                             s_effective.reason);
            }
        }

        void ResolveAndPublishLocked(const char* context)
        {
            s_capabilityMask = ComposeCapabilityMaskLocked();

            ResolverInput input;
            input.requestedBackend = s_requestedBackend;
            input.detectedBackend = s_detectedBackend;
            input.userProfile = s_userProfile;
            input.contentOverridePresent = s_contentOverridePresent;
            input.contentOverride = s_contentRequest;
            input.capabilityMask = s_capabilityMask;

            const Profile previous = s_effective.effectiveProfile;
            const bool previousFallBack = s_effective.fellBack;

            s_effective = ResolveRenderProfile(input);
            s_effectiveProfileAtomic.store(
                static_cast<uint8_t>(s_effective.effectiveProfile),
                std::memory_order_release);

            if (previous != s_effective.effectiveProfile ||
                previousFallBack != s_effective.fellBack)
            {
                LogShimA(LogLevel::Info, kLogTag,
                         "resolved (%s): effective=%s",
                         context != nullptr ? context : "?",
                         ProfileName(s_effective.effectiveProfile));
            }
            EmitDiagnosticsLocked();
        }

        // ---- guarded direct-Ogre helpers -------------------------------------
        //
        // MSVC forbids __try in functions that require object unwinding, so
        // every SEH body lives in a noinline core whose scope holds only POD;
        // all std::string construction and export resolution happens in the
        // wrappers outside the guarded region.

        template <typename T>
        T ResolveOgreExport(const char* mangled)
        {
            const HMODULE ogre = GetModuleHandleA("OgreMain.dll");
            if (ogre == nullptr)
            {
                return nullptr;
            }
            return reinterpret_cast<T>(GetProcAddress(ogre, mangled));
        }

        using FnRootGetSingletonPtr = void* (*)();
        using FnRootGetRenderSystem = void* (__thiscall*)(void*);
        using FnRsGetViewport = void* (__thiscall*)(void*);
        using FnRootGetAutoWindow = void* (__thiscall*)(void*);
        using FnRtGetNumViewports = unsigned short (__thiscall*)(void*);
        using FnRtGetViewport = void* (__thiscall*)(void*, unsigned short);
        using FnVpGetTarget = void* (__thiscall*)(void*);
        using FnVpGetScheme = const std::string& (__thiscall*)(void*);
        using FnVpSetScheme = void (__thiscall*)(void*, const std::string&);
        using FnCompositorGetSingletonPtr = void* (*)();
        using FnCompositorSetEnabled =
            void (__thiscall*)(void*, void*, const std::string&, bool);

        // ---- backend observation --------------------------------------------

        // Returns the active render system, null when there is none yet, and
        // sets faulted when Root could not be read.
        __declspec(noinline) static void* GuardedGetActiveRenderSystem(
            FnRootGetSingletonPtr rootSingleton,
            FnRootGetRenderSystem getRenderSystem,
            bool& faulted)
        {
            faulted = false;
            __try
            {
                void* root = rootSingleton();
                return root != nullptr ? getRenderSystem(root) : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                faulted = true;
                return nullptr;
            }
        }

        // Returns 0 = not ready, 1 = DX11, 2 = DX9, 3 = OpenGL,
        // 4 = unknown, -1 = transient fault (retry).
        //
        // Callable from any thread, also while the engine destroys Root at
        // exit: getSingletonPtr and getRenderSystem only read a pointer, and
        // the render system is identified by the DLL its vtable is in. Do not
        // go back to Root::getRenderSystemByName: it makes a virtual call on
        // every registered render system, and at exit some are already freed.
        int DetectActiveBackend()
        {
            // Deliberately NOT cached in function-local statics: this polls
            // from a worker that starts before OgreMain.dll loads, and a
            // first-call nullptr would otherwise be cached for the process
            // lifetime (the exact failure the matrix caught).
            const FnRootGetSingletonPtr rootSingleton =
                ResolveOgreExport<FnRootGetSingletonPtr>("?getSingletonPtr@Root@Ogre@@SAPAV12@XZ");
            if (rootSingleton == nullptr)
            {
                static bool s_loggedRootWait = false;
                if (!s_loggedRootWait)
                {
                    s_loggedRootWait = true;
                    LogShimA(LogLevel::Info, kLogTag,
                             "observation: waiting for OgreMain Root export");
                }
                return 0;
            }
            static bool s_loggedRootReady = false;
            if (!s_loggedRootReady)
            {
                s_loggedRootReady = true;
                LogShimA(LogLevel::Info, kLogTag,
                         "observation: Root export resolved");
            }
            static FnRootGetRenderSystem getRenderSystem = nullptr;
            if (getRenderSystem == nullptr)
            {
                getRenderSystem =
                    ResolveOgreExport<FnRootGetRenderSystem>("?getRenderSystem@Root@Ogre@@QAEPAVRenderSystem@2@XZ");
            }
            if (getRenderSystem == nullptr)
            {
                static bool warned = false;
                if (!warned)
                {
                    warned = true;
                    LogShimA(LogLevel::Warn, kLogTag,
                             "observation: Root::getRenderSystem export unresolved");
                }
                return 0;
            }
            bool faulted = false;
            void* active = GuardedGetActiveRenderSystem(rootSingleton, getRenderSystem, faulted);
            if (active == nullptr)
            {
                return faulted ? -1 : 0;
            }
            static const char* const kOwners[] = {
                "RenderSystem_Direct3D11.dll",
                "RenderSystem_Direct3D9.dll",
                "RenderSystem_GL.dll",
                "OgreMain.dll",
            };
            switch (VtableOwner::Find(active, kOwners, std::size(kOwners)))
            {
            case 0: return 1;
            case 1: return 2;
            case 2: return 3;
            case VtableOwner::Other: return 4;
            case VtableOwner::Faulted: return -1;
            // The base-class vtable (OgreMain) or no module at all: the object
            // is being built or destroyed.
            default: return 0;
            }
        }

        unsigned __stdcall BackendObservationThread(void*)
        {
            LogShimA(LogLevel::Info, kLogTag, "backend observation thread started");
            constexpr DWORD pollMs = 250;
            constexpr DWORD slowStartWarnMs = 90000;
            DWORD waited = 0;
            bool dx11 = false;

            // No deadline: a slow PC can take minutes to create its render
            // system, and giving up left Enhanced and the DX11 guards off for
            // the whole session on a Direct3D 11 device.
            for (;;)
            {
                // Authoritative signal only: pointer-identity comparison of the
                // engine's ACTIVE render system against the known subsystems
                // via exported Root APIs. Module presence is NOT used: Ogre
                // loads every configured render-system plugin, so module
                // enumeration races plugin order and misreports the backend.
                const int identified = DetectActiveBackend();
                if (identified == 1)
                {
                    dx11 = true;
                    LogShimA(LogLevel::Info, kLogTag,
                             "backend identified: active render system is Direct3D11");
                    BZROpenShim::RefreshStartupPreflightOverlaysAfterRendererStart();
                    break;
                }
                if (identified == 2)
                {
                    dx11 = false;
                    LogShimA(LogLevel::Info, kLogTag,
                             "backend identified: active render system is Direct3D9");
                    BZROpenShim::RefreshStartupPreflightOverlaysAfterRendererStart();
                    break;
                }
                if (identified == 3)
                {
                    LogShimA(LogLevel::Warn, kLogTag,
                             "backend observation: active render system is OpenGL; "
                             "conservative DX9 assumptions stay active");
                    BZROpenShim::RefreshStartupPreflightOverlaysAfterRendererStart();
                    ReportSelectionOutcome(false, false);
                    return 0;
                }
                if (identified == 4)
                {
                    LogShimA(LogLevel::Warn, kLogTag,
                             "backend observation: active render system unrecognized; "
                             "conservative DX9 assumptions stay active");
                    BZROpenShim::RefreshStartupPreflightOverlaysAfterRendererStart();
                    ReportSelectionOutcome(false, false);
                    return 0;
                }
                Sleep(pollMs);
                if (waited < slowStartWarnMs)
                {
                    waited += pollMs;
                    if (waited >= slowStartWarnMs)
                    {
                        // The pending marker survives until a backend is
                        // identified, so an abnormal exit before that is still
                        // attributed on the next launch.
                        LogShimA(LogLevel::Warn, kLogTag,
                                 "no active render system after %lu ms; still waiting, "
                                 "conservative DX9 assumptions until then",
                                 static_cast<unsigned long>(slowStartWarnMs));
                    }
                }
            }

            AcquireSRWLockExclusive(&s_stateLock);
            s_detectedBackend = dx11 ? ActiveBackend::DX11 : ActiveBackend::DX9;
            s_backendDetected = true;
            s_detectedDx11Atomic.store(dx11, std::memory_order_release);
            ResolveAndPublishLocked("backend observed");
            ReleaseSRWLockExclusive(&s_stateLock);
            // Seam A outcome reporting: pure logging + marker bookkeeping.
            ReportSelectionOutcome(true, dx11);
            // This is a worker thread: never touch Ogre viewports from here.
            // Publish the pending flag; the scheme hook drains it on the
            // engine's own thread at the next setMaterialScheme call (~1 Hz).
            PublishReapplyPending();
            return 0;
        }

        // ---- viewport scheme takeover ----------------------------------------

        using FnViewportSetMaterialScheme = void (__thiscall*)(void*, const std::string&);

        // Identity: IAT slot of Ogre::Viewport::setMaterialScheme(const String&)
        // in battlezone98redux.exe, found by name in the import table
        // (ExtraUtilities' Environment.cpp hooks the same slot). Every call
        // site below must still be `call [slot]` before any write.
        uintptr_t g_ViewportSetMaterialSchemeIat = 0;

        struct SchemeCallSite
        {
            const char* row;
            const char* identity;
            uint32_t address;
        };

        SchemeCallSite kSchemeCallSites[] = {
            { "SchemeCallReassert", "settings reassert loop over all viewports", 0 },
            { "SchemeCallSecondaryViewport", "secondary viewport creation ('low-noshadow')", 0 },
            { "SchemeCallTertiaryViewport", "tertiary viewport creation ('low-noshadow')", 0 },
        };

        // The three call-site rows plus the import slot; all or nothing.
        bool SchemeTakeoverAddressesBound()
        {
            static const bool bound = [] {
                const HookEngine::EngineRow rows[] = {
                    { kSchemeCallSites[0].row, &kSchemeCallSites[0].address },
                    { kSchemeCallSites[1].row, &kSchemeCallSites[1].address },
                    { kSchemeCallSites[2].row, &kSchemeCallSites[2].address },
                };
                if (!HookEngine::BindEngineRows("Render profile scheme takeover", rows))
                    return false;
                g_ViewportSetMaterialSchemeIat = Hooks::FindMainImageImportSlot(
                    "OgreMain.dll",
                    "?setMaterialScheme@Viewport@Ogre@@QAEXABV?$basic_string@DU?$char_traits@D@std@@"
                    "V?$allocator@D@2@@std@@@Z");
                if (g_ViewportSetMaterialSchemeIat == 0)
                {
                    LogShimA(LogLevel::Warn, kLogTag,
                             "scheme takeover: Viewport::setMaterialScheme import not found");
                    return false;
                }
                return true;
            }();
            return bound;
        }

        // The patched instruction becomes `call [s_hookTrampolinePtr]`; the
        // cell and the function it names must outlive the process (namespace
        // scope both).
        void* s_hookTrampolinePtr =
            reinterpret_cast<void*>(&ViewportSetMaterialSchemeHookForward);

        FnViewportSetMaterialScheme OriginalSetMaterialSchemeFromIat()
        {
            return *reinterpret_cast<FnViewportSetMaterialScheme*>(
                g_ViewportSetMaterialSchemeIat);
        }

        // Tracks the engine's modern base so prefixed schemes keep resolving to
        // a sane quality level across switches. Written on the render thread by
        // the hook; read best-effort elsewhere (matches EXU's proven behavior).
        char (&LastModernBaseStorage())[32]
        {
            static char storage[32] = "high-pssm";
            return storage;
        }

        std::string_view LastModernBase()
        {
            return std::string_view(LastModernBaseStorage());
        }

        std::atomic<uint32_t> s_seenTierMask{ 0 };
        std::atomic<uint32_t> s_seenFamilyMask{ 0 };   // SchemePrune::kFamily* drawn

        void RememberModernBase(std::string_view modern)
        {
            char (&storage)[32] = LastModernBaseStorage();
            if (modern.size() < sizeof(storage))
            {
                std::memcpy(storage, modern.data(), modern.size());
                storage[modern.size()] = '\0';
            }
        }


        // ---- enhanced-scheme fallback ---------------------------------------
        //
        // The takeover above is viewport-global: it rewrites the engine's
        // scheme ("high-noshadow") to "en-high-noshadow" for everything drawn
        // through that viewport. Only materials that declare the enhanced
        // technique family can satisfy it -- in practice CR_BZTerrainBase,
        // CR_BZBase, and the materials that inherit them.
        //
        // A Workshop or converted legacy map whose terrain material inherits
        // stock BZTerrainBase has no "en-" technique at all. Ogre's default
        // answer to "no technique for the active scheme" is to fall back to the
        // material's FIRST technique, and BZTerrainBase opens with
        // `scheme high-pssm`. That pass consumes texWorldViewProj1..3; on a
        // viewport whose shadow setup never ran those arrive NaN, the sm4 pixel
        // shader writes NaN, and a UNORM target stores NaN as 0. The terrain
        // renders black -- on DX11 only, because only the sm4 path produces the
        // NaN. Same defect shape as [Fixes] MpVehiclePreviewShadowScheme,
        // reached through a different door.
        //
        // handleSchemeNotFound is Ogre's designed hook for exactly this case.
        // Strip our own prefix and hand back the material's own technique for
        // the base scheme, so unenhanced content renders the way it does under
        // the stock profile instead of falling through to PSSM.

        using FnMaterialManagerGetSingletonPtr = void* (*)();
        using FnMaterialManagerAddListener =
            void(__thiscall*)(void*, void*, const std::string&);
        using FnMaterialGetNumTechniques = unsigned short(__thiscall*)(const void*);
        using FnMaterialGetTechnique = void* (__thiscall*)(void*, unsigned short);
        using FnTechniqueGetSchemeName =
            const std::string& (__thiscall*)(const void*);
        using FnTechniqueGetLodIndex = unsigned short(__thiscall*)(const void*);
        using FnTechniqueIsSupported = bool(__thiscall*)(const void*);
        using FnTechniqueGetSchemeIndex = unsigned short(__thiscall*)(const void*);
        using FnMaterialManagerGetSchemeIndex =
            unsigned short(__thiscall*)(void*, const std::string&);

        struct OgreTechniqueApi
        {
            FnMaterialGetNumTechniques getNumTechniques = nullptr;
            FnMaterialGetTechnique getTechnique = nullptr;
            FnTechniqueGetSchemeName getSchemeName = nullptr;
            FnTechniqueGetLodIndex getLodIndex = nullptr;
            FnTechniqueIsSupported isSupported = nullptr;
            // Optional: lets the fallback compare schemes by index.
            // getSchemeName maps the index back to a name through
            // MaterialManager on every call, which made the per-draw fallback
            // ~2% of a frame on a busy map.
            FnTechniqueGetSchemeIndex getSchemeIndex = nullptr;
            FnMaterialManagerGetSingletonPtr getMaterialManager = nullptr;
            FnMaterialManagerGetSchemeIndex managerSchemeIndex = nullptr;

            bool Valid() const
            {
                return getNumTechniques != nullptr && getTechnique != nullptr &&
                       getSchemeName != nullptr && getLodIndex != nullptr &&
                       isSupported != nullptr;
            }
        };

        const OgreTechniqueApi& TechniqueApi()
        {
            static const OgreTechniqueApi api = [] {
                OgreTechniqueApi resolved;
                resolved.getNumTechniques =
                    ResolveOgreExport<FnMaterialGetNumTechniques>(
                        "?getNumTechniques@Material@Ogre@@QBEGXZ");
                resolved.getTechnique =
                    ResolveOgreExport<FnMaterialGetTechnique>(
                        "?getTechnique@Material@Ogre@@QAEPAVTechnique@2@G@Z");
                resolved.getSchemeName =
                    ResolveOgreExport<FnTechniqueGetSchemeName>(
                        "?getSchemeName@Technique@Ogre@@QBEABV?$basic_string@DU?"
                        "$char_traits@D@std@@V?$allocator@D@2@@std@@XZ");
                resolved.getLodIndex =
                    ResolveOgreExport<FnTechniqueGetLodIndex>(
                        "?getLodIndex@Technique@Ogre@@QBEGXZ");
                resolved.isSupported =
                    ResolveOgreExport<FnTechniqueIsSupported>(
                        "?isSupported@Technique@Ogre@@QBE_NXZ");
                resolved.getSchemeIndex =
                    ResolveOgreExport<FnTechniqueGetSchemeIndex>(
                        "?_getSchemeIndex@Technique@Ogre@@QBEGXZ");
                resolved.getMaterialManager =
                    ResolveOgreExport<FnMaterialManagerGetSingletonPtr>(
                        "?getSingletonPtr@MaterialManager@Ogre@@SAPAV12@XZ");
                resolved.managerSchemeIndex =
                    ResolveOgreExport<FnMaterialManagerGetSchemeIndex>(
                        "?_getSchemeIndex@MaterialManager@Ogre@@UAEGABV?$basic_string@DU?"
                        "$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
                return resolved;
            }();
            return api;
        }

        // The same scheme from another family (plain, en-, og-): the import
        // scheme prune keeps only the families drawn so far, so a material
        // parsed before a profile switch may lack the new family entirely.
        // Only reached when the scheme and its plain base both missed.
        void* ResolveOtherFamilyTechnique(const OgreTechniqueApi& api,
                                          std::string_view name,
                                          void* material,
                                          unsigned short lodIndex)
        {
            const std::string_view base = SchemePrune::StripFamily(name);
            void* schemeMatch = nullptr;
            const unsigned short count = api.getNumTechniques(material);
            for (unsigned short i = 0; i < count; ++i)
            {
                void* technique = api.getTechnique(material, i);
                if (technique == nullptr || !api.isSupported(technique))
                {
                    continue;
                }
                const std::string_view other(api.getSchemeName(technique));
                if (other == name || SchemePrune::StripFamily(other) != base)
                {
                    continue;
                }
                if (api.getLodIndex(technique) == lodIndex)
                {
                    return technique;
                }
                if (schemeMatch == nullptr)
                {
                    schemeMatch = technique;
                }
            }
            return schemeMatch;
        }

        // The same shadow mode from another tier, same family first: a
        // material parsed before the player changed quality kept only the old
        // tier. Only used once two tiers have been seen this session.
        void* ResolveOtherTierTechnique(const OgreTechniqueApi& api,
                                        std::string_view name,
                                        void* material,
                                        unsigned short lodIndex)
        {
            const auto suffix = [](std::string_view s) {
                s = SchemePrune::StripFamily(s);
                const size_t dash = s.find('-');
                return dash == std::string_view::npos ? std::string_view{} : s.substr(dash);
            };
            const std::string_view want = suffix(name);
            const uint32_t family = SchemePrune::FamilyBit(name);
            void* best = nullptr;
            int bestScore = -1;
            const unsigned short count = api.getNumTechniques(material);
            for (unsigned short i = 0; i < count; ++i)
            {
                void* technique = api.getTechnique(material, i);
                if (technique == nullptr || !api.isSupported(technique))
                {
                    continue;
                }
                const std::string_view other(api.getSchemeName(technique));
                if (SchemePrune::TierBit(other) == 0 || suffix(other) != want ||
                    SchemePrune::StripFamily(other) == SchemePrune::kSecondaryViewportScheme)
                {
                    continue;
                }
                const int score = (SchemePrune::FamilyBit(other) == family ? 2 : 0) +
                                  (api.getLodIndex(technique) == lodIndex ? 1 : 0);
                if (score > bestScore)
                {
                    best = technique;
                    bestScore = score;
                }
            }
            return best;
        }

        void* ResolvePrunedTechnique(const OgreTechniqueApi& api,
                                     std::string_view name,
                                     void* material,
                                     unsigned short lodIndex)
        {
            if (void* technique = ResolveOtherFamilyTechnique(api, name, material, lodIndex))
            {
                return technique;
            }
            const uint32_t tiers = s_seenTierMask.load(std::memory_order_acquire);
            return (tiers & (tiers - 1)) != 0 ? ResolveOtherTierTechnique(api, name, material, lodIndex)
                                              : nullptr;
        }

        // A viewport that never had a scheme set asks for Ogre's default,
        // which the RTShaderSystem renames "ShaderGeneratorDefaultScheme". The
        // engine draws one world pass per frame that way (see the pass note in
        // chunk_proxy_render.cpp), and no material declares the name, so Ogre
        // falls back to the technique with the LOWEST scheme index. On stock
        // content that is the plain high-pssm technique. Once the prune drops
        // the plain family, the lowest index left is the material's "glow"
        // technique, because glow was registered before any en-/og- scheme:
        // a black glow map drawn as the surface (CRA Ganymede: GA_DETAIL_ATLAS,
        // cspilo). Reproduce stock's pick instead: rank each technique by the
        // index of its family-stripped scheme, so en-high-pssm stands in for
        // the pruned high-pssm. Tier-less schemes (glow) rank last, so a tier
        // whose plain name was first registered after glow cannot lose to it.
        // A material that still has a plain tier technique keeps Ogre's answer.
        bool IsUnsetViewportScheme(std::string_view name)
        {
            return name == "ShaderGeneratorDefaultScheme" || name == "Default";
        }

        void* ResolveUnsetSchemeTechnique(const OgreTechniqueApi& api,
                                          void* material,
                                          unsigned short lodIndex,
                                          uint32_t families)
        {
            if (api.getSchemeIndex == nullptr || api.getMaterialManager == nullptr ||
                api.managerSchemeIndex == nullptr)
            {
                return nullptr;
            }
            void* const manager = api.getMaterialManager();
            if (manager == nullptr)
            {
                return nullptr;
            }
            // Per technique scheme index: the family-stripped name's index,
            // its family and whether it names a tier. Indices are never
            // renumbered, so entries hold for the process; getSchemeName is
            // only paid once per scheme, not per draw.
            struct SchemeFacts
            {
                unsigned short strippedIndex;
                uint32_t family;
                bool tiered;
            };
            thread_local std::unordered_map<unsigned short, SchemeFacts> t_facts;
            void* best = nullptr;
            unsigned int bestKey = ~0u;
            const unsigned short count = api.getNumTechniques(material);
            for (unsigned short i = 0; i < count; ++i)
            {
                void* technique = api.getTechnique(material, i);
                if (technique == nullptr || !api.isSupported(technique))
                {
                    continue;
                }
                const unsigned short own = api.getSchemeIndex(technique);
                if (own == 0)
                {
                    return nullptr;   // a scheme-less (Default) technique: stock picks it
                }
                auto it = t_facts.find(own);
                if (it == t_facts.end())
                {
                    const std::string& scheme = api.getSchemeName(technique);
                    const std::string stripped(SchemePrune::StripFamily(scheme));
                    it = t_facts.emplace(own, SchemeFacts{ api.managerSchemeIndex(manager, stripped),
                                                           SchemePrune::FamilyBit(scheme),
                                                           SchemePrune::TierBit(scheme) != 0 }).first;
                }
                const SchemeFacts& facts = it->second;
                if (facts.tiered && facts.family == SchemePrune::kFamilyPlain)
                {
                    return nullptr;   // not pruned here: Ogre's own pick is stock's
                }
                // Tiered first, then lowest stripped index, a seen family, the LOD.
                const unsigned int key = (facts.tiered ? 0u : 1u << 20) |
                                         (static_cast<unsigned int>(facts.strippedIndex) << 2) |
                                         ((facts.family & families) != 0 ? 0u : 2u) |
                                         (api.getLodIndex(technique) == lodIndex ? 0u : 1u);
                if (key < bestKey)
                {
                    best = technique;
                    bestKey = key;
                }
            }
            return best;
        }

        void* ResolveBaseSchemeTechnique(const std::string& schemeName,
                                         void* material,
                                         unsigned short lodIndex)
        {
            if (material == nullptr)
            {
                return nullptr;
            }

            const std::string_view name(schemeName);
            if (!name.starts_with("en-") && !name.starts_with("og-"))
            {
                // Not a scheme this layer invents. Anything else is the
                // engine's or a mod's business, so leave Ogre's answer alone,
                // unless the prune dropped this engine scheme's plain family.
                // Same for a tier the prune dropped before the player changed quality.
                const uint32_t families = s_seenFamilyMask.load(std::memory_order_acquire);
                const uint32_t tiers = s_seenTierMask.load(std::memory_order_acquire);
                const bool familyPruned = families != 0 && (families & SchemePrune::kFamilyPlain) == 0;
                // Any en-/og- family drawn: the prune may have dropped this
                // material's plain techniques (checked per material inside).
                if ((families & ~SchemePrune::kFamilyPlain) != 0 && IsUnsetViewportScheme(name))
                {
                    const OgreTechniqueApi& api = TechniqueApi();
                    return api.Valid() ? ResolveUnsetSchemeTechnique(api, material, lodIndex, families)
                                       : nullptr;
                }
                const bool tierChanged = (tiers & (tiers - 1)) != 0;
                if ((!familyPruned && !tierChanged) || !IsModernMaterialScheme(name))
                {
                    return nullptr;
                }
                const OgreTechniqueApi& api = TechniqueApi();
                return api.Valid() ? ResolvePrunedTechnique(api, name, material, lodIndex) : nullptr;
            }
            const std::string_view base = name.substr(3);
            if (base.empty())
            {
                return nullptr;
            }

            const OgreTechniqueApi& api = TechniqueApi();
            if (!api.Valid())
            {
                return nullptr;
            }

            // MaterialManager never removes or renumbers a scheme, so the
            // index the base name maps to stands for the life of the process.
            // Ask the manager for it up front: on a map whose materials have
            // no base-scheme technique, learning it from a matching technique
            // never happens. (_getSchemeIndex registers an unknown name, which
            // is harmless: a scheme with no techniques draws nothing.)
            // Heterogeneous lookup: this runs for every renderable of every
            // en-/og- miss each frame, so the hit path allocates no string.
            struct SchemeNameHash
            {
                using is_transparent = void;
                size_t operator()(std::string_view v) const noexcept { return std::hash<std::string_view>{}(v); }
            };
            thread_local std::unordered_map<std::string, unsigned short, SchemeNameHash, std::equal_to<>>
                t_baseSchemeIndex;
            auto learned = t_baseSchemeIndex.find(base);
            if (learned == t_baseSchemeIndex.end() && api.getSchemeIndex != nullptr &&
                api.getMaterialManager != nullptr && api.managerSchemeIndex != nullptr)
            {
                if (void* const manager = api.getMaterialManager())
                {
                    const std::string baseName(base);
                    learned = t_baseSchemeIndex
                                  .emplace(baseName, api.managerSchemeIndex(manager, baseName))
                                  .first;
                }
            }
            const bool byIndex = learned != t_baseSchemeIndex.end();
            const unsigned short baseIndex = byIndex ? learned->second : 0;

            void* schemeMatch = nullptr;
            const unsigned short count = api.getNumTechniques(material);
            for (unsigned short i = 0; i < count; ++i)
            {
                void* technique = api.getTechnique(material, i);
                if (technique == nullptr)
                {
                    continue;
                }
                // Ogre requires a technique that is supported on this hardware;
                // returning an unsupported one fails later and less visibly.
                if (!api.isSupported(technique))
                {
                    continue;
                }
                if (byIndex)
                {
                    if (api.getSchemeIndex(technique) != baseIndex)
                    {
                        continue;
                    }
                }
                else
                {
                    if (std::string_view(api.getSchemeName(technique)) != base)
                    {
                        continue;
                    }
                    if (api.getSchemeIndex != nullptr)
                    {
                        t_baseSchemeIndex.emplace(std::string(base),
                                                  api.getSchemeIndex(technique));
                    }
                }
                if (api.getLodIndex(technique) == lodIndex)
                {
                    return technique;
                }
                if (schemeMatch == nullptr)
                {
                    schemeMatch = technique;
                }
            }
            // Prefer the exact LOD; otherwise any supported technique in the
            // base scheme still beats technique 0 from a foreign scheme.
            return schemeMatch != nullptr
                       ? schemeMatch
                       : ResolvePrunedTechnique(api, name, material, lodIndex);
        }

        // ---- DX11 legacy material compatibility probe ----------------------
        //
        // Design anchor for Docs/DX11_LEGACY_MATERIAL_COMPATIBILITY.md.
        // handleSchemeNotFound is Ogre's designed hook for a missing scheme;
        // the ISDF Chronicles repro shows a second DX11-only failure shape on
        // top of that: materials whose techniques exist but are unsupported
        // on D3D11 (true fixed-function passes with no VS/PS at all, plus
        // programmable passes referencing SM2/SM3-only families such as
        // Effect_*/Textured_*/Untextured_*/Sky_*/simple_one_tex). D3D11 has
        // no fixed pipeline, so Ogre reaches the render path with no shaders
        // bound and throws per draw (1,300 observed) plus "Invalid target
        // for D3D11 shader" spam (264 observed).
        //
        // Policy lives in the pure engine module
        // (include/dx11_legacy_material_compat.h); this layer only resolves
        // the narrow Ogre ABI needed to inspect techniques/passes, builds a
        // LegacyPassDesc, classifies it, logs once per unique miss, bumps
        // counters, and fails closed to nullptr (Ogre's stock answer) when
        // no compat path can be proven. The first instantiation slice now
        // deep-clones one-pass source techniques, swaps in
        // OSE_Compat_*/OSE_FixedFunc_* SM4 programs, reloads the parent
        // material so Ogre recompiles its supported-technique table, and
        // returns the generated technique directly. Multi-pass and aggressive
        // conversion remain diagnostic-only until each pass can be classified.
        //
        // Constraints honored here: DX9 untouched (DX11-gated), native DX11
        // techniques untouched (only reached when no supported technique
        // exists), no disk rewriting, no per-draw generation (once-only log
        // + cache-key set), aggressive mode OFF by default.

        using FnTechniqueGetNumPasses = unsigned short(__thiscall*)(const void*);
        using FnTechniqueGetPass = void* (__thiscall*)(void*, unsigned short);
        using FnPassHasVertexProgram = bool(__thiscall*)(const void*);
        using FnPassHasFragmentProgram = bool(__thiscall*)(const void*);
        using FnPassGetVertexProgramName =
            const std::string& (__thiscall*)(const void*);
        using FnPassGetFragmentProgramName =
            const std::string& (__thiscall*)(const void*);
        using FnPassGetNumTexUnits = unsigned short(__thiscall*)(const void*);
        using FnPassGetLightingEnabled = bool(__thiscall*)(const void*);
        using FnResourceGetName =
            const std::string& (__thiscall*)(const void*);
        using FnMaterialCreateTechnique = void* (__thiscall*)(void*);
        using FnMaterialRemoveTechnique = void(__thiscall*)(void*, unsigned short);
        using FnMaterialNotifyNeedsRecompile = void(__thiscall*)(void*);
        using FnTechniqueAssign = void* (__thiscall*)(void*, const void*);
        using FnTechniqueSetSchemeName =
            void(__thiscall*)(void*, const std::string&);
        using FnTechniqueSetLodIndex = void(__thiscall*)(void*, unsigned short);
        using FnPassSetProgram =
            void(__thiscall*)(void*, const std::string&, bool);
        using FnResourceLoad = void(__thiscall*)(void*, bool);

        struct OgreCompatPassApi
        {
            FnTechniqueGetNumPasses getNumPasses = nullptr;
            FnTechniqueGetPass getPass = nullptr;
            FnPassHasVertexProgram hasVertexProgram = nullptr;
            FnPassHasFragmentProgram hasFragmentProgram = nullptr;
            FnPassGetVertexProgramName getVertexProgramName = nullptr;
            FnPassGetFragmentProgramName getFragmentProgramName = nullptr;
            FnPassGetNumTexUnits getNumTexUnits = nullptr;
            // Optional: only selects the emissive (*_lit) FixedFunc twin.
            // Unresolved reads as lighting off, the historical programs.
            FnPassGetLightingEnabled getLightingEnabled = nullptr;
            FnResourceGetName getResourceName = nullptr;

            bool CanInspect() const
            {
                return getNumPasses != nullptr && getPass != nullptr &&
                       hasVertexProgram != nullptr &&
                       hasFragmentProgram != nullptr &&
                       getVertexProgramName != nullptr &&
                       getFragmentProgramName != nullptr;
            }
        };

        const OgreCompatPassApi& CompatPassApi()
        {
            static const OgreCompatPassApi api = [] {
                OgreCompatPassApi resolved;
                resolved.getNumPasses =
                    ResolveOgreExport<FnTechniqueGetNumPasses>(
                        "?getNumPasses@Technique@Ogre@@QBEGXZ");
                resolved.getPass =
                    ResolveOgreExport<FnTechniqueGetPass>(
                        "?getPass@Technique@Ogre@@QAEPAVPass@2@G@Z");
                resolved.hasVertexProgram =
                    ResolveOgreExport<FnPassHasVertexProgram>(
                        "?hasVertexProgram@Pass@Ogre@@QBE_NXZ");
                resolved.hasFragmentProgram =
                    ResolveOgreExport<FnPassHasFragmentProgram>(
                        "?hasFragmentProgram@Pass@Ogre@@QBE_NXZ");
                resolved.getVertexProgramName =
                    ResolveOgreExport<FnPassGetVertexProgramName>(
                        "?getVertexProgramName@Pass@Ogre@@QBEABV?$basic_string@DU?"
                        "$char_traits@D@std@@V?$allocator@D@2@@std@@XZ");
                resolved.getFragmentProgramName =
                    ResolveOgreExport<FnPassGetFragmentProgramName>(
                        "?getFragmentProgramName@Pass@Ogre@@QBEABV?$basic_string@DU?"
                        "$char_traits@D@std@@V?$allocator@D@2@@std@@XZ");
                resolved.getNumTexUnits =
                    ResolveOgreExport<FnPassGetNumTexUnits>(
                        "?getNumTextureUnitStates@Pass@Ogre@@QBEGXZ");
                resolved.getLightingEnabled =
                    ResolveOgreExport<FnPassGetLightingEnabled>(
                        "?getLightingEnabled@Pass@Ogre@@QBE_NXZ");
                resolved.getResourceName =
                    ResolveOgreExport<FnResourceGetName>(
                        // "UBE", not "QBE": Resource::getName is VIRTUAL and
                        // decorates differently. The non-virtual spelling
                        // resolves to nothing, GetProcAddress returns null,
                        // and every material silently reports "<unknown>" --
                        // which is exactly what a live DX11 run showed for
                        // every material in the log. Calling the exported
                        // address directly stays correct because Material
                        // does not override getName.
                        "?getName@Resource@Ogre@@UBEABV?$basic_string@DU?"
                        "$char_traits@D@std@@V?$allocator@D@2@@std@@XZ");
                return resolved;
            }();
            return api;
        }

        struct OgreCompatMutationApi
        {
            FnMaterialCreateTechnique createTechnique = nullptr;
            FnMaterialRemoveTechnique removeTechnique = nullptr;
            FnMaterialNotifyNeedsRecompile notifyNeedsRecompile = nullptr;
            FnTechniqueAssign assignTechnique = nullptr;
            FnTechniqueSetSchemeName setSchemeName = nullptr;
            FnTechniqueSetLodIndex setLodIndex = nullptr;
            FnPassSetProgram setVertexProgram = nullptr;
            FnPassSetProgram setFragmentProgram = nullptr;
            FnResourceLoad loadResource = nullptr;

            bool CanInstantiate() const
            {
                return createTechnique != nullptr &&
                       assignTechnique != nullptr &&
                       setSchemeName != nullptr &&
                       setLodIndex != nullptr &&
                       setVertexProgram != nullptr &&
                       setFragmentProgram != nullptr &&
                       loadResource != nullptr;
            }
        };

        const OgreCompatMutationApi& CompatMutationApi()
        {
            static const OgreCompatMutationApi api = [] {
                OgreCompatMutationApi resolved;
                resolved.createTechnique =
                    ResolveOgreExport<FnMaterialCreateTechnique>(
                        "?createTechnique@Material@Ogre@@QAEPAVTechnique@2@XZ");
                resolved.removeTechnique =
                    ResolveOgreExport<FnMaterialRemoveTechnique>(
                        "?removeTechnique@Material@Ogre@@QAEXG@Z");
                resolved.notifyNeedsRecompile =
                    ResolveOgreExport<FnMaterialNotifyNeedsRecompile>(
                        "?_notifyNeedsRecompile@Material@Ogre@@QAEXXZ");
                resolved.assignTechnique =
                    ResolveOgreExport<FnTechniqueAssign>(
                        "??4Technique@Ogre@@QAEAAV01@ABV01@@Z");
                resolved.setSchemeName =
                    ResolveOgreExport<FnTechniqueSetSchemeName>(
                        "?setSchemeName@Technique@Ogre@@QAEXABV?$basic_string@DU?"
                        "$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
                resolved.setLodIndex =
                    ResolveOgreExport<FnTechniqueSetLodIndex>(
                        "?setLodIndex@Technique@Ogre@@QAEXG@Z");
                resolved.setVertexProgram =
                    ResolveOgreExport<FnPassSetProgram>(
                        "?setVertexProgram@Pass@Ogre@@QAEXABV?$basic_string@DU?"
                        "$char_traits@D@std@@V?$allocator@D@2@@std@@_N@Z");
                resolved.setFragmentProgram =
                    ResolveOgreExport<FnPassSetProgram>(
                        "?setFragmentProgram@Pass@Ogre@@QAEXABV?$basic_string@DU?"
                        "$char_traits@D@std@@V?$allocator@D@2@@std@@_N@Z");
                resolved.loadResource =
                    ResolveOgreExport<FnResourceLoad>(
                        "?load@Resource@Ogre@@UAEX_N@Z");
                return resolved;
            }();
            return api;
        }

        __declspec(noinline) static unsigned short GuardedGetNumPasses(
            FnTechniqueGetNumPasses fn, const void* technique)
        {
            __try
            {
                return (fn != nullptr && technique != nullptr) ? fn(technique) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }

        __declspec(noinline) static void* GuardedGetPass(
            FnTechniqueGetPass fn, void* technique, unsigned short index)
        {
            __try
            {
                return (fn != nullptr && technique != nullptr)
                    ? fn(technique, index)
                    : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        __declspec(noinline) static unsigned short GuardedGetNumTexUnits(
            FnPassGetNumTexUnits fn, const void* pass)
        {
            __try
            {
                return (fn != nullptr && pass != nullptr) ? fn(pass) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }

        __declspec(noinline) static bool GuardedGetLightingEnabled(
            FnPassGetLightingEnabled fn, const void* pass)
        {
            __try
            {
                return fn != nullptr && pass != nullptr && fn(pass);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        __declspec(noinline) static bool GuardedHasProgram(
            bool isVertex, const void* pass, bool fallback)
        {
            __try
            {
                const OgreCompatPassApi& api = CompatPassApi();
                if (pass == nullptr)
                {
                    return false;
                }
                if (isVertex)
                {
                    return (api.hasVertexProgram != nullptr)
                        ? api.hasVertexProgram(pass)
                        : fallback;
                }
                return (api.hasFragmentProgram != nullptr)
                    ? api.hasFragmentProgram(pass)
                    : fallback;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return fallback;
            }
        }

        __declspec(noinline) static bool GuardedCopyProgramName(
            bool isVertex, const void* pass, std::string* out)
        {
            __try
            {
                const OgreCompatPassApi& api = CompatPassApi();
                if (pass == nullptr || out == nullptr)
                {
                    return false;
                }
                if (isVertex && api.getVertexProgramName != nullptr)
                {
                    *out = api.getVertexProgramName(pass);
                    return true;
                }
                if (!isVertex && api.getFragmentProgramName != nullptr)
                {
                    *out = api.getFragmentProgramName(pass);
                    return true;
                }
                return false;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        __declspec(noinline) static bool GuardedCopyResourceName(
            const void* material, std::string* out)
        {
            __try
            {
                const OgreCompatPassApi& api = CompatPassApi();
                if (material == nullptr || out == nullptr ||
                    api.getResourceName == nullptr)
                {
                    return false;
                }
                *out = api.getResourceName(material);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Compares without copying, so the per-draw negative-cache check below
        // allocates nothing.
        __declspec(noinline) static bool GuardedResourceNameEquals(
            const void* material, const std::string& expected, bool* outEqual)
        {
            __try
            {
                const OgreCompatPassApi& api = CompatPassApi();
                if (material == nullptr || outEqual == nullptr ||
                    api.getResourceName == nullptr)
                {
                    return false;
                }
                *outEqual = (api.getResourceName(material) == expected);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        struct CompatProbeState
        {
            std::mutex lock;
            std::unordered_set<std::string> loggedLines;
            std::unordered_set<std::string> cacheKeys;
            std::atomic<uint64_t> nativeSupported { 0 };
            std::atomic<uint64_t> familyRemaps { 0 };
            std::atomic<uint64_t> fixedFunc { 0 };
            std::atomic<uint64_t> aggressive { 0 };
            std::atomic<uint64_t> unsupported { 0 };
            std::atomic<uint64_t> skipped { 0 };
            std::atomic<bool> apiWarned { false };
            std::atomic<bool> resourcesWarned { false };
        };

        CompatProbeState& ProbeState()
        {
            static CompatProbeState state;
            return state;
        }

        void LogCompatOnce(const std::string& line, LogLevel level)
        {
            CompatProbeState& state = ProbeState();
            {
                std::lock_guard<std::mutex> guard(state.lock);
                if (!state.loggedLines.insert(line).second)
                {
                    return;
                }
            }
            LogShimA(level, kLogTag, "%s", line.c_str());
        }

        bool NoteCompatCacheKey(const std::string& key)
        {
            CompatProbeState& state = ProbeState();
            std::lock_guard<std::mutex> guard(state.lock);
            if (state.cacheKeys.find(key) != state.cacheKeys.end())
            {
                return true;
            }
            state.cacheKeys.insert(key);
            return false;
        }

        // The keys name a material, not the object. A reparse of the mod group
        // makes new Material objects that need their technique again (#1852).
        void ForgetCompatCacheKeys()
        {
            CompatProbeState& state = ProbeState();
            std::lock_guard<std::mutex> guard(state.lock);
            state.cacheKeys.clear();
        }

        Dx11Compat::CompatConfig CurrentCompatConfig()
        {
            Dx11Compat::CompatConfig config;
            config.compatEnabled =
                s_dx11CompatEnabled.load(std::memory_order_acquire);
            config.guardEnabled =
                s_dx11GuardEnabled.load(std::memory_order_acquire);
            config.aggressiveEnabled =
                s_dx11AggressiveEnabled.load(std::memory_order_acquire);
            return config;
        }

        // ---- texture-stage combine state -----------------------------------
        //
        // Pass::getTextureUnitState(unsigned short) and TextureUnitState's
        // getColourBlendMode / getAlphaBlendMode / getTextureCoordSet, all
        // exported by the shipped OgreMain.dll (1.10). Proven against that
        // binary (2026-09-26): the getters are `lea eax,[ecx+0x38]`,
        // `lea eax,[ecx+0x7C]` and `mov eax,[ecx+0x18]`, and
        // setColourOperationEx stores operation/source1/source2 at
        // +0x3C/+0x40/+0x44 -- i.e. LayerBlendModeEx +4/+8/+12, behind
        // blendType at +0 (OgreBlendMode.h). blendType doubles as a layout
        // canary (0 colour, 1 alpha): a mismatch leaves the stage unknown,
        // and an unknown stage is never supported.
        using FnPassGetTextureUnitState =
            void* (__thiscall*)(void*, unsigned short);
        using FnTusGetBlendMode = const void* (__thiscall*)(const void*);
        using FnTusGetTextureCoordSet = unsigned int(__thiscall*)(const void*);

        struct OgreTextureStageApi
        {
            FnPassGetTextureUnitState getTextureUnitState = nullptr;
            FnTusGetBlendMode getColourBlendMode = nullptr;
            FnTusGetBlendMode getAlphaBlendMode = nullptr;
            FnTusGetTextureCoordSet getTextureCoordSet = nullptr;

            bool Valid() const
            {
                return getTextureUnitState != nullptr &&
                       getColourBlendMode != nullptr &&
                       getAlphaBlendMode != nullptr &&
                       getTextureCoordSet != nullptr;
            }
        };

        const OgreTextureStageApi& TextureStageApi()
        {
            static const OgreTextureStageApi api = [] {
                OgreTextureStageApi resolved;
                resolved.getTextureUnitState =
                    ResolveOgreExport<FnPassGetTextureUnitState>(
                        "?getTextureUnitState@Pass@Ogre@@QAEPAVTextureUnitState@2@G@Z");
                resolved.getColourBlendMode = ResolveOgreExport<FnTusGetBlendMode>(
                    "?getColourBlendMode@TextureUnitState@Ogre@@QBEABVLayerBlendModeEx@2@XZ");
                resolved.getAlphaBlendMode = ResolveOgreExport<FnTusGetBlendMode>(
                    "?getAlphaBlendMode@TextureUnitState@Ogre@@QBEABVLayerBlendModeEx@2@XZ");
                resolved.getTextureCoordSet =
                    ResolveOgreExport<FnTusGetTextureCoordSet>(
                        "?getTextureCoordSet@TextureUnitState@Ogre@@QBEIXZ");
                return resolved;
            }();
            return api;
        }

        __declspec(noinline) static bool GuardedReadTextureStage(
            const OgreTextureStageApi* api, void* pass, unsigned short index,
            Dx11Compat::TextureStageDesc* out)
        {
            __try
            {
                if (api == nullptr || pass == nullptr || out == nullptr)
                {
                    return false;
                }
                const void* tus = api->getTextureUnitState(pass, index);
                if (tus == nullptr)
                {
                    return false;
                }
                const int* colour =
                    static_cast<const int*>(api->getColourBlendMode(tus));
                const int* alpha =
                    static_cast<const int*>(api->getAlphaBlendMode(tus));
                if (colour == nullptr || alpha == nullptr ||
                    colour[0] != 0 /* LBT_COLOUR */ ||
                    alpha[0] != 1 /* LBT_ALPHA */)
                {
                    return false;
                }
                out->colourOp = colour[1];
                out->colourSrc1 = colour[2];
                out->colourSrc2 = colour[3];
                out->alphaOp = alpha[1];
                out->alphaSrc1 = alpha[2];
                out->alphaSrc2 = alpha[3];
                out->texCoordSet = api->getTextureCoordSet(tus);
                out->known = true;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool PassIsShaderless(void* pass)
        {
            return !GuardedHasProgram(true, pass, true) &&
                   !GuardedHasProgram(false, pass, true);
        }

        // Would declining leave Ogre with only shaderless draws? Ogre falls
        // back to some supported technique of the material (or, with none,
        // to BaseWhite, which is fixed function too). If every supported
        // technique still has a pass with neither program, any fallback
        // throws on D3D11. Unreadable state answers "no", which keeps the
        // historical decline.
        bool MaterialFallbackIsShaderless(void* material)
        {
            const OgreTechniqueApi& techApi = TechniqueApi();
            const OgreCompatPassApi& inspect = CompatPassApi();
            if (material == nullptr || !techApi.Valid() || !inspect.CanInspect())
            {
                return false;
            }
            const unsigned short count = techApi.getNumTechniques(material);
            for (unsigned short t = 0; t < count; ++t)
            {
                void* technique = techApi.getTechnique(material, t);
                if (technique == nullptr || !techApi.isSupported(technique))
                {
                    continue;
                }
                const unsigned short passes =
                    GuardedGetNumPasses(inspect.getNumPasses, technique);
                bool anyShaderless = passes == 0;
                for (unsigned short p = 0; p < passes && !anyShaderless; ++p)
                {
                    void* pass = GuardedGetPass(inspect.getPass, technique, p);
                    anyShaderless = pass == nullptr || PassIsShaderless(pass);
                }
                if (!anyShaderless)
                {
                    // A programmable fallback exists; declining is safe.
                    return false;
                }
            }
            return true;
        }

        // Best-effort legacy description for one pass of the source
        // technique. Single-texture passes keep assuming the overwhelmingly
        // common modulate combine (colorOp0), so existing content keeps its
        // path. Every stage's real combine state is read into desc.stages,
        // which the pure policy checks against the bounded two-unit set and
        // the suppress log reports; wider passes stay unsupported.
        // outPassRead (optional) reports whether the pass itself was read; an
        // unread pass describes as an untextured fixed-function default.
        Dx11Compat::LegacyPassDesc DescribePass(void* technique,
                                                unsigned short passIndex,
                                                bool* outPassRead = nullptr)
        {
            Dx11Compat::LegacyPassDesc desc;
            if (outPassRead != nullptr)
            {
                *outPassRead = false;
            }
            if (technique == nullptr || !CompatPassApi().CanInspect())
            {
                return desc;
            }
            desc.passCount = static_cast<int>(
                GuardedGetNumPasses(CompatPassApi().getNumPasses, technique));
            void* pass =
                GuardedGetPass(CompatPassApi().getPass, technique, passIndex);
            if (pass == nullptr)
            {
                return desc;
            }
            if (outPassRead != nullptr)
            {
                *outPassRead = true;
            }
            desc.hasVertexRef = GuardedHasProgram(true, pass, false);
            desc.hasFragmentRef = GuardedHasProgram(false, pass, false);
            if (desc.hasVertexRef)
            {
                std::string vs;
                if (GuardedCopyProgramName(true, pass, &vs))
                {
                    desc.vertexProgram = vs;
                }
            }
            if (desc.hasFragmentRef)
            {
                std::string ps;
                if (GuardedCopyProgramName(false, pass, &ps))
                {
                    desc.fragmentProgram = ps;
                }
            }
            // Targets are not resolved through this narrow surface (that
            // needs GpuProgram dereference); names alone drive the family
            // table, and any technique that reaches this probe is already
            // known-unsupported on DX11. Leave targets empty so
            // ClassifyLegacyPass treats referenced programs as legacy.
            desc.textureUnits = static_cast<int>(
                GuardedGetNumTexUnits(CompatPassApi().getNumTexUnits, pass));
            // Fixed function adds the pass emissive only with lighting on;
            // the policy picks the matching FixedFunc fragment twin.
            desc.lightingEnabled = GuardedGetLightingEnabled(
                CompatPassApi().getLightingEnabled, pass);
            if (desc.textureUnits == 1)
            {
                desc.colorOp0 = "modulate";
            }
            const OgreTextureStageApi& stageApi = TextureStageApi();
            if (stageApi.Valid() && desc.textureUnits > 0 && desc.textureUnits <= 8)
            {
                for (unsigned short i = 0;
                     i < static_cast<unsigned short>(desc.textureUnits); ++i)
                {
                    Dx11Compat::TextureStageDesc stage;
                    GuardedReadTextureStage(&stageApi, pass, i, &stage);
                    desc.stages.push_back(stage);
                }
            }
            // A one-unit pass takes its colour_op (add/replace) from the
            // stage; an unread or unsupported stage keeps modulate.
            if (desc.textureUnits == 1 && desc.stages.size() == 1)
            {
                desc.colorOp0 = Dx11Compat::OneUnitColorOp(desc.stages[0]);
            }
            return desc;
        }

        Dx11Compat::LegacyPassDesc DescribeFirstPass(void* technique)
        {
            return DescribePass(technique, 0);
        }

        // One desc per pass for the multi-pass policy. False when any pass
        // could not be read: an unread pass must never be mistaken for an
        // untextured fixed-function one.
        bool DescribeAllPasses(void* technique,
                               unsigned short passCount,
                               bool fallbackShaderless,
                               std::vector<Dx11Compat::LegacyPassDesc>& out)
        {
            out.clear();
            out.reserve(passCount);
            for (unsigned short p = 0; p < passCount; ++p)
            {
                bool read = false;
                out.push_back(DescribePass(technique, p, &read));
                if (!read)
                {
                    out.clear();
                    return false;
                }
                out.back().fallbackShaderless = fallbackShaderless;
            }
            return true;
        }

        void RestoreMaterialAfterCompatFailure(void* material,
                                               unsigned short createdIndex)
        {
            const OgreCompatMutationApi& mutate = CompatMutationApi();
            try
            {
                if (mutate.removeTechnique != nullptr)
                {
                    mutate.removeTechnique(material, createdIndex);
                }
                if (mutate.notifyNeedsRecompile != nullptr)
                {
                    mutate.notifyNeedsRecompile(material);
                }
                if (mutate.loadResource != nullptr)
                {
                    mutate.loadResource(material, false);
                }
            }
            catch (...)
            {
                // The compatibility path is best-effort. Never allow cleanup
                // of a failed generated technique to escape into Ogre's render
                // loop; the caller will fail closed to the stock fallback.
            }
        }

        // Released Ogre SharedPtr<GpuProgramParameters> ABI, as used by
        // menu_theme.cpp: {rep, info}, use count at info+0x14.
        struct OgreSharedParams
        {
            void* rep = nullptr;
            void* info = nullptr;
        };
        static_assert(sizeof(OgreSharedParams) == 8,
                      "released Ogre SharedPtr ABI");
        using FnPassGetParams =
            OgreSharedParams* (__thiscall*)(const void*, OgreSharedParams*);
        using FnPassSetParams = void(__thiscall*)(void*, OgreSharedParams);
        using FnOgreFree = void(__cdecl*)(void*);
        using FnSharedInfoDtor = void(__thiscall*)(void*, unsigned);

        struct OgreCompatParamsApi
        {
            FnPassGetParams getVertexParams = nullptr;
            FnPassGetParams getFragmentParams = nullptr;
            FnPassSetParams setVertexParams = nullptr;
            FnPassSetParams setFragmentParams = nullptr;
            FnOgreFree free = nullptr;

            bool Valid() const
            {
                return getVertexParams != nullptr &&
                       getFragmentParams != nullptr &&
                       setVertexParams != nullptr &&
                       setFragmentParams != nullptr && free != nullptr;
            }
        };

        const OgreCompatParamsApi& CompatParamsApi()
        {
            static const OgreCompatParamsApi api = [] {
                OgreCompatParamsApi resolved;
                resolved.getVertexParams = ResolveOgreExport<FnPassGetParams>(
                    "?getVertexProgramParameters@Pass@Ogre@@QBE?AV?$SharedPtr@"
                    "VGpuProgramParameters@Ogre@@@2@XZ");
                resolved.getFragmentParams = ResolveOgreExport<FnPassGetParams>(
                    "?getFragmentProgramParameters@Pass@Ogre@@QBE?AV?$SharedPtr@"
                    "VGpuProgramParameters@Ogre@@@2@XZ");
                resolved.setVertexParams = ResolveOgreExport<FnPassSetParams>(
                    "?setVertexProgramParameters@Pass@Ogre@@QAEXV?$SharedPtr@"
                    "VGpuProgramParameters@Ogre@@@2@@Z");
                resolved.setFragmentParams = ResolveOgreExport<FnPassSetParams>(
                    "?setFragmentProgramParameters@Pass@Ogre@@QAEXV?$SharedPtr@"
                    "VGpuProgramParameters@Ogre@@@2@@Z");
                resolved.free = ResolveOgreExport<FnOgreFree>(
                    "?deallocateBytes@StdAllocPolicy@Ogre@@SAXPAX@Z");
                return resolved;
            }();
            return api;
        }

        volatile LONG* SharedParamsCount(const OgreSharedParams& p)
        {
            return reinterpret_cast<volatile LONG*>(
                static_cast<unsigned char*>(p.info) + 0x14);
        }

        void RetainSharedParams(const OgreSharedParams& p)
        {
            if (p.rep != nullptr && p.info != nullptr)
            {
                InterlockedIncrement(SharedParamsCount(p));
            }
        }

        void ReleaseSharedParams(OgreSharedParams& p)
        {
            if (p.rep != nullptr && p.info != nullptr &&
                InterlockedDecrement(SharedParamsCount(p)) == 0)
            {
                reinterpret_cast<FnSharedInfoDtor>(
                    (*static_cast<void***>(p.info))[0])(p.info, 0);
                CompatParamsApi().free(p.info);
            }
            p = {};
        }

        using FnParamsFindConstant =
            const std::uint32_t*(__thiscall*)(const void*, const std::string&, bool);
        using FnParamsFindAuto =
            const void*(__thiscall*)(const void*, const std::string&);
        using FnParamsClearAuto = void(__thiscall*)(void*, const std::string&);
        using FnParamsFloats = const float*(__thiscall*)(const void*, std::size_t);
        using FnParamsWrite =
            void(__thiscall*)(void*, std::size_t, const float*, std::size_t);

        struct OgreFogParamApi
        {
            FnParamsFindConstant find = nullptr;
            FnParamsFindAuto findAuto = nullptr;
            FnParamsClearAuto clearAuto = nullptr;
            FnParamsFloats floats = nullptr;
            FnParamsWrite write = nullptr;

            bool Valid() const
            {
                return find != nullptr && findAuto != nullptr &&
                       clearAuto != nullptr && floats != nullptr &&
                       write != nullptr;
            }
        };

        const OgreFogParamApi& FogParamApi()
        {
            static const OgreFogParamApi api = [] {
                OgreFogParamApi resolved;
                resolved.find = ResolveOgreExport<FnParamsFindConstant>(
                    "?_findNamedConstantDefinition@GpuProgramParameters@Ogre@@"
                    "QBEPBUGpuConstantDefinition@2@ABV?$basic_string@DU?"
                    "$char_traits@D@std@@V?$allocator@D@2@@std@@_N@Z");
                resolved.findAuto = ResolveOgreExport<FnParamsFindAuto>(
                    "?findAutoConstantEntry@GpuProgramParameters@Ogre@@"
                    "QBEPBVAutoConstantEntry@12@ABV?$basic_string@DU?"
                    "$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
                resolved.clearAuto = ResolveOgreExport<FnParamsClearAuto>(
                    "?clearNamedAutoConstant@GpuProgramParameters@Ogre@@"
                    "QAEXABV?$basic_string@DU?$char_traits@D@std@@V?"
                    "$allocator@D@2@@std@@@Z");
                resolved.floats = ResolveOgreExport<FnParamsFloats>(
                    "?getFloatPointer@GpuProgramParameters@Ogre@@QBEPBMI@Z");
                resolved.write = ResolveOgreExport<FnParamsWrite>(
                    "?_writeRawConstants@GpuProgramParameters@Ogre@@QAEXIPBMI@Z");
                return resolved;
            }();
            return api;
        }

        // GpuConstantDefinition: type, physical index, logical index, element
        // size, array size. Types 1-4 are float1-float4.
        bool IsFogColourConstant(const std::uint32_t* def)
        {
            return def != nullptr && def[0] >= 1 && def[0] <= 4 &&
                   def[3] * def[4] >= 3;
        }

        // setFragmentProgram(..., resetParams=true) installs the replacement
        // program's defaults, where fogColour is the scene fog colour. A
        // material that sets fogColour itself loses it: additive sprites use
        // black so fog fades them out, and with the scene colour the whole
        // quad shows as a flat square. Read the value before the swap...
        bool ReadFogColourOverride(void* pass, float (&rgb)[3])
        {
            const OgreCompatParamsApi& params = CompatParamsApi();
            const OgreFogParamApi& fog = FogParamApi();
            if (!params.Valid() || !fog.Valid() ||
                !CompatPassApi().hasFragmentProgram(pass))
            {
                return false;
            }
            static const std::string kFogColour = "fogColour";
            OgreSharedParams shared;
            bool found = false;
            try
            {
                params.getFragmentParams(pass, &shared);
                if (shared.rep != nullptr)
                {
                    const std::uint32_t* def =
                        fog.find(shared.rep, kFogColour, false);
                    // An auto entry is the program default, not an override.
                    if (IsFogColourConstant(def) &&
                        fog.findAuto(shared.rep, kFogColour) == nullptr)
                    {
                        const float* value = fog.floats(shared.rep, def[1]);
                        std::copy(value, value + 3, rgb);
                        found = true;
                    }
                }
            }
            catch (...)
            {
                found = false;
            }
            ReleaseSharedParams(shared);
            return found;
        }

        // ...and put it back on the replacement's parameters. Best-effort: on
        // failure the pass keeps the scene fog colour, as before.
        void WriteFogColourOverride(void* pass, const float (&rgb)[3])
        {
            static const std::string kFogColour = "fogColour";
            const OgreFogParamApi& fog = FogParamApi();
            OgreSharedParams shared;
            try
            {
                CompatParamsApi().getFragmentParams(pass, &shared);
                if (shared.rep != nullptr)
                {
                    const std::uint32_t* def =
                        fog.find(shared.rep, kFogColour, false);
                    if (IsFogColourConstant(def))
                    {
                        // The auto entry would overwrite the value per draw.
                        fog.clearAuto(shared.rep, kFogColour);
                        fog.write(shared.rep, def[1], rgb, 3);
                    }
                }
            }
            catch (...)
            {
            }
            ReleaseSharedParams(shared);
        }

        // What the in-place retarget changes on one pass, captured before the
        // first mutation so a failure can put every pass back as it was.
        struct PassProgramSnapshot
        {
            void* pass = nullptr;
            bool hadVertex = false;
            bool hadFragment = false;
            std::string vertexName;
            std::string fragmentName;
            OgreSharedParams vertexParams;
            OgreSharedParams fragmentParams;
        };

        // Fills one snapshot per pass. False (with nothing mutated) when a
        // pass is missing; the caller then declines and leaves the clone stock.
        bool SnapshotPassPrograms(void* technique,
                                  unsigned short passCount,
                                  std::vector<PassProgramSnapshot>& out)
        {
            const OgreCompatPassApi& inspect = CompatPassApi();
            const OgreCompatParamsApi& params = CompatParamsApi();
            out.reserve(passCount);
            for (unsigned short p = 0; p < passCount; ++p)
            {
                void* pass = GuardedGetPass(inspect.getPass, technique, p);
                if (pass == nullptr)
                {
                    return false;
                }
                // Own the entry in `out` before taking any reference, so the
                // caller's release covers a throw partway through.
                out.emplace_back();
                PassProgramSnapshot& snap = out.back();
                snap.pass = pass;
                snap.hadVertex = inspect.hasVertexProgram(snap.pass);
                snap.hadFragment = inspect.hasFragmentProgram(snap.pass);
                // get*ProgramParameters throws without a program, so only
                // ask a pass that has one.
                if (snap.hadVertex)
                {
                    snap.vertexName = inspect.getVertexProgramName(snap.pass);
                    params.getVertexParams(snap.pass, &snap.vertexParams);
                }
                if (snap.hadFragment)
                {
                    snap.fragmentName = inspect.getFragmentProgramName(snap.pass);
                    params.getFragmentParams(snap.pass, &snap.fragmentParams);
                }
            }
            return true;
        }

        // Puts every snapshotted pass back: the old program name (empty removes
        // the usage the retarget added) and the old parameter object, then
        // recompiles the material. Best-effort, never throws.
        void RestorePassPrograms(void* material,
                                 std::vector<PassProgramSnapshot>& snapshots)
        {
            const OgreCompatMutationApi& mutate = CompatMutationApi();
            const OgreCompatParamsApi& params = CompatParamsApi();
            for (PassProgramSnapshot& snap : snapshots)
            {
                try
                {
                    mutate.setVertexProgram(snap.pass, snap.vertexName, true);
                    if (snap.hadVertex && snap.vertexParams.rep != nullptr)
                    {
                        // The setter consumes a by-value SharedPtr; give it
                        // its own reference and keep ours for the release.
                        RetainSharedParams(snap.vertexParams);
                        params.setVertexParams(snap.pass, snap.vertexParams);
                    }
                }
                catch (...)
                {
                }
                // Separate block: a vertex-stage throw must not leave the
                // fragment stage retargeted.
                try
                {
                    mutate.setFragmentProgram(snap.pass, snap.fragmentName, true);
                    if (snap.hadFragment && snap.fragmentParams.rep != nullptr)
                    {
                        RetainSharedParams(snap.fragmentParams);
                        params.setFragmentParams(snap.pass, snap.fragmentParams);
                    }
                }
                catch (...)
                {
                }
            }
            try
            {
                if (mutate.notifyNeedsRecompile != nullptr)
                {
                    mutate.notifyNeedsRecompile(material);
                }
                mutate.loadResource(material, false);
            }
            catch (...)
            {
            }
        }

        void ReleasePassSnapshots(std::vector<PassProgramSnapshot>& snapshots)
        {
            for (PassProgramSnapshot& snap : snapshots)
            {
                ReleaseSharedParams(snap.vertexParams);
                ReleaseSharedParams(snap.fragmentParams);
            }
            snapshots.clear();
        }

        // ---- OpenShim-owned Enhanced resource bootstrap ---------------------
        //
        // OpenShim ships the Enhanced payload but nothing ever registered it
        // with Ogre: bz_resources.cfg names only ./BZ_ASSETS and
        // ./BZ_ASSETS_CORE, so on an install without Campaign Reimagined the
        // OSE_* .program declarations sit on disk unparsed and every OSE_*
        // name is absent at runtime. A live DX11 run proved it -- all 81
        // synthesis attempts declined with reason=program-absent while all 26
        // payload files were present on disk. CR's own resource config is
        // what pulled the directory in, which is precisely the dependency
        // Docs/ENHANCED_RENDERER_MATERIAL_OWNERSHIP.md forbids.
        //
        // The directory is never hardcoded. Assets::ProbeEnhancedResourcesAt
        // already searches the game-root developer deployment, addon/, mods/,
        // packaged_mods/ and Steam Workshop content and returns whichever one
        // validated; this registers exactly that.
        //
        // The group is private on purpose. The game clears and re-initialises
        // "Modable" on every mod staging cycle (see
        // reverse_engineering/notes/standalone_enhanced_resource_bootstrap_20260825.md
        // section 2.2), which would drop OpenShim's payload mid-session.

        namespace Boot = EnhancedBootstrap;

        // Defined with the synthesis refusal policy below; the
        // bootstrap needs it to verify the payload really parsed.
        bool GuardedProgramExists(const std::string* name);

        using FnRgmGetSingletonPtr = void* (*)();
        using FnRgmGroupExists = bool(__thiscall*)(void*, const std::string&);
        using FnRgmCreateGroup =
            void(__thiscall*)(void*, const std::string&, bool);
        using FnRgmAddLocation = void(__thiscall*)(void*, const std::string&,
                                                   const std::string&,
                                                   const std::string&, bool,
                                                   bool);
        using FnRgmInitialiseGroup =
            void(__thiscall*)(void*, const std::string&);

        struct OgreResourceGroupApi
        {
            FnRgmGetSingletonPtr getSingleton = nullptr;
            FnRgmGroupExists groupExists = nullptr;
            FnRgmCreateGroup createGroup = nullptr;
            FnRgmAddLocation addLocation = nullptr;
            FnRgmInitialiseGroup initialiseGroup = nullptr;

            bool Valid() const
            {
                return getSingleton != nullptr && groupExists != nullptr &&
                       createGroup != nullptr && addLocation != nullptr &&
                       initialiseGroup != nullptr;
            }
        };

        // Same export names bzr_hooks.cpp already uses for the chunk payload
        // roots; this deliberately reuses that proven surface rather than
        // introducing a second ABI wrapper for the same manager.
        const OgreResourceGroupApi& ResourceGroupApi()
        {
            static const OgreResourceGroupApi api = [] {
                OgreResourceGroupApi resolved;
                resolved.getSingleton =
                    ResolveOgreExport<FnRgmGetSingletonPtr>(
                        "?getSingletonPtr@ResourceGroupManager@Ogre@@SAPAV12@XZ");
                resolved.groupExists = ResolveOgreExport<FnRgmGroupExists>(
                    "?resourceGroupExists@ResourceGroupManager@Ogre@@QAE_NABV?$"
                    "basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
                resolved.createGroup = ResolveOgreExport<FnRgmCreateGroup>(
                    "?createResourceGroup@ResourceGroupManager@Ogre@@QAEXABV?$"
                    "basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@_N@Z");
                resolved.addLocation = ResolveOgreExport<FnRgmAddLocation>(
                    "?addResourceLocation@ResourceGroupManager@Ogre@@QAEXABV?$"
                    "basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@00_N1@Z");
                resolved.initialiseGroup =
                    ResolveOgreExport<FnRgmInitialiseGroup>(
                        "?initialiseResourceGroup@ResourceGroupManager@Ogre@@QAEXABV?$"
                        "basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
                return resolved;
            }();
            return api;
        }

        std::atomic<int> s_enhancedBootstrapState {
            static_cast<int>(Boot::BootstrapState::NotAttempted) };

        bool RegisterEnhancedResourceGroup(const std::string& resourceDir,
                                           std::string& outDetail)
        {
            const OgreResourceGroupApi& api = ResourceGroupApi();
            void* manager = api.getSingleton();
            if (manager == nullptr)
            {
                outDetail = "ResourceGroupManager singleton not up yet";
                return false;
            }
            const std::string group = Boot::ResourceGroupName();
            const std::string type = Boot::ResourceLocationType();
            try
            {
                if (!api.groupExists(manager, group))
                {
                    api.createGroup(manager, group, false);
                }
                // recursive=true so the payload's subdirectories are indexed;
                // readOnly=true because OpenShim never writes into it.
                api.addLocation(manager, resourceDir, type, group, true, true);
                api.initialiseGroup(manager, group);
                return true;
            }
            catch (...)
            {
                outDetail = "exception while registering the resource location";
                return false;
            }
        }

        // Idempotent. Runs at most once per process: a failure is as final as
        // a success, so nothing here can repeat per draw or per material.
        Boot::BootstrapState EnsureEnhancedResourceGroup()
        {
            int expected = static_cast<int>(Boot::BootstrapState::NotAttempted);
            if (!s_enhancedBootstrapState.compare_exchange_strong(
                    expected,
                    static_cast<int>(Boot::BootstrapState::Attempting),
                    std::memory_order_acq_rel,
                    std::memory_order_acquire))
            {
                return static_cast<Boot::BootstrapState>(expected);
            }

            Boot::BootstrapObservations obs;
            std::string detail;
            std::string resolvedDir;

            const std::filesystem::path gameDir = GetMainModuleDirectory();
            if (gameDir.empty())
            {
                detail = "main module directory unknown";
            }
            else
            {
                std::string problem;
                std::filesystem::path resourceDir;
                if (Assets::ProbeEnhancedResourcesAt(gameDir, problem,
                                                     &resourceDir) &&
                    !resourceDir.empty())
                {
                    obs.probeResolvedDirectory = true;
                    resolvedDir = resourceDir.string();
                }
                else
                {
                    detail = problem.empty() ? "no OpenShim asset package found"
                                             : problem;
                }
            }

            if (obs.probeResolvedDirectory)
            {
                obs.ogreApiResolved = ResourceGroupApi().Valid();
                if (!obs.ogreApiResolved)
                {
                    detail = "ResourceGroupManager exports unavailable";
                }
                else
                {
                    obs.groupRegistered =
                        RegisterEnhancedResourceGroup(resolvedDir, detail);
                }
            }

            if (obs.groupRegistered)
            {
                // Creating and initialising a group succeeds just as happily
                // for an empty or wrong directory, so prove one real program
                // is actually there before claiming the capability.
                const std::string canonical = Boot::CanonicalProbeProgram();
                obs.canonicalProgramResolved = GuardedProgramExists(&canonical);
                if (!obs.canonicalProgramResolved)
                {
                    detail = "payload parsed no OSE programs";
                }
            }

            const Boot::BootstrapState decided = Boot::DecideBootstrapState(obs);
            s_enhancedBootstrapState.store(static_cast<int>(decided),
                                           std::memory_order_release);
            if (decided == Boot::BootstrapState::Ready)
            {
                LogShimA(LogLevel::Info, kLogTag, "%s",
                         Boot::FormatBootstrapReadyLog(resolvedDir).c_str());
            }
            else
            {
                // One concise diagnostic; the dependent path stays disabled and
                // the game continues normally.
                LogShimA(LogLevel::Warn, kLogTag, "%s",
                         Boot::FormatBootstrapFailedLog(obs, detail).c_str());
            }
            return decided;
        }

        FnRgmInitialiseGroup s_originalInitialiseGroup = nullptr;

        void __fastcall InitialiseResourceGroupHook(void* manager, void*,
                                                   const std::string& group)
        {
            // CR's program wrappers compile while Modable is parsed. Waiting
            // for a later viewport scheme change leaves their HLSL sources
            // unavailable and can flood the lobby with shaderless DX11 draws.
            // This callback runs on Ogre's caller thread, outside loader lock.
            // Our own group uses the DLL export directly, so it cannot recurse
            // through the executable's import slot.
            if (group == "Modable")
            {
                // Before the parse: two enabled mods can declare the same
                // material name, and the exception ends the game at startup.
                BZROpenShim::InstallOgreMaterialCollisionGuardBeforeModableParse();
                ForgetCompatCacheKeys();
                EnsureEnhancedResourceGroup();
                ReplayMissedViewportSchemes();
            }
            s_originalInitialiseGroup(manager, group);
            // Materials in this group are now parsed; a reparse restores the
            // stock scope program, so re-apply the HDR decode rebind here.
            Dx11HdrScopeDecodeAfterResourceGroup(group);
        }

        void InstallResourceGroupBootstrap()
        {
            // Already installed once (DllMain); later hooks such as ui_performance_hooks
            // chain over the slot, so re-checking its identity would warn falsely.
            if (s_originalInitialiseGroup)
                return;
            constexpr const char* name =
                "?initialiseResourceGroup@ResourceGroupManager@Ogre@@QAEXABV?$"
                "basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z";
            const uintptr_t slot = Hooks::FindMainImageImportSlot("OgreMain.dll", name);
            const FnRgmInitialiseGroup original =
                ResolveOgreExport<FnRgmInitialiseGroup>(name);
            if (!slot || !original ||
                *reinterpret_cast<FnRgmInitialiseGroup*>(slot) != original)
            {
                LogShimA(LogLevel::Warn, kLogTag,
                         "resource bootstrap import identity unavailable; viewport bootstrap retained");
                return;
            }
            // Set before the swap: the hook calls through it once the slot is live.
            s_originalInitialiseGroup = original;
            const IatPatch::SwapResult swap = IatPatch::SwapSlot(
                reinterpret_cast<void**>(slot),
                reinterpret_cast<void*>(original),
                reinterpret_cast<void*>(&InitialiseResourceGroupHook));
            const bool installed = swap == IatPatch::SwapResult::Swapped;
            if (!installed)
                s_originalInitialiseGroup = nullptr;  // not installed; let a later call retry
            LogShimA(installed ? LogLevel::Info : LogLevel::Warn,
                     kLogTag, "resource bootstrap before Modable parsing %s",
                     installed ? "installed"
                     : swap == IatPatch::SwapResult::Changed ? "skipped (import changed)"
                                                             : "skipped (import slot not writable)");
        }

        bool EnhancedResourcesAvailable()
        {
            return Boot::IsEnhancedCapabilityAvailable(
                static_cast<Boot::BootstrapState>(
                    s_enhancedBootstrapState.load(std::memory_order_acquire)));
        }

        // ---- synthesis refusal policy and diagnostics ----------------------

        // Sentinel for a material whose Resource::getName could not be read.
        // Not cosmetic: on the live DX11 run the one material that took the
        // process down logged exactly this, and a pointer whose name cannot be
        // read is a pointer that must not be mutated.
        constexpr const char* kUnknownMaterial = "<unknown>";

        // How far a synthesis attempt got. A single opaque "failed" line hid
        // the real cause for several live runs; naming the last completed
        // mutation step is what identified it.
        enum SynthStage : int
        {
            kStageEntry = 0,
            kStageRetargetInPlace,
            kStageCreated,
            kStageAssigned,
            kStageSchemed,
            kStageLodSet,
            kStagePassFetched,
            kStagePrograms,
            kStageReloaded,
            kStageDone,
        };

        const char* SynthStageName(int stage)
        {
            switch (stage)
            {
            case kStageEntry: return "entry";
            case kStageRetargetInPlace: return "retarget-in-place";
            case kStageCreated: return "createTechnique";
            case kStageAssigned: return "technique-assign";
            case kStageSchemed: return "setSchemeName";
            case kStageLodSet: return "setLodIndex";
            case kStagePassFetched: return "getPass";
            case kStagePrograms: return "setProgram";
            case kStageReloaded: return "material-reload";
            case kStageDone: return "done";
            default: return "unknown";
            }
        }

        // Refuse a material this layer cannot identify or must not touch.
        bool IsSynthesisTarget(const std::string& materialName,
                               const Dx11Compat::LegacyPassDesc& desc,
                               const char* pathLabel)
        {
            if (materialName.empty() || materialName == kUnknownMaterial)
            {
                LogCompatOnce(std::string("[DX11COMPAT] ") + pathLabel +
                                  " declined: material name unreadable; "
                                  "refusing to mutate an unidentified material",
                              LogLevel::Warn);
                return false;
            }
            if (Dx11Compat::IsExcludedFromSynthesis(materialName, desc))
            {
                LogCompatOnce(std::string("[DX11COMPAT] ") + pathLabel +
                                  " declined material=" + materialName +
                                  " reason=excluded-class",
                              LogLevel::Info);
                return false;
            }
            return true;
        }

        // Instantiation refuses excluded-class materials (UI, loading
        // screens) by design and has already logged why at Info; their stock
        // fallback is the intended outcome, not a failure worth a warning.
        void LogInstantiationFailed(const std::string& materialName,
                                    const Dx11Compat::LegacyPassDesc& desc,
                                    const std::string& detail)
        {
            if (Dx11Compat::IsExcludedFromSynthesis(materialName, desc))
            {
                return;
            }
            LogCompatOnce("[DX11COMPAT] instantiation failed material=" +
                              materialName + detail,
                          LogLevel::Warn);
        }

        // The game's own EntityTransparencyMaterial code (not Ogre) clones these
        // per transparent renderable and later pairs clone and source
        // techniques by index, with no null check. Appending a compatibility
        // technique to one of these clones breaks that invariant: the game
        // then calls Technique::getPass on a null source technique.
        bool IsEntityTransparencyMaterial(const std::string& materialName)
        {
            constexpr char kPrefix[] = "EntityTransparencyMaterial_";
            return materialName.compare(0, sizeof(kPrefix) - 1, kPrefix) == 0;
        }

        // Does a GPU program of this name actually exist?
        //
        // Pass::setVertexProgram resolves the name through GpuProgramManager,
        // which checks HighLevelGpuProgramManager first for the hlsl/glsl/
        // unified declarations loaded from .program scripts, and throws
        // ItemIdentityException on a miss. Catching that after the fact is not
        // good enough -- Ogre has already allocated a GpuProgramUsage on the
        // pass, leaving the material half-mutated.
        using FnHighLevelGpuProgramManagerGetSingletonPtr = void* (*)();
        using FnResourceManagerResourceExists =
            bool(__thiscall*)(void*, const std::string&);

        struct OgreProgramLookupApi
        {
            FnHighLevelGpuProgramManagerGetSingletonPtr getManager = nullptr;
            FnResourceManagerResourceExists resourceExists = nullptr;

            bool Valid() const
            {
                return getManager != nullptr && resourceExists != nullptr;
            }
        };

        // Resolved outside any guarded core: a function-local static carries a
        // thread-safe initialization guard, which counts as object unwinding
        // and __try forbids it (C2712).
        const OgreProgramLookupApi& ProgramLookupApi()
        {
            static const OgreProgramLookupApi api = [] {
                OgreProgramLookupApi resolved;
                // .program declarations create HighLevelGpuProgram resources
                // (hlsl/glsl/unified). GpuProgramManager::getByName delegates
                // to this manager, but ResourceManager::resourceExists called
                // on GpuProgramManager only inspects its low-level map. Using
                // the low-level singleton here therefore reported every parsed
                // OSE program absent even though Pass::setProgramName could
                // resolve it through the high-level manager.
                resolved.getManager =
                    ResolveOgreExport<FnHighLevelGpuProgramManagerGetSingletonPtr>(
                        "?getSingletonPtr@HighLevelGpuProgramManager@Ogre@@SAPAV12@XZ");
                // "UAE": resourceExists is virtual and non-const in 1.10.
                resolved.resourceExists =
                    ResolveOgreExport<FnResourceManagerResourceExists>(
                        "?resourceExists@ResourceManager@Ogre@@UAE_NABV?$basic_"
                        "string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
                return resolved;
            }();
            return api;
        }

        // A payload deployed before the *_lit emissive twins existed still
        // has their no-emissive siblings: keep drawing, lose only the glow.
        void FallBackToUnlitTwinIfAbsent(std::string& fragment,
                                         const std::string& materialName)
        {
            std::string unlit;
            if (!Dx11Compat::UnlitFragmentTwin(fragment, unlit) ||
                GuardedProgramExists(&fragment) || !GuardedProgramExists(&unlit))
            {
                return;
            }
            LogCompatOnce("[DX11COMPAT] material=" + materialName +
                              " emissive twin absent ps=" + fragment +
                              " -> " + unlit + " (stale renderer resources?)",
                          LogLevel::Warn);
            fragment = unlit;
        }

        bool GuardedProgramExists(const std::string* name)
        {
            const OgreProgramLookupApi& api = ProgramLookupApi();
            if (name == nullptr || name->empty() || !api.Valid())
            {
                return false;
            }
            try
            {
                void* manager = api.getManager();
                if (manager == nullptr)
                {
                    return false;
                }
                return api.resourceExists(manager, *name);
            }
            catch (...)
            {
                return false;
            }
        }

        struct CompatProgramPair
        {
            std::string vertex;
            std::string fragment;
        };

        // Every refusal that must precede mutation for one pass: resolve the
        // pair, refuse excluded/unidentified materials, fit the vertex program
        // to the renderable's inputs, take the unlit twin on a stale payload,
        // and prove both programs exist. `who` names the caller in logs and
        // passTag (" pass=<n>" or empty) the pass, so a single-pass call logs
        // exactly what it always has.
        bool PrepareCompatPassPrograms(Dx11Compat::CompatPath path,
                                       const Dx11Compat::LegacyPassDesc& desc,
                                       const std::string& materialName,
                                       const Dx11Compat::VertexInputs& inputs,
                                       const char* who,
                                       const std::string& passTag,
                                       std::string& targetVs,
                                       std::string& targetPs)
        {
            // ResolveCompatPrograms is stage-explicit. The older
            // MapLegacyFamilyProgram infers vertex-vs-fragment from the
            // spelling, which is right for "Effect_vertexHLSL" and wrong
            // for a stage-agnostic family name -- there it falls through to
            // the fragment adapter, and binding a fragment adapter as a
            // vertex program is silently fatal on D3D11. It also guarantees
            // both stages are filled, since a pass with one stage bound and
            // the other empty is the shaderless draw this ladder exists to
            // remove.
            if (!Dx11Compat::ResolveCompatPrograms(path, desc, targetVs,
                                                   targetPs))
            {
                return false;
            }

            // Everything after the caller's preparation mutates a live
            // material, so every refusal belongs here.
            if (!IsSynthesisTarget(materialName, desc, who))
            {
                return false;
            }

            // D3D11 needs every input the vertex shader declares to exist in
            // the mesh's vertex declaration, or every draw throws out of
            // renderOneFrame (getILayoutByShader) and the game eventually
            // quits with "complete render failure". Bind the variant whose
            // inputs the renderable actually supplies.
            {
                std::string fittedVs;
                const Dx11Compat::VertexInputFit fit =
                    Dx11Compat::FitVertexProgramToInputs(targetVs, inputs,
                                                         fittedVs);
                if (fit == Dx11Compat::VertexInputFit::Unsatisfiable)
                {
                    LogCompatOnce(std::string("[DX11COMPAT] ") + who +
                                      " declined material=" + materialName +
                                      passTag +
                                      " reason=vertex-inputs inputs=" +
                                      Dx11Compat::DescribeVertexInputs(inputs) +
                                      " vs=" + targetVs +
                                      " action=stock-fallback",
                                  LogLevel::Warn);
                    return false;
                }
                if (fit == Dx11Compat::VertexInputFit::Adapted)
                {
                    LogCompatOnce("[DX11COMPAT] material=" + materialName +
                                      passTag + " vertex-inputs=" +
                                      Dx11Compat::DescribeVertexInputs(inputs) +
                                      " fit=adapted vs=" + targetVs + " -> " +
                                      fittedVs,
                                  LogLevel::Info);
                    targetVs = fittedVs;
                }
            }
            FallBackToUnlitTwinIfAbsent(targetPs, materialName);
            if (!GuardedProgramExists(&targetVs) ||
                !GuardedProgramExists(&targetPs))
            {
                // Ask HighLevelGpuProgramManager rather than letting
                // Pass::setVertexProgram throw: by the time it throws, Ogre
                // has already allocated a GpuProgramUsage on the pass, so
                // the material is left half-mutated. On an install without
                // the OpenShim asset package NONE of the OSE_* programs
                // resolve, so this is the common case, not the edge case.
                LogCompatOnce(std::string("[DX11COMPAT] ") + who +
                                  " declined material=" + materialName +
                                  passTag + " reason=program-absent vs=" +
                                  targetVs + " ps=" + targetPs,
                              LogLevel::Warn);
                return false;
            }
            return true;
        }

        // PrepareCompatPassPrograms for every pass of a FixedFuncMultiPass
        // decision, all before any mutation. A refusal on any pass refuses
        // the whole technique (no partial conversion), logged once with the
        // failing pass and the fallback path the caller takes instead.
        bool PrepareMultiPassPrograms(
            const std::vector<Dx11Compat::LegacyPassDesc>& passes,
            const Dx11Compat::MultiPassCompatDecision& decision,
            const std::string& materialName,
            const Dx11Compat::VertexInputs& inputs,
            const char* who,
            std::vector<CompatProgramPair>& out)
        {
            out.clear();
            if (decision.path != Dx11Compat::CompatPath::FixedFuncMultiPass ||
                decision.passPaths.size() != passes.size())
            {
                return false;
            }
            out.resize(passes.size());
            for (size_t p = 0; p < passes.size(); ++p)
            {
                const std::string passTag = " pass=" + std::to_string(p);
                if (!PrepareCompatPassPrograms(decision.passPaths[p], passes[p],
                                               materialName, inputs, who,
                                               passTag, out[p].vertex,
                                               out[p].fragment))
                {
                    LogCompatOnce("[DX11COMPAT] material=" + materialName +
                                      " path=" +
                                      Dx11Compat::CompatPathName(decision.path) +
                                      " " + who + " declined" + passTag +
                                      " pass-path=" +
                                      Dx11Compat::CompatPathName(
                                          decision.passPaths[p]) +
                                      " action=" +
                                      Dx11Compat::CompatPathName(
                                          decision.fallback),
                                  LogLevel::Warn);
                    out.clear();
                    return false;
                }
            }
            return true;
        }

        // perPassPrograms (FixedFuncMultiPass only) carries one prepared pair
        // per source pass, already through PrepareMultiPassPrograms; without
        // it one pair is resolved here and bound on every pass.
        void* InstantiateDx11CompatTechnique(
            void* material,
            void* sourceTechnique,
            const std::string& schemeName,
            unsigned short lodIndex,
            Dx11Compat::CompatPath path,
            const Dx11Compat::LegacyPassDesc& desc,
            const std::string& materialName,
            const Dx11Compat::VertexInputs& inputs,
            bool preserveTechniqueCount,
            const std::vector<CompatProgramPair>* perPassPrograms = nullptr)
        {
            if (material == nullptr || sourceTechnique == nullptr)
            {
                return nullptr;
            }

            const OgreCompatPassApi& inspect = CompatPassApi();
            const OgreCompatMutationApi& mutate = CompatMutationApi();
            const OgreTechniqueApi& techApi = TechniqueApi();
            if (!inspect.CanInspect() || !mutate.CanInstantiate() ||
                !techApi.Valid())
            {
                return nullptr;
            }

            // The ordinary generated technique is a deep clone, so all render
            // state (scene blend, depth, cull, fog) and texture units survive
            // unchanged; only programs are bound per pass. Entity-
            // transparency materials instead retarget their existing
            // technique to preserve Ogre's source/clone technique-index
            // parity. One resolved pair serves one-pass techniques, and
            // suppression, which binds the same draw-nothing pair on every
            // pass. A multi-pass technique arrives with one prepared pair per
            // pass (FixedFuncMultiPass), and the counts must match.
            const bool suppress = path == Dx11Compat::CompatPath::SuppressPass;
            const bool perPass = perPassPrograms != nullptr;
            const unsigned short sourcePasses =
                GuardedGetNumPasses(inspect.getNumPasses, sourceTechnique);
            if (sourcePasses == 0 ||
                (perPass ? perPassPrograms->size() != sourcePasses
                         : (!suppress && sourcePasses != 1)))
            {
                return nullptr;
            }

            std::string targetVs;
            std::string targetPs;
            // Everything below this point mutates a live material, so every
            // refusal belongs above it. Per-pass pairs were already through
            // the same checks (PrepareMultiPassPrograms).
            if (!perPass &&
                !PrepareCompatPassPrograms(path, desc, materialName, inputs,
                                           "instantiate", std::string(),
                                           targetVs, targetPs))
            {
                return nullptr;
            }

            // In-place retarget (technique count must not change): only swap
            // programs on a technique that already has the scheme and LOD the
            // fallback would set, and snapshot every pass first so a failure
            // can put the clone back exactly as the game built it.
            std::vector<PassProgramSnapshot> snapshots;
            struct SnapshotRelease
            {
                std::vector<PassProgramSnapshot>& s;
                ~SnapshotRelease() { ReleasePassSnapshots(s); }
            } snapshotRelease{ snapshots };
            if (preserveTechniqueCount)
            {
                const std::string sourceSchemeName(
                    techApi.getSchemeName(sourceTechnique));
                const unsigned short sourceLod =
                    techApi.getLodIndex(sourceTechnique);
                if (!Dx11Compat::CanRetargetTechniqueInPlace(
                        sourceSchemeName, sourceLod, schemeName, lodIndex))
                {
                    LogCompatOnce("[DX11COMPAT] instantiate declined material=" +
                                      materialName +
                                      " reason=retarget-scheme-lod-mismatch"
                                      " source-scheme=" + sourceSchemeName +
                                      " source-lod=" +
                                      std::to_string(sourceLod) +
                                      " scheme=" + schemeName +
                                      " lod=" + std::to_string(lodIndex) +
                                      " action=stock-fallback",
                                  LogLevel::Warn);
                    return nullptr;
                }
                bool snapshotted = false;
                if (CompatParamsApi().Valid())
                {
                    try
                    {
                        snapshotted = SnapshotPassPrograms(sourceTechnique,
                                                           sourcePasses,
                                                           snapshots);
                    }
                    catch (...)
                    {
                        snapshotted = false;
                    }
                }
                if (!snapshotted)
                {
                    LogCompatOnce("[DX11COMPAT] instantiate declined material=" +
                                      materialName +
                                      " reason=retarget-snapshot-unavailable"
                                      " action=stock-fallback",
                                  LogLevel::Warn);
                    return nullptr;
                }
            }

            const unsigned short createdIndex =
                preserveTechniqueCount ? 0 : techApi.getNumTechniques(material);
            void* generated = preserveTechniqueCount ? sourceTechnique : nullptr;
            // Undo whatever this call changed: drop the appended technique, or
            // put the retargeted passes' programs and parameters back. Either
            // way the material ends as stock and the reserved cache key keeps
            // this miss from retrying, the same "not patched" outcome.
            const auto restore = [&]() {
                if (preserveTechniqueCount)
                {
                    RestorePassPrograms(material, snapshots);
                }
                else
                {
                    RestoreMaterialAfterCompatFailure(material, createdIndex);
                }
            };
            int stage = kStageEntry;
            try
            {
                if (preserveTechniqueCount)
                {
                    stage = kStageRetargetInPlace;
                }
                else
                {
                    generated = mutate.createTechnique(material);
                    if (generated == nullptr)
                    {
                        return nullptr;
                    }
                    stage = kStageCreated;

                    // Ogre 1.10's own RTSS uses this exact construction pattern:
                    // createTechnique(); *dst = *src; then retarget the clone.
                    // Technique::operator= deep-copies every Pass and each Pass
                    // deep-copies its TextureUnitStates and render state.
                    mutate.assignTechnique(generated, sourceTechnique);
                    stage = kStageAssigned;
                    // The in-place technique already has both (gated above).
                    mutate.setSchemeName(generated, schemeName);
                    stage = kStageSchemed;
                    mutate.setLodIndex(generated, lodIndex);
                    stage = kStageLodSet;
                }

                const unsigned short generatedPasses =
                    GuardedGetNumPasses(inspect.getNumPasses, generated);
                if (generatedPasses != sourcePasses)
                {
                    restore();
                    return nullptr;
                }
                for (unsigned short p = 0; p < generatedPasses; ++p)
                {
                    void* pass = GuardedGetPass(inspect.getPass, generated, p);
                    if (pass == nullptr)
                    {
                        restore();
                        return nullptr;
                    }
                    stage = kStagePassFetched;
                    float fogColour[3] = {};
                    const bool keepFogColour =
                        ReadFogColourOverride(pass, fogColour);
                    mutate.setVertexProgram(
                        pass, perPass ? (*perPassPrograms)[p].vertex : targetVs,
                        true);
                    mutate.setFragmentProgram(
                        pass,
                        perPass ? (*perPassPrograms)[p].fragment : targetPs,
                        true);
                    if (keepFogColour)
                    {
                        WriteFogColourOverride(pass, fogColour);
                    }
                }
                stage = kStagePrograms;

                // setSchemeName/setProgram call _notifyNeedsRecompile(), which
                // unloads a loaded Material. Resource::load(false) is therefore
                // not optional bookkeeping: prepareImpl recompiles the Material,
                // rebuilds mSupportedTechniques / scheme+LOD lookup, and loadImpl
                // loads the newly referenced SM4 programs before we hand Ogre the
                // generated Technique from handleSchemeNotFound.
                mutate.loadResource(material, false);
                stage = kStageReloaded;

                if (!techApi.isSupported(generated))
                {
                    restore();
                    LogCompatOnce("[DX11COMPAT] instantiate failed material=" +
                                      materialName + " scheme=" + schemeName +
                                      " lastStage=" + SynthStageName(stage) +
                                      " reason=unsupported-after-reload",
                                  LogLevel::Warn);
                    return nullptr;
                }
                stage = kStageDone;
                return generated;
            }
            catch (...)
            {
                if (generated != nullptr)
                {
                    restore();
                }
                // One opaque "failed" line is what hid the real cause for
                // several live runs; naming the stage is what pinned it.
                LogCompatOnce("[DX11COMPAT] instantiate failed material=" +
                                  materialName + " scheme=" + schemeName +
                                  " lastStage=" + SynthStageName(stage),
                              LogLevel::Warn);
                return nullptr;
            }
        }

        void LogCompatTechniqueApplied(const std::string& materialName,
                                       const char* sourceLabel,
                                       Dx11Compat::CompatPath path,
                                       bool preserveTechniqueCount)
        {
            if (preserveTechniqueCount)
            {
                LogCompatOnce("[DX11COMPAT] material=" + materialName +
                                  " source=" + sourceLabel + " path=" +
                                  Dx11Compat::CompatPathName(path) +
                                  " action=retarget-in-place"
                                  " preserve-technique-count=1",
                              LogLevel::Info);
                return;
            }
            LogCompatOnce(Dx11Compat::FormatCompatAppliedLog(
                              materialName, sourceLabel, path, false),
                          LogLevel::Info);
        }

        // Scheme misses are the only door into the ladder, but a fixed-
        // function technique that MATCHES the active scheme never misses: Ogre
        // draws it as-is and D3D11 throws "without both vertex and fragment
        // shaders". ISDF Chronicles `water` is the live case. Its only
        // technique sits in `scheme glow`, so the main scene misses and gets a
        // synthesized clone, but the glow compositor pass matches the original
        // and drew it shaderless every frame (hidden until xrain stopped
        // aborting the frame first).
        //
        // Once a material has proven itself true fixed function on a miss,
        // every other fully shaderless technique it owns is converted in
        // place with the same policy. There is no fixed pipeline to preserve
        // on D3D11, and a technique that cannot be expressed is suppressed
        // rather than left to throw. Refusals leave the technique untouched.
        //
        // Returns the number of techniques converted. declineReason, when
        // given, receives the reason for the last refusal (the draw guard
        // logs it); "no-fully-shaderless-technique" when nothing qualified.
        unsigned ConvertShaderlessSiblingTechniques(void* material,
                                                    void* generated,
                                                    const Dx11Compat::CompatConfig& config,
                                                    const Dx11Compat::VertexInputs& inputs,
                                                    const std::string& materialName,
                                                    std::string* declineReason = nullptr)
        {
            const OgreTechniqueApi& techApi = TechniqueApi();
            const OgreCompatPassApi& inspect = CompatPassApi();
            const OgreCompatMutationApi& mutate = CompatMutationApi();
            const auto decline = [declineReason](const std::string& reason) {
                if (declineReason != nullptr)
                {
                    *declineReason = reason;
                }
            };
            decline("no-fully-shaderless-technique");
            if (material == nullptr || !techApi.Valid() || !inspect.CanInspect() ||
                !mutate.CanInstantiate())
            {
                decline("abi-unavailable");
                return 0;
            }

            bool changed = false;
            unsigned converted = 0;
            const unsigned short count = techApi.getNumTechniques(material);
            for (unsigned short t = 0; t < count; ++t)
            {
                void* technique = techApi.getTechnique(material, t);
                if (technique == nullptr || technique == generated)
                {
                    continue;
                }
                const unsigned short passes =
                    GuardedGetNumPasses(inspect.getNumPasses, technique);
                bool allShaderless = passes > 0;
                for (unsigned short p = 0; p < passes && allShaderless; ++p)
                {
                    void* pass = GuardedGetPass(inspect.getPass, technique, p);
                    allShaderless = pass != nullptr && PassIsShaderless(pass);
                }
                if (!allShaderless)
                {
                    continue;
                }

                Dx11Compat::LegacyPassDesc desc = DescribeFirstPass(technique);
                // This technique is drawn natively whenever its scheme is
                // active, so declining always means a shaderless draw.
                desc.fallbackShaderless = true;
                Dx11Compat::CompatPath path = Dx11Compat::DecideCompatPath(
                    Dx11Compat::ClassifyLegacyPass(desc), desc, config, true);
                const std::string scheme(techApi.getSchemeName(technique));
                char label[256] = {};
                snprintf(label, sizeof(label), "technique=%u scheme=%s",
                         static_cast<unsigned>(t),
                         scheme.empty() ? "Default" : scheme.c_str());

                // Multi-pass: convert pass by pass when every pass is in the
                // single-pass support set; otherwise keep the decision above
                // (suppression, since every fallback here is shaderless).
                if (passes > 1)
                {
                    std::vector<Dx11Compat::LegacyPassDesc> passDescs;
                    Dx11Compat::MultiPassCompatDecision decision;
                    if (DescribeAllPasses(technique, passes, true, passDescs))
                    {
                        decision = Dx11Compat::DecideMultiPassCompat(
                            passDescs, config, true);
                    }
                    std::vector<CompatProgramPair> programs;
                    if (decision.path ==
                            Dx11Compat::CompatPath::FixedFuncMultiPass &&
                        PrepareMultiPassPrograms(passDescs, decision,
                                                 materialName, inputs,
                                                 "in-place", programs))
                    {
                        // Counts passes this technique mutated, so a
                        // technique with no reachable pass leaves the
                        // material unloaded and unconverted.
                        unsigned bound = 0;
                        bool threw = false;
                        try
                        {
                            for (unsigned short p = 0; p < passes; ++p)
                            {
                                void* pass =
                                    GuardedGetPass(inspect.getPass, technique, p);
                                if (pass == nullptr)
                                {
                                    continue;
                                }
                                mutate.setVertexProgram(pass, programs[p].vertex,
                                                        true);
                                mutate.setFragmentProgram(
                                    pass, programs[p].fragment, true);
                                ++bound;
                            }
                        }
                        catch (...)
                        {
                            threw = true;
                            // A throw part-way leaves some passes shaded and
                            // the rest shaderless, which still throws at draw
                            // time. Suppress every pass instead.
                            unsigned suppressed = 0;
                            try
                            {
                                for (unsigned short p = 0; p < passes; ++p)
                                {
                                    void* pass = GuardedGetPass(inspect.getPass,
                                                                technique, p);
                                    if (pass == nullptr)
                                    {
                                        continue;
                                    }
                                    mutate.setVertexProgram(
                                        pass,
                                        Dx11Compat::FixedFuncSuppressVertex(),
                                        true);
                                    mutate.setFragmentProgram(
                                        pass,
                                        Dx11Compat::FixedFuncSuppressFragment(),
                                        true);
                                    ++suppressed;
                                }
                            }
                            catch (...)
                            {
                            }
                            if (bound > 0 || suppressed > 0)
                            {
                                changed = true;
                            }
                            if (suppressed == passes)
                            {
                                ++converted;
                            }
                            LogCompatOnce("[DX11COMPAT] material=" + materialName +
                                              " in-place failed " + label +
                                              " action=suppress suppressed=" +
                                              std::to_string(suppressed) + "/" +
                                              std::to_string(passes),
                                          LogLevel::Warn);
                            decline("exception");
                        }
                        // Logged outside the try, so a throw while logging
                        // cannot undo a finished bind.
                        if (!threw && bound > 0)
                        {
                            changed = true;
                            ++converted;
                            LogCompatOnce(Dx11Compat::FormatMultiPassLog(
                                              materialName, decision.passPaths),
                                          LogLevel::Info);
                            LogCompatOnce("[DX11COMPAT] material=" + materialName +
                                              " converted-in-place " + label +
                                              " path=" +
                                              Dx11Compat::CompatPathName(
                                                  decision.path),
                                          LogLevel::Info);
                        }
                        continue;
                    }
                    if (decision.failingPass >= 0)
                    {
                        LogCompatOnce("[DX11COMPAT] material=" + materialName +
                                          " " + label + " path=" +
                                          Dx11Compat::CompatPathName(
                                              Dx11Compat::CompatPath::
                                                  FixedFuncMultiPass) +
                                          " declined pass=" +
                                          std::to_string(decision.failingPass) +
                                          " reason=unsupported-pass action=" +
                                          Dx11Compat::CompatPathName(path),
                                      LogLevel::Info);
                    }
                }

                std::string vs;
                std::string ps;
                const bool multiPassOk =
                    passes == 1 || path == Dx11Compat::CompatPath::SuppressPass;
                if (!multiPassOk ||
                    !Dx11Compat::ResolveCompatPrograms(path, desc, vs, ps))
                {
                    LogCompatOnce("[DX11COMPAT] material=" + materialName +
                                      " in-place declined " + label + " path=" +
                                      Dx11Compat::CompatPathName(path),
                                  LogLevel::Warn);
                    decline(std::string(multiPassOk ? "path=" : "multi-pass path=") +
                            Dx11Compat::CompatPathName(path));
                    continue;
                }
                // Same exclusions the clone path applies, per technique.
                if (!IsSynthesisTarget(materialName, desc, "in-place"))
                {
                    decline("excluded-from-synthesis");
                    continue;
                }
                std::string fitted;
                const Dx11Compat::VertexInputFit fit =
                    Dx11Compat::FitVertexProgramToInputs(vs, inputs, fitted);
                if (fit == Dx11Compat::VertexInputFit::Unsatisfiable)
                {
                    LogCompatOnce("[DX11COMPAT] material=" + materialName +
                                      " in-place declined " + label +
                                      " reason=vertex-inputs",
                                  LogLevel::Warn);
                    decline("vertex-inputs");
                    continue;
                }
                if (fit == Dx11Compat::VertexInputFit::Adapted)
                {
                    vs = fitted;
                }
                FallBackToUnlitTwinIfAbsent(ps, materialName);
                if (!GuardedProgramExists(&vs) || !GuardedProgramExists(&ps))
                {
                    LogCompatOnce("[DX11COMPAT] material=" + materialName +
                                      " in-place declined " + label +
                                      " reason=program-absent vs=" + vs + " ps=" + ps,
                                  LogLevel::Warn);
                    decline("program-absent");
                    continue;
                }
                try
                {
                    for (unsigned short p = 0; p < passes; ++p)
                    {
                        void* pass = GuardedGetPass(inspect.getPass, technique, p);
                        if (pass == nullptr)
                        {
                            continue;
                        }
                        mutate.setVertexProgram(pass, vs, true);
                        mutate.setFragmentProgram(pass, ps, true);
                    }
                    changed = true;
                    ++converted;
                    LogCompatOnce("[DX11COMPAT] material=" + materialName +
                                      " converted-in-place " + label + " path=" +
                                      Dx11Compat::CompatPathName(path) + " vs=" + vs +
                                      " ps=" + ps,
                                  LogLevel::Info);
                }
                catch (...)
                {
                    LogCompatOnce("[DX11COMPAT] material=" + materialName +
                                      " in-place failed " + label,
                                  LogLevel::Warn);
                    decline("exception");
                }
            }
            if (changed)
            {
                try
                {
                    mutate.loadResource(material, false);
                }
                catch (...)
                {
                }
            }
            return converted;
        }

        // The DX11 compat ladder proper. Its answer for a given material,
        // scheme and LOD does not change while the material keeps the same
        // techniques: every non-native decision is already pinned by
        // NoteCompatCacheKey, and a native-supported source stays native.
        void* RunDx11LegacyCompatLadder(const std::string& schemeName,
                                        void* material,
                                        unsigned short lodIndex,
                                        const Dx11Compat::CompatConfig& userConfig,
                                        const OgreTechniqueApi& techApi,
                                        const Dx11Compat::VertexInputs& inputs)
        {
            std::string materialName(kUnknownMaterial);
            {
                std::string probed;
                if (GuardedCopyResourceName(material, &probed) && !probed.empty())
                {
                    materialName = probed;
                }
            }
            // OpenShim's own runtime materials (the multiplayer flag
            // billboards) are always converted, whatever the user chose for
            // third-party content: left shaderless they throw on every draw.
            const Dx11Compat::CompatConfig config =
                Dx11Compat::EffectiveCompatConfigForMaterial(userConfig, materialName);
            const bool preserveTechniqueCount =
                IsEntityTransparencyMaterial(materialName);

            // Collect every technique as a semantic-source candidate, even
            // unsupported ones: the generator still needs the best template.
            std::vector<Dx11Compat::TechniqueCandidate> candidates;
            const unsigned short count =
                techApi.getNumTechniques(material);
            for (unsigned short i = 0; i < count; ++i)
            {
                void* technique = techApi.getTechnique(material, i);
                if (technique == nullptr)
                {
                    continue;
                }
                Dx11Compat::TechniqueCandidate c;
                c.scheme = std::string(techApi.getSchemeName(technique));
                c.lod = techApi.getLodIndex(technique);
                c.index = static_cast<size_t>(i);
                c.supported = techApi.isSupported(technique);
                candidates.push_back(std::move(c));
            }
            if (candidates.empty())
            {
                return nullptr;
            }

            const size_t sourceIndex =
                Dx11Compat::SelectSourceTechniqueIndex(candidates, schemeName,
                                                       lodIndex);
            if (sourceIndex == Dx11Compat::kNoSourceTechnique)
            {
                return nullptr;
            }
            void* sourceTechnique = nullptr;
            std::string sourceScheme("default");
            bool sourceSupported = false;
            for (const auto& c : candidates)
            {
                if (c.index == sourceIndex)
                {
                    sourceTechnique = techApi.getTechnique(
                        material, static_cast<unsigned short>(c.index));
                    sourceScheme = c.scheme.empty() ? "default" : c.scheme;
                    sourceSupported = c.supported;
                    break;
                }
            }

            Dx11Compat::LegacyPassDesc desc = DescribeFirstPass(sourceTechnique);
            desc.sourceSupported = sourceSupported;
            const Dx11Compat::LegacyPassKind kind =
                Dx11Compat::ClassifyLegacyPass(desc);
            if (kind == Dx11Compat::LegacyPassKind::TrueFixedFunction)
            {
                desc.fallbackShaderless = MaterialFallbackIsShaderless(material);
            }
            Dx11Compat::CompatPath path =
                Dx11Compat::DecideCompatPath(kind, desc, config, true);

            // A multi-pass true fixed-function technique converts pass by pass
            // when every pass is in the single-pass support set; otherwise it
            // keeps the decision above (suppress or skip).
            std::vector<Dx11Compat::LegacyPassDesc> passDescs;
            Dx11Compat::MultiPassCompatDecision multiPass;
            if (kind == Dx11Compat::LegacyPassKind::TrueFixedFunction &&
                desc.passCount > 1)
            {
                if (DescribeAllPasses(sourceTechnique,
                                      static_cast<unsigned short>(desc.passCount),
                                      desc.fallbackShaderless, passDescs))
                {
                    multiPass =
                        Dx11Compat::DecideMultiPassCompat(passDescs, config, true);
                    path = multiPass.path;
                }
            }

            char sourceLabel[192] = {};
            snprintf(sourceLabel, sizeof(sourceLabel), "%s/%zu",
                     sourceScheme.c_str(), sourceIndex);
            const std::string cacheKey = Dx11Compat::BuildCompatCacheKey(
                materialName, schemeName, lodIndex, sourceIndex,
                Dx11Compat::CompatPathName(path));
            const bool cached = NoteCompatCacheKey(cacheKey);

            // A miss may be evaluated many times in one frame. Reserve the
            // cache key before mutation so a failed conversion also cannot
            // synthesize one Technique per draw.
            if (cached && path != Dx11Compat::CompatPath::KeepNative)
            {
                return nullptr;
            }

            if (multiPass.failingPass >= 0)
            {
                LogCompatOnce("[DX11COMPAT] material=" + materialName + " path=" +
                                  Dx11Compat::CompatPathName(
                                      Dx11Compat::CompatPath::FixedFuncMultiPass) +
                                  " declined pass=" +
                                  std::to_string(multiPass.failingPass) +
                                  " reason=unsupported-pass action=" +
                                  Dx11Compat::CompatPathName(path),
                              LogLevel::Info);
            }
            // Every per-pass refusal runs here, before any mutation; one
            // refused pass sends the whole technique to its old path.
            std::vector<CompatProgramPair> multiPassPrograms;
            if (path == Dx11Compat::CompatPath::FixedFuncMultiPass &&
                !PrepareMultiPassPrograms(passDescs, multiPass, materialName,
                                          inputs, "instantiate",
                                          multiPassPrograms))
            {
                path = multiPass.fallback;
            }

            CompatProbeState& state = ProbeState();
            switch (path)
            {
            case Dx11Compat::CompatPath::KeepNative:
                state.nativeSupported.fetch_add(1, std::memory_order_relaxed);
                if (kind == Dx11Compat::LegacyPassKind::KnownLegacyFamily)
                {
                    LogCompatOnce("[DX11COMPAT] material=" + materialName +
                                      " path=native reason=custom-program vs=" +
                                      desc.vertexProgram + " ps=" +
                                      desc.fragmentProgram,
                                  LogLevel::Info);
                }
                break;
            case Dx11Compat::CompatPath::FamilyRemap:
            {
                state.familyRemaps.fetch_add(1, std::memory_order_relaxed);
                std::string mappedVs;
                std::string mappedPs;
                std::string family("legacy");
                if (!desc.vertexProgram.empty() &&
                    Dx11Compat::MapLegacyFamilyProgram(desc.vertexProgram,
                                                       mappedVs))
                {
                    family = desc.vertexProgram;
                }
                else if (!desc.fragmentProgram.empty() &&
                         Dx11Compat::MapLegacyFamilyProgram(desc.fragmentProgram,
                                                            mappedPs))
                {
                    family = desc.fragmentProgram;
                }
                LogCompatOnce(Dx11Compat::FormatFamilyRemapLog(
                                  materialName, family, desc.vertexProgram,
                                  desc.fragmentProgram),
                              LogLevel::Info);
                void* generated = InstantiateDx11CompatTechnique(
                    material, sourceTechnique, schemeName, lodIndex, path, desc,
                    materialName, inputs, preserveTechniqueCount);
                if (generated != nullptr)
                {
                    LogCompatTechniqueApplied(materialName, sourceLabel, path,
                                              preserveTechniqueCount);
                    return generated;
                }
                LogInstantiationFailed(materialName, desc,
                                       " path=family-remap action=stock-fallback");
                break;
            }
            case Dx11Compat::CompatPath::SuppressPass:
            {
                state.skipped.fetch_add(1, std::memory_order_relaxed);
                LogCompatOnce(Dx11Compat::FormatSuppressedLog(
                                  materialName,
                                  desc.passCount > 1 ? "multi-pass-fixedfunc"
                                                     : "unsupported-texture-stages",
                                  desc),
                              LogLevel::Warn);
                void* generated = InstantiateDx11CompatTechnique(
                    material, sourceTechnique, schemeName, lodIndex, path, desc,
                    materialName, inputs, preserveTechniqueCount);
                if (generated != nullptr)
                {
                    LogCompatTechniqueApplied(materialName, sourceLabel, path,
                                              preserveTechniqueCount);
                    ConvertShaderlessSiblingTechniques(material, generated, config,
                                                       inputs, materialName);
                    return generated;
                }
                LogInstantiationFailed(materialName, desc,
                                       " path=suppress action=stock-fallback");
                break;
            }
            case Dx11Compat::CompatPath::FixedFuncTextured:
            case Dx11Compat::CompatPath::FixedFuncUntextured:
            case Dx11Compat::CompatPath::FixedFuncTextured2:
            {
                state.fixedFunc.fetch_add(1, std::memory_order_relaxed);
                void* generated = InstantiateDx11CompatTechnique(
                    material, sourceTechnique, schemeName, lodIndex, path, desc,
                    materialName, inputs, preserveTechniqueCount);
                if (generated != nullptr)
                {
                    LogCompatTechniqueApplied(materialName, sourceLabel, path,
                                              preserveTechniqueCount);
                    ConvertShaderlessSiblingTechniques(material, generated, config,
                                                       inputs, materialName);
                    return generated;
                }
                LogInstantiationFailed(materialName, desc,
                                       std::string(" path=") +
                                           Dx11Compat::CompatPathName(path) +
                                           " action=stock-fallback");
                break;
            }
            case Dx11Compat::CompatPath::FixedFuncMultiPass:
            {
                state.fixedFunc.fetch_add(1, std::memory_order_relaxed);
                void* generated = InstantiateDx11CompatTechnique(
                    material, sourceTechnique, schemeName, lodIndex, path, desc,
                    materialName, inputs, preserveTechniqueCount,
                    &multiPassPrograms);
                if (generated != nullptr)
                {
                    LogCompatOnce(Dx11Compat::FormatMultiPassLog(
                                      materialName, multiPass.passPaths),
                                  LogLevel::Info);
                    LogCompatTechniqueApplied(materialName, sourceLabel, path,
                                              preserveTechniqueCount);
                    ConvertShaderlessSiblingTechniques(material, generated, config,
                                                       inputs, materialName);
                    return generated;
                }
                // A stock fallback here is shaderless and throws on every
                // draw. Suppressing the passes is the same outcome a refused
                // pass would have had before any program was bound.
                if (multiPass.fallback == Dx11Compat::CompatPath::SuppressPass)
                {
                    generated = InstantiateDx11CompatTechnique(
                        material, sourceTechnique, schemeName, lodIndex,
                        Dx11Compat::CompatPath::SuppressPass, desc, materialName,
                        inputs, preserveTechniqueCount);
                    if (generated != nullptr)
                    {
                        state.skipped.fetch_add(1, std::memory_order_relaxed);
                        LogCompatOnce(
                            "[DX11COMPAT] instantiation failed material=" +
                                materialName + " path=" +
                                Dx11Compat::CompatPathName(path) +
                                " action=suppress",
                            LogLevel::Warn);
                        LogCompatTechniqueApplied(
                            materialName, sourceLabel,
                            Dx11Compat::CompatPath::SuppressPass,
                            preserveTechniqueCount);
                        ConvertShaderlessSiblingTechniques(
                            material, generated, config, inputs, materialName);
                        return generated;
                    }
                }
                LogInstantiationFailed(materialName, desc,
                                       std::string(" path=") +
                                           Dx11Compat::CompatPathName(path) +
                                           " action=stock-fallback");
                break;
            }
            case Dx11Compat::CompatPath::AggressiveGeneric:
                state.aggressive.fetch_add(1, std::memory_order_relaxed);
                LogCompatOnce(Dx11Compat::FormatUnsupportedLog(
                                  materialName, desc.vertexProgram,
                                  desc.fragmentProgram, true),
                              LogLevel::Warn);
                break;
            case Dx11Compat::CompatPath::SkipShaderless:
            default:
                if (kind == Dx11Compat::LegacyPassKind::UnknownCustom)
                {
                    state.unsupported.fetch_add(1, std::memory_order_relaxed);
                    if (config.guardEnabled)
                    {
                        LogCompatOnce(Dx11Compat::FormatUnsupportedLog(
                                          materialName, desc.vertexProgram,
                                          desc.fragmentProgram, false),
                                      LogLevel::Warn);
                    }
                }
                else
                {
                    state.unsupported.fetch_add(1, std::memory_order_relaxed);
                    if (config.guardEnabled)
                    {
                        LogCompatOnce(Dx11Compat::FormatShaderlessSkippedLog(
                                          materialName,
                                          static_cast<unsigned>(sourceIndex),
                                          0u, desc.vertexProgram,
                                          desc.fragmentProgram),
                                      LogLevel::Warn);
                    }
                }
                if (config.guardEnabled)
                {
                    state.skipped.fetch_add(1, std::memory_order_relaxed);
                }
                break;
            }
            return nullptr;
        }

        // ---- renderable vertex-input probe ---------------------------------
        //
        // The generated technique's vertex shader must only read elements the
        // mesh supplies (see Dx11Compat::VertexInputs). handleSchemeNotFound
        // hands us the Renderable that asked; its RenderOperation carries the
        // VertexData whose declaration D3D11 will match the shader against.
        //
        // ABI, verified against the shipped OgreMain.dll 1.10 vtables
        // (SubEntity, SimpleRenderable, StaticGeometry::GeometryBucket):
        //   Renderable vtable slot 3 = getRenderOperation(RenderOperation&)
        //   RenderOperation: +0 VertexData*, +4 operationType, +8 useIndexes,
        //     +12 IndexData*, +16 srcRenderable, +20 numberOfInstances,
        //     +24 renderToVertexBuffer, +25 useGlobalInstancing...
        //   VertexData: +0 HardwareBufferManagerBase* mMgr,
        //     +4 VertexDeclaration* vertexDeclaration
        // Any fault leaves inputs.known=false, which the pure policy treats as
        // "no vertex colour" -- the variant that cannot fail to bind on a mesh
        // with positions and UVs.
        using FnRenderableGetRenderOperation = void(__thiscall*)(void*, void*);
        using FnVertexDeclarationFindElementBySemantic =
            const void* (__thiscall*)(const void*, int, unsigned short);

        constexpr int kVesPosition = 1;
        constexpr int kVesDiffuse = 5;
        constexpr int kVesTextureCoordinates = 7;
        constexpr size_t kRenderableGetRenderOperationSlot = 3;

        FnVertexDeclarationFindElementBySemantic FindElementBySemanticExport()
        {
            static const FnVertexDeclarationFindElementBySemantic fn =
                ResolveOgreExport<FnVertexDeclarationFindElementBySemantic>(
                    "?findElementBySemantic@VertexDeclaration@Ogre@@UBEPBVVertexElement"
                    "@2@W4VertexElementSemantic@2@G@Z");
            return fn;
        }

        // BillboardSet::getRenderOperation writes mVertexData->vertexStart, and
        // mVertexData is null until the set first builds its buffers -- which
        // is after the scheme miss that brought us here, so the first frame of
        // every particle system faulted inside this probe. Its declaration is
        // fixed (_createBuffers: POSITION, DIFFUSE, TEXCOORD0), so answer from
        // that instead of calling it. The vtable may hold the export's
        // incremental-link thunk or the body it jumps to; accept either.
        bool IsBillboardSetGetRenderOperation(const void* fn)
        {
            static const void* const thunk = ResolveOgreExport<const void*>(
                "?getRenderOperation@BillboardSet@Ogre@@UAEXAAVRenderOperation@2@@Z");
            static const void* const body = [] {
                const auto* p = static_cast<const unsigned char*>(thunk);
                if (p == nullptr || p[0] != 0xE9)
                {
                    return thunk;
                }
                int rel = 0;
                std::memcpy(&rel, p + 1, sizeof(rel));
                return static_cast<const void*>(p + 5 + rel);
            }();
            return fn != nullptr && (fn == thunk || fn == body);
        }

        __declspec(noinline) static bool GuardedReadRenderableInputs(
            const void* renderable,
            FnVertexDeclarationFindElementBySemantic findElement,
            Dx11Compat::VertexInputs* out)
        {
            __try
            {
                if (renderable == nullptr || findElement == nullptr ||
                    out == nullptr)
                {
                    return false;
                }
                void* const* vtable = *static_cast<void* const* const*>(renderable);
                if (vtable == nullptr ||
                    vtable[kRenderableGetRenderOperationSlot] == nullptr)
                {
                    return false;
                }
                if (IsBillboardSetGetRenderOperation(
                        vtable[kRenderableGetRenderOperationSlot]))
                {
                    out->position = true;
                    out->diffuse = true;
                    out->texcoord0 = true;
                    out->known = true;
                    return true;
                }
                const auto getRenderOperation =
                    reinterpret_cast<FnRenderableGetRenderOperation>(
                        vtable[kRenderableGetRenderOperationSlot]);

                // RenderOperation's constructor defaults, laid out by hand so
                // nothing here depends on Ogre headers. Oversized on purpose.
                alignas(8) unsigned char op[64] = {};
                *reinterpret_cast<int*>(op + 4) = 4;          // OT_TRIANGLE_LIST
                op[8] = 1;                                    // useIndexes
                *reinterpret_cast<size_t*>(op + 20) = 1;      // numberOfInstances
                op[25] = 1;                                   // useGlobalInstancing...
                getRenderOperation(const_cast<void*>(renderable), op);

                const void* vertexData = *reinterpret_cast<void* const*>(op);
                if (vertexData == nullptr)
                {
                    return false;
                }
                const void* declaration =
                    static_cast<void* const*>(vertexData)[1];
                if (declaration == nullptr)
                {
                    return false;
                }
                out->position =
                    findElement(declaration, kVesPosition, 0) != nullptr;
                out->diffuse = findElement(declaration, kVesDiffuse, 0) != nullptr;
                out->texcoord0 =
                    findElement(declaration, kVesTextureCoordinates, 0) != nullptr;
                out->known = true;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Entity::getRenderOperation can evaluate hardware animation, which
        // asks every sub-entity for its technique -- straight back into
        // handleSchemeNotFound for the material being probed. The nested
        // call answers "no technique" (Ogre's own answer before this layer
        // existed) and decides nothing, so it cannot poison either cache.
        thread_local bool t_readingRenderableInputs = false;

        Dx11Compat::VertexInputs ReadRenderableInputs(const void* renderable)
        {
            Dx11Compat::VertexInputs inputs;
            if (renderable == nullptr || t_readingRenderableInputs)
            {
                return inputs;
            }
            t_readingRenderableInputs = true;
            Dx11Compat::VertexInputs read;
            if (GuardedReadRenderableInputs(renderable,
                                            FindElementBySemanticExport(),
                                            &read))
            {
                inputs = read;
            }
            t_readingRenderableInputs = false;
            return inputs;
        }

        // ---- native DX11 input guards -------------------------------------
        //
        // Glow/Null is the stock glow listener's black fallback. Its stock
        // vertex program requires COLOR0 even though the black pass diffuse
        // makes that input irrelevant. Rebind only that proven shape to the
        // POSITION-only OpenShim variant. This runs from the viewport scheme
        // hook on the render thread, so it does not depend on some unrelated
        // material reaching the legacy scheme-miss ladder first.
        using FnMaterialManagerGetByName = void* (__thiscall*)(
            void*, void* /* returned SharedPtr */, const std::string&,
            const std::string&);
        using FnPassGetDiffuse = const float* (__thiscall*)(const void*);

        struct OgreSharedPtrRaw
        {
            void* rep = nullptr;
            void* info = nullptr;
        };

        __declspec(noinline) static bool GuardedGetMaterialByName(
            FnMaterialManagerGetByName getByName,
            void* manager,
            const std::string* materialName,
            const std::string* groupName,
            OgreSharedPtrRaw* out)
        {
            __try
            {
                if (getByName == nullptr || manager == nullptr ||
                    materialName == nullptr || groupName == nullptr ||
                    out == nullptr)
                {
                    return false;
                }
                getByName(manager, out, *materialName, *groupName);
                return out->rep != nullptr && out->info != nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        __declspec(noinline) static bool GuardedPassDiffuseIsBlack(
            FnPassGetDiffuse getDiffuse, const void* pass)
        {
            __try
            {
                const float* colour =
                    (getDiffuse != nullptr && pass != nullptr)
                        ? getDiffuse(pass)
                        : nullptr;
                return colour != nullptr && colour[0] == 0.0f &&
                       colour[1] == 0.0f && colour[2] == 0.0f;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // True means the guard reached a final answer. False means the stock
        // material is not loaded yet and the render-thread caller should retry.
        bool ApplyNativeInputGuard(const Dx11Compat::NativeInputGuard& guard,
                                   OgreSharedPtrRaw* retainedMaterial)
        {
            static const FnMaterialManagerGetSingletonPtr getManager =
                ResolveOgreExport<FnMaterialManagerGetSingletonPtr>(
                    "?getSingletonPtr@MaterialManager@Ogre@@SAPAV12@XZ");
            static const FnMaterialManagerGetByName getByName =
                ResolveOgreExport<FnMaterialManagerGetByName>(
                    "?getByName@MaterialManager@Ogre@@QAE?AV?$SharedPtr@VMaterial@Ogre@@@2@ABV?$"
                    "basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@0@Z");
            static const FnPassGetDiffuse getDiffuse =
                ResolveOgreExport<FnPassGetDiffuse>(
                    "?getDiffuse@Pass@Ogre@@QBEABVColourValue@2@XZ");

            auto finish = [&guard](const char* action) {
                LogCompatOnce(
                    Dx11Compat::FormatNativeInputGuardLog(guard, action),
                    LogLevel::Info);
                return true;
            };

            const OgreTechniqueApi& techniqueApi = TechniqueApi();
            const OgreCompatPassApi& passApi = CompatPassApi();
            const OgreCompatMutationApi& mutationApi = CompatMutationApi();
            if (getManager == nullptr || getByName == nullptr ||
                getDiffuse == nullptr ||
                techniqueApi.getNumTechniques == nullptr ||
                techniqueApi.getTechnique == nullptr ||
                !passApi.CanInspect() ||
                mutationApi.setVertexProgram == nullptr ||
                mutationApi.loadResource == nullptr)
            {
                return finish("skipped:abi-unavailable");
            }

            const std::string replacement(guard.replacementVertex);
            if (!GuardedProgramExists(&replacement))
            {
                return finish("skipped:program-absent");
            }

            void* manager = getManager();
            if (manager == nullptr)
            {
                return false;
            }

            static const std::string autodetectGroup("Autodetect");
            const std::string materialName(guard.material);
            if (retainedMaterial == nullptr)
            {
                return finish("skipped:no-retention-slot");
            }
            *retainedMaterial = {};
            if (!GuardedGetMaterialByName(getByName, manager, &materialName,
                                          &autodetectGroup, retainedMaterial))
            {
                return false;
            }

            const char* action = "applied";
            try
            {
                void* technique =
                    techniqueApi.getNumTechniques(retainedMaterial->rep) == 1
                        ? techniqueApi.getTechnique(retainedMaterial->rep, 0)
                        : nullptr;
                void* pass =
                    technique != nullptr &&
                            GuardedGetNumPasses(passApi.getNumPasses,
                                                technique) == 1
                        ? GuardedGetPass(passApi.getPass, technique, 0)
                        : nullptr;
                std::string vertexProgram;
                std::string fragmentProgram;
                if (pass == nullptr)
                {
                    action = "skipped:shape-changed";
                }
                else if (!GuardedHasProgram(true, pass, false) ||
                         !GuardedHasProgram(false, pass, false) ||
                         !GuardedCopyProgramName(true, pass, &vertexProgram) ||
                         !GuardedCopyProgramName(false, pass,
                                                 &fragmentProgram) ||
                         vertexProgram != guard.expectVertex ||
                         fragmentProgram != guard.expectFragment)
                {
                    action = "skipped:programs-changed";
                }
                else if (!GuardedPassDiffuseIsBlack(getDiffuse, pass))
                {
                    action = "skipped:diffuse-not-black";
                }
                else
                {
                    mutationApi.setVertexProgram(pass, replacement, true);
                    mutationApi.loadResource(retainedMaterial->rep, false);
                }
            }
            catch (...)
            {
                action = "failed:exception";
            }

            // Keep the one returned SharedPtr for process lifetime. The game
            // already pins Glow/Null for the compositor, and retaining this
            // bounded table entry avoids guessing at the shipped Ogre build's
            // private SharedPtrInfo layout during release.
            return finish(action);
        }

        // Runs under either flag: the guard repairs a stock material the
        // glow compositor draws for every non-glowing object, so a mod that
        // only adds a `scheme glow` technique (ISDF Chronicles' SP-6 pump
        // shotgun sights) otherwise throws once per frame with compat off.
        void EnsureNativeInputGuards()
        {
            const Dx11Compat::CompatConfig config = CurrentCompatConfig();
            if (!s_detectedDx11Atomic.load(std::memory_order_acquire) ||
                !(config.compatEnabled || config.guardEnabled) ||
                !s_resourcesValidAtomic.load(std::memory_order_acquire) ||
                !EnhancedResourcesAvailable())
            {
                return;
            }

            static bool settled = false;
            static int attemptsLeft = 64;
            static bool settledGuard[8] = {};
            static OgreSharedPtrRaw retainedMaterial[8] = {};
            if (settled)
            {
                return;
            }
            if (attemptsLeft-- <= 0)
            {
                for (size_t i = 0;
                     i < Dx11Compat::NativeInputGuardCount() && i < 8; ++i)
                {
                    if (!settledGuard[i])
                    {
                        const Dx11Compat::NativeInputGuard* guard =
                            Dx11Compat::NativeInputGuardAt(i);
                        if (guard != nullptr)
                        {
                            LogCompatOnce(
                                Dx11Compat::FormatNativeInputGuardLog(
                                    *guard, "skipped:material-unavailable"),
                                LogLevel::Info);
                        }
                    }
                }
                settled = true;
                return;
            }

            bool allSettled = Dx11Compat::NativeInputGuardCount() <= 8;
            for (size_t i = 0;
                 i < Dx11Compat::NativeInputGuardCount() && i < 8; ++i)
            {
                if (!settledGuard[i])
                {
                    const Dx11Compat::NativeInputGuard* guard =
                        Dx11Compat::NativeInputGuardAt(i);
                    settledGuard[i] =
                        guard == nullptr ||
                        ApplyNativeInputGuard(*guard, &retainedMaterial[i]);
                }
                allSettled = allSettled && settledGuard[i];
            }
            settled = allSettled;
        }

        void* ProbeDx11LegacyCompat(const std::string& schemeName,
                                    void* material,
                                    unsigned short lodIndex,
                                    const void* renderable)
        {
            // DX9 untouched by construction.
            if (!s_detectedDx11Atomic.load(std::memory_order_acquire))
            {
                return nullptr;
            }
            if (t_readingRenderableInputs)
            {
                // Re-entered from inside our own getRenderOperation probe.
                return nullptr;
            }
            const Dx11Compat::CompatConfig config = CurrentCompatConfig();
            if (!config.compatEnabled && !config.guardEnabled)
            {
                return nullptr;
            }
            const bool filesValid =
                s_resourcesValidAtomic.load(std::memory_order_acquire);
            const bool bootstrapReady = EnhancedResourcesAvailable();
            if (!filesValid || !bootstrapReady)
            {
                CompatProbeState& state = ProbeState();
                if (!state.resourcesWarned.exchange(true,
                                                    std::memory_order_acq_rel))
                {
                    LogShimA(LogLevel::Warn, kLogTag,
                             "[DX11COMPAT] probe disabled: renderer files=%s "
                             "OSE-bootstrap=%s; failing closed to stock fallback",
                             filesValid ? "valid" : "invalid",
                             Boot::BootstrapStateName(
                                 static_cast<Boot::BootstrapState>(
                                     s_enhancedBootstrapState.load(
                                         std::memory_order_acquire))));
                }
                return nullptr;
            }

            const OgreTechniqueApi& techApi = TechniqueApi();
            if (!techApi.Valid())
            {
                return nullptr;
            }
            if (!CompatPassApi().CanInspect())
            {
                CompatProbeState& state = ProbeState();
                if (!state.apiWarned.exchange(true, std::memory_order_acq_rel))
                {
                    LogShimA(LogLevel::Warn, kLogTag,
                             "[DX11COMPAT] pass-inspection ABI unavailable; "
                             "compat probe fails closed to stock fallback");
                }
                return nullptr;
            }

            // Ogre asks again on every draw of a material it has no technique
            // for, and never caches a null answer. Remember the declines here,
            // ahead of the ladder, which copies strings, builds a candidate
            // vector, makes three guarded calls and takes a mutex. An entry is
            // trusted only while the pointer still names the same material
            // (compared in place) with the same technique count, so a freed
            // and reused address or a reloaded material is judged afresh.
            struct DeclinedMiss
            {
                const void* material = nullptr;
                std::string scheme;
                unsigned short lod = 0;
                unsigned short techniqueCount = 0;
                std::string materialName;
            };
            thread_local std::unordered_multimap<size_t, DeclinedMiss> t_declined;
            constexpr size_t kDeclinedMissCap = 4096;

            const unsigned short techniqueCount = techApi.getNumTechniques(material);
            const size_t missKey =
                std::hash<std::string_view>()(std::string_view(schemeName)) ^
                (reinterpret_cast<size_t>(material) * 31u) ^ lodIndex;
            const auto range = t_declined.equal_range(missKey);
            for (auto it = range.first; it != range.second; ++it)
            {
                const DeclinedMiss& entry = it->second;
                if (entry.material != material || entry.lod != lodIndex ||
                    entry.scheme != schemeName)
                {
                    continue;
                }
                bool sameName = false;
                if (entry.techniqueCount == techniqueCount &&
                    GuardedResourceNameEquals(material, entry.materialName, &sameName) &&
                    sameName)
                {
                    return nullptr;
                }
                t_declined.erase(it);
                break;
            }

            std::string missedMaterialName;
            const bool skinningClone =
                GuardedCopyResourceName(material, &missedMaterialName) &&
                Dx11Compat::IsGpuSkinningClone(missedMaterialName);
            void* generated = nullptr;
            if (!skinningClone)
            {
                const Dx11Compat::VertexInputs inputs = ReadRenderableInputs(renderable);
                generated = RunDx11LegacyCompatLadder(
                    schemeName, material, lodIndex, config, techApi, inputs);
            }
            if (generated == nullptr)
            {
                DeclinedMiss entry;
                if (GuardedCopyResourceName(material, &entry.materialName))
                {
                    if (t_declined.size() >= kDeclinedMissCap)
                    {
                        t_declined.clear();
                    }
                    entry.material = material;
                    entry.scheme = schemeName;
                    entry.lod = lodIndex;
                    entry.techniqueCount = techniqueCount;
                    t_declined.emplace(missKey, std::move(entry));
                }
            }
            return generated;
        }

        // ---- DX11 draw-time shaderless guard --------------------------------
        //
        // D3D11RenderSystem::_render throws RenderingAPIException for a pass
        // with no vertex or no fragment program (D3D11 has no fixed
        // pipeline), and the exception unwinds the rest of the frame's render
        // queue. The scheme-miss ladder above only sees materials Ogre asks
        // handleSchemeNotFound about; a shaderless technique that IS the
        // active scheme's technique (for example a plain fixed-function
        // Default technique) is drawn directly and throws.
        //
        // This detours Ogre::SceneManager::renderSingleObject. A pass missing
        // either program is not drawn (it would only have thrown), logged once
        // per (material handle, state count) with [DX11DRAWGUARD], and queued
        // for one in-place compat conversion. The conversion runs from an
        // Ogre FrameListener's frameStarted, which Root fires before any scene
        // rendering, so no material changes inside the render queue.
        // Bookkeeping lives in include/dx11_draw_guard_policy.h (host-tested).
        //
        // [Fixes] DX11ShaderlessDrawGuard gates the detour; the conversion
        // also needs DX11LegacyMaterialCompat (per material, the same
        // effective config and exclusions as the scheme-miss path). Fails
        // closed: a missing export or an unexpected prologue (the Ogre
        // animation profiler's renderSingleObject observer claims the same
        // entry while profiler collection is active) leaves the guard off.

        using FnSceneManagerRenderSingleObject =
            void(__thiscall*)(void*, void*, const void*, bool, bool, const void*);
        using FnPassGetParent = void* (__thiscall*)(const void*);
        using FnTechniqueGetParent = void* (__thiscall*)(const void*);
        using FnPassGetIndex = unsigned short(__thiscall*)(const void*);
        using FnResourceGetHandle = unsigned long long(__thiscall*)(const void*);
        using FnResourceGetStateCount = size_t(__thiscall*)(const void*);
        using FnResourceManagerExistsByHandle =
            bool(__thiscall*)(void*, unsigned long long);
        using FnRootAddFrameListener = void(__thiscall*)(void*, void*);

        struct DrawGuardApi
        {
            FnPassHasVertexProgram hasVertexProgram = nullptr;
            FnPassHasFragmentProgram hasFragmentProgram = nullptr;
            FnPassGetParent passParent = nullptr;
            FnPassGetIndex passIndex = nullptr;
            FnTechniqueGetParent techniqueParent = nullptr;
            FnResourceGetHandle getHandle = nullptr;
            FnResourceGetStateCount getStateCount = nullptr;
            FnMaterialManagerGetSingletonPtr getMaterialManager = nullptr;
            FnResourceManagerExistsByHandle existsByHandle = nullptr;
            FnMaterialGetNumTechniques getNumTechniques = nullptr;
            FnMaterialGetTechnique getTechnique = nullptr;
            FnTechniqueGetSchemeName getSchemeName = nullptr;
        };

        // Written once by EnsureDx11DrawGuardInstalled before the detour is
        // live; read-only afterwards.
        DrawGuardApi g_drawGuardApi;
        InlineDetour32 g_drawGuardDetour;
        void* volatile g_drawGuardTrampoline = nullptr;
        std::atomic<bool> g_drawGuardHasPending { false };

        struct DrawGuardPending
        {
            void* material = nullptr;
            Dx11Compat::DrawGuardKey key;
            std::string name;
            Dx11Compat::VertexInputs inputs;
            bool logged = false;
            unsigned attempts = 0; // compat attempts made so far
        };

        struct DrawGuardState
        {
            std::mutex lock;
            Dx11Compat::DrawGuardLedger ledger;
            // Bounded by the ledger: one entry per new key at most.
            std::vector<DrawGuardPending> pending;
        };

        DrawGuardState& DrawGuard()
        {
            static DrawGuardState state;
            return state;
        }

        struct DrawGuardFacts
        {
            void* material = nullptr;
            void* technique = nullptr;
            unsigned long long handle = 0;
            size_t stateCount = 0;
            unsigned short passIndex = 0;
            unsigned short techniqueIndex = 0xFFFF;
        };

        __declspec(noinline) static bool GuardedReadDrawGuardFacts(
            const DrawGuardApi* api, const void* pass, DrawGuardFacts* out)
        {
            __try
            {
                out->passIndex = api->passIndex(pass);
                out->technique = api->passParent(pass);
                if (out->technique == nullptr)
                {
                    return false;
                }
                out->material = api->techniqueParent(out->technique);
                if (out->material == nullptr)
                {
                    return false;
                }
                out->handle = api->getHandle(out->material);
                out->stateCount = api->getStateCount(out->material);
                const unsigned short count = api->getNumTechniques(out->material);
                for (unsigned short t = 0; t < count; ++t)
                {
                    if (api->getTechnique(out->material, t) == out->technique)
                    {
                        out->techniqueIndex = t;
                        break;
                    }
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        __declspec(noinline) static bool GuardedCopyDrawGuardScheme(
            const DrawGuardApi* api, const void* technique, std::string* out)
        {
            __try
            {
                if (technique == nullptr || out == nullptr)
                {
                    return false;
                }
                *out = api->getSchemeName(technique);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // The material may have been destroyed between the skipped draw and
        // the frame boundary. Handles are never reused, so "a resource with
        // this handle still exists" means the pointer is still that material;
        // an unchanged state count means nobody reloaded it meanwhile.
        __declspec(noinline) static bool GuardedDrawGuardMaterialLive(
            const DrawGuardApi* api, const void* material,
            unsigned long long handle, uint32_t stateCount)
        {
            __try
            {
                void* manager = api->getMaterialManager();
                if (manager == nullptr || !api->existsByHandle(manager, handle))
                {
                    return false;
                }
                return static_cast<uint32_t>(api->getStateCount(material)) == stateCount;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Slow path: only reached for a draw that is being skipped. Allocates
        // only for a key the ledger has not seen.
        __declspec(noinline) void NoteDrawGuardSkip(const void* renderable,
                                                    const void* pass,
                                                    bool hasVertex,
                                                    bool hasFragment)
        {
            try
            {
                DrawGuardFacts facts;
                const bool identified =
                    GuardedReadDrawGuardFacts(&g_drawGuardApi, pass, &facts);
                Dx11Compat::DrawGuardKey key;
                if (identified)
                {
                    key.handle = facts.handle;
                    key.stateCount = static_cast<uint32_t>(facts.stateCount);
                }

                DrawGuardState& state = DrawGuard();
                Dx11Compat::DrawGuardDecision decision;
                {
                    std::lock_guard<std::mutex> guard(state.lock);
                    decision = state.ledger.NoteSkip(key);
                }
                if (decision.logCapReached)
                {
                    LogShimA(LogLevel::Warn, kLogTag,
                             "[DX11DRAWGUARD] log cap reached (%u lines, %u materials); "
                             "further shaderless draws are skipped without a line",
                             static_cast<unsigned>(Dx11Compat::DrawGuardLedger::kDefaultMaxLogLines),
                             static_cast<unsigned>(Dx11Compat::DrawGuardLedger::kDefaultMaxKeys));
                }
                if (!decision.isNew)
                {
                    return;
                }

                std::string name(kUnknownMaterial);
                std::string scheme;
                if (identified)
                {
                    std::string copied;
                    if (GuardedCopyResourceName(facts.material, &copied) && !copied.empty())
                    {
                        name = copied;
                    }
                    GuardedCopyDrawGuardScheme(&g_drawGuardApi, facts.technique, &scheme);
                }
                if (decision.log)
                {
                    char technique[16] = "?";
                    if (facts.techniqueIndex != 0xFFFF)
                    {
                        snprintf(technique, sizeof(technique), "%u",
                                 static_cast<unsigned>(facts.techniqueIndex));
                    }
                    LogShimA(LogLevel::Warn, kLogTag,
                             "[DX11DRAWGUARD] skipped shaderless draw material=%s "
                             "state=%u technique=%s scheme=%s pass=%u missing=%s",
                             name.c_str(), static_cast<unsigned>(key.stateCount),
                             technique, scheme.empty() ? "Default" : scheme.c_str(),
                             static_cast<unsigned>(facts.passIndex),
                             Dx11Compat::DrawGuardMissingPrograms(hasVertex, hasFragment));
                }
                if (!identified || name == kUnknownMaterial)
                {
                    // Nothing to convert; the draw stays skipped. Unidentified
                    // draws all share key {0,0}, so only the first one logs.
                    return;
                }

                DrawGuardPending entry;
                entry.material = facts.material;
                entry.key = key;
                entry.name = std::move(name);
                entry.inputs = ReadRenderableInputs(renderable);
                entry.logged = decision.log;
                {
                    std::lock_guard<std::mutex> guard(state.lock);
                    state.pending.push_back(std::move(entry));
                }
                g_drawGuardHasPending.store(true, std::memory_order_release);
            }
            catch (...)
            {
                // Never let bookkeeping throw into Ogre's render queue.
            }
        }

        void __fastcall DrawGuardRenderSingleObjectHook(void* sceneManager,
                                                        void* /*edx*/,
                                                        void* renderable,
                                                        const void* pass,
                                                        bool lightScissoringClipping,
                                                        bool doLightIteration,
                                                        const void* manualLightList)
        {
            // Names the material of the next soak-telemetry fence signal; one
            // branch when that diagnostic is off.
            SoakTelemetryNotePass(pass);
            // Fast path: two atomic loads and two exported one-line getters.
            if (pass != nullptr &&
                s_dx11GuardEnabled.load(std::memory_order_relaxed) &&
                s_detectedDx11Atomic.load(std::memory_order_relaxed))
            {
                const bool hasVertex = g_drawGuardApi.hasVertexProgram(pass);
                const bool hasFragment = g_drawGuardApi.hasFragmentProgram(pass);
                if (Dx11Compat::DrawGuardShouldSkip(hasVertex, hasFragment))
                {
                    NoteDrawGuardSkip(renderable, pass, hasVertex, hasFragment);
                    return;
                }
            }
            reinterpret_cast<FnSceneManagerRenderSingleObject>(g_drawGuardTrampoline)(
                sceneManager, renderable, pass, lightScissoringClipping,
                doLightIteration, manualLightList);
        }

        // One queued key, at the frame boundary. Fails closed: anything short
        // of a live, unchanged, eligible material leaves it alone, and its
        // draws keep being skipped silently.
        // Returns true when the entry should be queued again for a later frame
        // (the renderer was not ready yet); see DrawGuardShouldRetry.
        bool ResolveDrawGuardPending(DrawGuardPending& entry)
        {
            ++entry.attempts;
            std::string outcome;
            unsigned converted = 0;
            const Dx11Compat::CompatConfig config =
                Dx11Compat::EffectiveCompatConfigForMaterial(CurrentCompatConfig(),
                                                             entry.name);
            bool sameName = false;
            if (!config.compatEnabled)
            {
                outcome = "compat-disabled";
            }
            else if (Dx11Compat::IsGpuSkinningClone(entry.name))
            {
                outcome = "gpu-skinning-clone";
            }
            else if (!s_resourcesValidAtomic.load(std::memory_order_acquire) ||
                     !EnhancedResourcesAvailable())
            {
                outcome = "renderer-resources-unavailable";
            }
            else if (!GuardedDrawGuardMaterialLive(&g_drawGuardApi, entry.material,
                                                   entry.key.handle,
                                                   entry.key.stateCount) ||
                     !GuardedResourceNameEquals(entry.material, entry.name, &sameName) ||
                     !sameName)
            {
                outcome = "material-gone-or-reloaded";
            }
            else
            {
                converted = ConvertShaderlessSiblingTechniques(
                    entry.material, nullptr, config, entry.inputs, entry.name, &outcome);
            }

            if (converted == 0 && Dx11Compat::DrawGuardShouldRetry(outcome, entry.attempts))
            {
                return true;
            }
            if (!entry.logged)
            {
                return false;
            }
            if (converted > 0)
            {
                LogShimA(LogLevel::Info, kLogTag,
                         "[DX11DRAWGUARD] material=%s state=%u converted techniques=%u",
                         entry.name.c_str(), static_cast<unsigned>(entry.key.stateCount),
                         converted);
            }
            else
            {
                LogShimA(LogLevel::Warn, kLogTag,
                         "[DX11DRAWGUARD] material=%s state=%u declined reason=%s "
                         "attempts=%u; draws stay skipped",
                         entry.name.c_str(), static_cast<unsigned>(entry.key.stateCount),
                         outcome.c_str(), entry.attempts);
            }
            return false;
        }

        void DrainDrawGuardPending()
        {
            if (!g_drawGuardHasPending.exchange(false, std::memory_order_acq_rel))
            {
                return;
            }
            static bool s_firstDrainLogged = false;
            if (!s_firstDrainLogged)
            {
                s_firstDrainLogged = true;
                LogShimA(LogLevel::Info, kLogTag,
                         "[DX11DRAWGUARD] frameStarted drain active");
            }
            std::vector<DrawGuardPending> work;
            {
                std::lock_guard<std::mutex> guard(DrawGuard().lock);
                work.swap(DrawGuard().pending);
            }
            std::vector<DrawGuardPending> retry;
            for (DrawGuardPending& entry : work)
            {
                try
                {
                    if (ResolveDrawGuardPending(entry))
                    {
                        retry.push_back(std::move(entry));
                    }
                }
                catch (...)
                {
                    LogShimA(LogLevel::Warn, kLogTag,
                             "[DX11DRAWGUARD] material=%s conversion threw; draws stay skipped",
                             entry.name.c_str());
                }
            }
            if (!retry.empty())
            {
                std::lock_guard<std::mutex> guard(DrawGuard().lock);
                for (DrawGuardPending& entry : retry)
                {
                    DrawGuard().pending.push_back(std::move(entry));
                }
                g_drawGuardHasPending.store(true, std::memory_order_release);
            }
        }

        // Ogre::FrameListener, laid out to its 1.10 vtable: frameStarted,
        // frameRenderingQueued, frameEnded, virtual destructor (same shape as
        // gpu_skinning.cpp). Root fires frameStarted from renderOneFrame
        // before any scene rendering: the safe point for material edits.
        class DrawGuardFrameListener
        {
        public:
            virtual bool frameStarted(const void*)
            {
                DrainDrawGuardPending();
                return true;
            }
            virtual bool frameRenderingQueued(const void*) { return true; }
            virtual bool frameEnded(const void*) { return true; }
            virtual ~DrawGuardFrameListener() = default;
        };

        uint8_t* ResolveDrawGuardExportBody(void* proc)
        {
            auto* body = static_cast<uint8_t*>(proc);
            if (body != nullptr && body[0] == 0xE9) // incremental-link thunk
            {
                int32_t rel = 0;
                std::memcpy(&rel, body + 1, sizeof(rel));
                body = body + 5 + rel;
            }
            return body;
        }

        // Runs on the engine render thread from the setMaterialScheme hook.
        // Waits (one atomic load per call) for DX11 to be identified; on DX9
        // it never installs.
        void EnsureDx11DrawGuardInstalled()
        {
            static bool s_settled = false;
            static int s_attemptsLeft = 16;
            if (s_settled || !s_detectedDx11Atomic.load(std::memory_order_acquire))
            {
                return;
            }
            if (!s_dx11GuardEnabled.load(std::memory_order_acquire))
            {
                s_settled = true;
                LogShimA(LogLevel::Info, kLogTag,
                         "[DX11DRAWGUARD] disabled by configuration "
                         "([Fixes] DX11ShaderlessDrawGuard=0)");
                return;
            }

            const auto fail = [](const char* what) {
                s_settled = true;
                LogShimA(LogLevel::Warn, kLogTag,
                         "[DX11DRAWGUARD] not installed: %s; shaderless passes keep "
                         "the stock D3D11 behaviour",
                         what);
            };

            void* const renderSingleObject = ResolveOgreExport<void*>(
                "?renderSingleObject@SceneManager@Ogre@@MAEXPAVRenderable@2@PBVPass@2@"
                "_N2PBV?$HashedVector@PAVLight@Ogre@@@2@@Z");
            const FnRootGetSingletonPtr getRoot =
                ResolveOgreExport<FnRootGetSingletonPtr>("?getSingletonPtr@Root@Ogre@@SAPAV12@XZ");
            const FnRootAddFrameListener addFrameListener =
                ResolveOgreExport<FnRootAddFrameListener>(
                    "?addFrameListener@Root@Ogre@@QAEXPAVFrameListener@2@@Z");
            DrawGuardApi api;
            api.hasVertexProgram = ResolveOgreExport<FnPassHasVertexProgram>(
                "?hasVertexProgram@Pass@Ogre@@QBE_NXZ");
            api.hasFragmentProgram = ResolveOgreExport<FnPassHasFragmentProgram>(
                "?hasFragmentProgram@Pass@Ogre@@QBE_NXZ");
            api.passParent = ResolveOgreExport<FnPassGetParent>(
                "?getParent@Pass@Ogre@@QBEPAVTechnique@2@XZ");
            api.passIndex = ResolveOgreExport<FnPassGetIndex>("?getIndex@Pass@Ogre@@QBEGXZ");
            api.techniqueParent = ResolveOgreExport<FnTechniqueGetParent>(
                "?getParent@Technique@Ogre@@QBEPAVMaterial@2@XZ");
            // "UBE": both are virtual on Resource; Material overrides neither.
            api.getHandle = ResolveOgreExport<FnResourceGetHandle>(
                "?getHandle@Resource@Ogre@@UBE_KXZ");
            api.getStateCount = ResolveOgreExport<FnResourceGetStateCount>(
                "?getStateCount@Resource@Ogre@@UBEIXZ");
            api.getMaterialManager = ResolveOgreExport<FnMaterialManagerGetSingletonPtr>(
                "?getSingletonPtr@MaterialManager@Ogre@@SAPAV12@XZ");
            api.existsByHandle = ResolveOgreExport<FnResourceManagerExistsByHandle>(
                "?resourceExists@ResourceManager@Ogre@@UAE_N_K@Z");
            const OgreTechniqueApi& techApi = TechniqueApi();
            api.getNumTechniques = techApi.getNumTechniques;
            api.getTechnique = techApi.getTechnique;
            api.getSchemeName = techApi.getSchemeName;

            struct RequiredExport
            {
                const void* fn;
                const char* name;
            };
            const RequiredExport required[] = {
                { renderSingleObject, "SceneManager::renderSingleObject" },
                { reinterpret_cast<const void*>(getRoot), "Root::getSingletonPtr" },
                { reinterpret_cast<const void*>(addFrameListener), "Root::addFrameListener" },
                { reinterpret_cast<const void*>(api.hasVertexProgram), "Pass::hasVertexProgram" },
                { reinterpret_cast<const void*>(api.hasFragmentProgram), "Pass::hasFragmentProgram" },
                { reinterpret_cast<const void*>(api.passParent), "Pass::getParent" },
                { reinterpret_cast<const void*>(api.passIndex), "Pass::getIndex" },
                { reinterpret_cast<const void*>(api.techniqueParent), "Technique::getParent" },
                { reinterpret_cast<const void*>(api.getHandle), "Resource::getHandle" },
                { reinterpret_cast<const void*>(api.getStateCount), "Resource::getStateCount" },
                { reinterpret_cast<const void*>(api.getMaterialManager), "MaterialManager::getSingletonPtr" },
                { reinterpret_cast<const void*>(api.existsByHandle), "ResourceManager::resourceExists(handle)" },
                { reinterpret_cast<const void*>(api.getNumTechniques), "Material::getNumTechniques" },
                { reinterpret_cast<const void*>(api.getTechnique), "Material::getTechnique" },
                { reinterpret_cast<const void*>(api.getSchemeName), "Technique::getSchemeName" },
            };
            for (const RequiredExport& symbol : required)
            {
                if (symbol.fn == nullptr)
                {
                    const std::string what = std::string("missing export ") + symbol.name;
                    fail(what.c_str());
                    return;
                }
            }

            void* const root = getRoot();
            if (root == nullptr)
            {
                if (--s_attemptsLeft <= 0)
                {
                    fail("Ogre Root unavailable");
                }
                return;
            }

            g_drawGuardApi = api;
            // push ebp; mov ebp, esp; push -1 (checked on the GOG OgreMain.dll)
            static const uint8_t kRenderSingleObjectPrologue[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
            const uintptr_t target =
                reinterpret_cast<uintptr_t>(ResolveDrawGuardExportBody(renderSingleObject));
            if (!InstallInlineDetour32(g_drawGuardDetour, target,
                                       reinterpret_cast<void*>(&DrawGuardRenderSingleObjectHook),
                                       sizeof(kRenderSingleObjectPrologue),
                                       kRenderSingleObjectPrologue,
                                       sizeof(kRenderSingleObjectPrologue),
                                       &g_drawGuardTrampoline))
            {
                fail("renderSingleObject prologue unexpected or already patched (the "
                     "Ogre animation profiler's renderSingleObject observer claims it "
                     "while profiler collection is active)");
                return;
            }

            static DrawGuardFrameListener s_listener;
            addFrameListener(root, &s_listener);
            s_settled = true;
            LogShimA(LogLevel::Info, kLogTag,
                     "[DX11DRAWGUARD] installed: shaderless D3D11 passes are skipped in "
                     "SceneManager::renderSingleObject; compat conversion runs at frameStarted");
        }

        class EnhancedSchemeFallbackListener
        {
        public:
            // Ogre::MaterialManager::Listener vtable order in 1.10: virtual
            // destructor, handleSchemeNotFound, afterIlluminationPassesCreated,
            // beforeIlluminationPassesCleared. Both illumination hooks return
            // bool ("notification handled") in 1.10, not void; declaring them
            // keeps this object's vtable the right shape even though Ogre only
            // calls them for runtime-generated techniques.
            virtual ~EnhancedSchemeFallbackListener() {}

            virtual void* handleSchemeNotFound(unsigned short /*schemeIndex*/,
                                               const std::string& schemeName,
                                               void* originalMaterial,
                                               unsigned short lodIndex,
                                               const void* renderable)
            {
                void* base = ResolveBaseSchemeTechnique(schemeName,
                                                        originalMaterial,
                                                        lodIndex);
                if (base != nullptr)
                {
                    ProbeState().nativeSupported.fetch_add(
                        1, std::memory_order_relaxed);
                    return base;
                }
                // No supported technique exists: DX11 legacy compatibility
                // ladder (fixed function + known SM2/SM3 families). The probe
                // may synthesize one cached SM4 Technique and return it
                // directly, matching Ogre RTSS's handleSchemeNotFound pattern.
                return ProbeDx11LegacyCompat(schemeName, originalMaterial,
                                             lodIndex, renderable);
            }

            virtual bool afterIlluminationPassesCreated(void* /*technique*/)
            {
                return false;
            }

            virtual bool beforeIlluminationPassesCleared(void* /*technique*/)
            {
                return false;
            }
        };

        bool InstallEnhancedSchemeFallbackListener()
        {
            const FnMaterialManagerGetSingletonPtr getMaterialManager =
                ResolveOgreExport<FnMaterialManagerGetSingletonPtr>(
                    "?getSingletonPtr@MaterialManager@Ogre@@SAPAV12@XZ");
            const FnMaterialManagerAddListener addListener =
                ResolveOgreExport<FnMaterialManagerAddListener>(
                    "?addListener@MaterialManager@Ogre@@UAEXPAVListener@12@ABV?"
                    "$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
            if (getMaterialManager == nullptr || addListener == nullptr ||
                !TechniqueApi().Valid())
            {
                return false;
            }

            void* const materialManager = getMaterialManager();
            if (materialManager == nullptr)
            {
                return false;
            }

            static EnhancedSchemeFallbackListener s_listener;
            // A blank scheme name registers a GENERIC listener. Ogre consults
            // scheme-specific listeners first, then the generic list, taking the
            // first non-null technique -- so this adds to the chain rather than
            // displacing anything the game or a mod installed.
            const std::string anyScheme;
            addListener(materialManager, &s_listener, anyScheme);

            // Ogre's Root and ResourceGroupManager are definitely up by
            // the time MaterialManager hands out a singleton, so this is
            // the earliest safe point to register OpenShim's own payload.
            // Idempotent: it runs at most once per process.
            EnsureEnhancedResourceGroup();
            return true;
        }

        void EnsureEnhancedSchemeFallbackInstalled()
        {
            static bool s_settled = false;
            if (s_settled)
            {
                return;
            }

            if (!s_enhancedSchemeFallbackEnabled.load(std::memory_order_acquire))
            {
                s_settled = true;
                LogShimA(LogLevel::Info, kLogTag,
                         "enhanced scheme fallback disabled by configuration");
                return;
            }

            // Bounded retry, then settle for good. This runs from the engine's
            // ~1 Hz settings-reassert loop; a resolve-if-null retry with no
            // latch would re-probe a bad export name for the life of the
            // process. The budget only covers the window where Ogre's
            // MaterialManager singleton might not exist yet.
            static int s_attemptsLeft = 16;
            if (InstallEnhancedSchemeFallbackListener())
            {
                s_settled = true;
                LogShimA(LogLevel::Info, kLogTag,
                         "enhanced scheme fallback installed "
                         "(en-/og- scheme miss resolves to the base technique)");
                return;
            }

            if (--s_attemptsLeft <= 0)
            {
                s_settled = true;
                LogShimA(LogLevel::Warn, kLogTag,
                         "enhanced scheme fallback unavailable; materials without "
                         "enhanced techniques keep Ogre's first-technique fallback");
            }
        }

        // Legacy BZ 1.5 TRN visual state (FogBreak, ShadowLuma, GroundFog, Wave)
        // updated from any thread on .trn opens and synced to Ogre
        // GpuSharedParameters on the engine thread.
        SRWLOCK s_legacyTrnLock = SRWLOCK_INIT;
        LegacyTrnVisuals s_legacyTrn{};
        // World XZ -> wave mask corner position (scaleX, offsetX, scaleZ,
        // offsetZ); all zero when this map has no wave mask.
        float s_waveMap[4] = {};
        std::atomic<uint32_t> s_legacyTrnEpoch{1u};
        uint32_t s_appliedLegacyTrnEpoch = 0u;
        bool s_glowSuppressedByRetro = false;

        bool SetGlowCompositorEnabled(void* viewport, bool enabled);

        using FnGpuProgramMgrSingletonPtr = void* (__cdecl*)();
        using FnGpuProgramMgrGetSharedParams =
            OgreSharedParams* (__thiscall*)(const void*, OgreSharedParams*, const std::string&);
        // GpuSharedParameters::setNamedConstant(const String&, const float*, size_t):
        // looks the name up in the block's definitions, copies at most
        // elementSize * arraySize floats and ignores names the block lacks, so
        // a DLL/renderer-asset version drift cannot write past the buffer.
        // (floatBufferSize in getConstantDefinitions() stays 0 for shared
        // params in Ogre 1.10, so it cannot bound a raw getFloatPointer copy.)
        using FnGpuSharedParamsSetNamedFloats =
            void(__thiscall*)(void*, const std::string&, const float*, size_t);
        // getFloatPointer(0), read back once per map for the log only.
        using FnGpuSharedParamsGetFloatPtr = const float* (__thiscall*)(void*, size_t);

        __declspec(noinline) static bool GuardedGetSharedParams(
            FnGpuProgramMgrGetSharedParams fn,
            const void* mgr,
            OgreSharedParams* out,
            const std::string* name)
        {
            __try
            {
                if (fn == nullptr || mgr == nullptr || out == nullptr || name == nullptr)
                    return false;
                fn(mgr, out, *name);
                return out->rep != nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                if (out != nullptr)
                    *out = {};
                return false;
            }
        }

        __declspec(noinline) static bool GuardedSetSharedFloat4(
            FnGpuSharedParamsSetNamedFloats setNamed,
            void* sharedParams,
            const std::string* name,
            const float* values)
        {
            __try
            {
                if (setNamed == nullptr || sharedParams == nullptr || name == nullptr || values == nullptr)
                    return false;
                setNamed(sharedParams, *name, values, 4);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        __declspec(noinline) static bool GuardedReadSharedFloats(
            FnGpuSharedParamsGetFloatPtr getFloatPtr,
            void* sharedParams,
            float* out,
            size_t count)
        {
            __try
            {
                if (getFloatPtr == nullptr || sharedParams == nullptr || out == nullptr)
                    return false;
                const float* src = getFloatPtr(sharedParams, 0);
                if (src == nullptr)
                    return false;
                std::memcpy(out, src, count * sizeof(float));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ApplyLegacyTrnSharedParams(const LegacyTrnVisuals& trn, const float (&waveMap)[4])
        {
            static const auto getMgr = ResolveOgreExport<FnGpuProgramMgrSingletonPtr>(
                "?getSingletonPtr@GpuProgramManager@Ogre@@SAPAV12@XZ");
            static const auto getShared = ResolveOgreExport<FnGpuProgramMgrGetSharedParams>(
                "?getSharedParameters@GpuProgramManager@Ogre@@UBE?AV?$SharedPtr@VGpuSharedParameters@Ogre@@@2@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z");
            static const auto setNamed = ResolveOgreExport<FnGpuSharedParamsSetNamedFloats>(
                "?setNamedConstant@GpuSharedParameters@Ogre@@QAEXABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@PBMI@Z");
            static const auto getFloatPtr = ResolveOgreExport<FnGpuSharedParamsGetFloatPtr>(
                "?getFloatPointer@GpuSharedParameters@Ogre@@QAEPAMI@Z");

            if (getMgr == nullptr || getShared == nullptr || setNamed == nullptr)
                return false;

            const void* mgr = getMgr();
            if (mgr == nullptr)
                return false;

            // Writes each float4 by its shared_param_named name (one name per
            // 4 floats of data, in order).
            auto writeBlock = [&](const char* rawName, std::initializer_list<const char*> params,
                                  const float* data) -> bool {
                const std::string name(rawName);
                OgreSharedParams sp{};
                if (!GuardedGetSharedParams(getShared, mgr, &sp, &name))
                    return false;
                bool ok = true;
                size_t offset = 0;
                for (const char* param : params)
                {
                    const std::string paramName(param);
                    ok = GuardedSetSharedFloat4(setNamed, sp.rep, &paramName, data + offset) && ok;
                    offset += 4;
                }
                // Read the block back (the definitions sit in declaration
                // order from float 0), so the log shows what the shaders get.
                float readBack[8] = {};
                if (offset <= 8 && GuardedReadSharedFloats(getFloatPtr, sp.rep, readBack, offset))
                {
                    LogShimA(LogLevel::Info, kLogTag,
                             "legacy TRN shared params %s: %.2f %.2f %.2f %.2f | %.2f %.2f %.2f %.2f",
                             rawName,
                             static_cast<double>(readBack[0]), static_cast<double>(readBack[1]),
                             static_cast<double>(readBack[2]), static_cast<double>(readBack[3]),
                             static_cast<double>(readBack[4]), static_cast<double>(readBack[5]),
                             static_cast<double>(readBack[6]), static_cast<double>(readBack[7]));
                }
                ReleaseSharedParams(sp);
                return ok;
            };
            // OSE_RetroBaseParams: ogRetroParams (fogBreak, shadowLuma, 0, 0)
            const float baseData[4] = {
                trn.fogBreak,
                trn.shadowLuma,
                0.0f,
                0.0f,
            };
            const bool baseOk = writeBlock("OSE_RetroBaseParams", {"ogRetroParams"}, baseData);

            // OSE_RetroTerrainParams: ogRetroParams (4) + ogGroundFog (4)
            const float terrainData[8] = {
                trn.fogBreak,
                0.0f,
                0.0f,
                0.0f,
                trn.groundFogTop,
                trn.groundFogBottom,
                trn.groundFogStart,
                trn.groundFogEnabled ? 1.0f : 0.0f,
            };
            const bool terrainOk = writeBlock("OSE_RetroTerrainParams", {"ogRetroParams", "ogGroundFog"}, terrainData);

            // OSE_LegacyTerrainWaveParams: ogWaveConfig (4) + ogWaveMap (4).
            // The terrain vertex shader reads the corner mask (VS t40, Direct3D
            // 11 only) by world position; elsewhere nothing is bound and the
            // sampled weight is 0.
            const bool waveOn = waveMap[0] != 0.0f; // scale is 1/20 when a mask exists
            const float waveData[8] = {
                waveOn ? 1.0f : 0.0f, // enabled
                1.0f,                 // BZ 1.5 WaveTable amplitude (1.0 world unit)
                0.0f,
                0.0f,
                waveMap[0],
                waveMap[1],
                waveMap[2],
                waveMap[3],
            };
            const bool waveOk = writeBlock("OSE_LegacyTerrainWaveParams", {"ogWaveConfig", "ogWaveMap"}, waveData);

            return baseOk || terrainOk || waveOk;
        }

        void SyncLegacyTrnSharedParamsIfDirty()
        {
            const uint32_t epoch = s_legacyTrnEpoch.load(std::memory_order_acquire);
            if (epoch == s_appliedLegacyTrnEpoch)
                return;

            LegacyTrnVisuals trnCopy{};
            float waveMapCopy[4] = {};
            AcquireSRWLockShared(&s_legacyTrnLock);
            trnCopy = s_legacyTrn;
            std::memcpy(waveMapCopy, s_waveMap, sizeof(waveMapCopy));
            ReleaseSRWLockShared(&s_legacyTrnLock);

            if (ApplyLegacyTrnSharedParams(trnCopy, waveMapCopy))
            {
                s_appliedLegacyTrnEpoch = epoch;
            }
        }

        void __fastcall ViewportSetMaterialSchemeHookImpl(void* viewport,
                                                          void* /*edx*/,
                                                          const std::string* scheme)
        {
            const FnViewportSetMaterialScheme original = OriginalSetMaterialSchemeFromIat();

            // The engine calls this from its own render thread, both on
            // viewport creation and from its settings-apply paths, which is
            // exactly where Ogre state may be touched safely.
            s_engineThreadId.store(GetCurrentThreadId(), std::memory_order_release);
            EnsureEnhancedSchemeFallbackInstalled();
            EnsureNativeInputGuards();
            EnsureDx11DrawGuardInstalled();

            const char* incomingRaw = (scheme != nullptr) ? scheme->c_str() : "";
            const std::string_view incoming(incomingRaw);

            if (IsModernMaterialScheme(incoming))
            {
                RememberModernBase(incoming);
                s_seenTierMask.fetch_or(SchemePrune::TierBitFromEngineScheme(incoming),
                                        std::memory_order_acq_rel);
            }

            const Profile effective = static_cast<Profile>(
                s_effectiveProfileAtomic.load(std::memory_order_acquire));

            bool rewritten = false;
            std::string finalScheme;

            if ((effective == Profile::Enhanced || effective == Profile::Retro) &&
                !incoming.empty())
            {
                // Fail open: foreign/custom schemes pass through untouched so
                // Workshop material scripts keep their own technique selection.
                // Only engine-native modern bases and our own prefixes carry
                // the policy prefix.
                const bool oursOrNative =
                    IsModernMaterialScheme(incoming) ||
                    incoming.starts_with("en-") ||
                    incoming.starts_with("og-");
                if (oursOrNative)
                {
                    const std::string_view modernBase =
                        NormalizeModernMaterialScheme(incoming, LastModernBase());
                    char buffer[48] = {};
                    if (BuildMaterialSchemeForProfile(effective, modernBase,
                                                      buffer, sizeof(buffer)))
                    {
                        finalScheme.assign(buffer);
                        rewritten = (finalScheme != incoming);
                    }
                }
            }

            {
                const std::string_view drawn = rewritten ? std::string_view(finalScheme) : incoming;
                if (IsModernMaterialScheme(SchemePrune::StripFamily(drawn)))
                {
                    s_seenFamilyMask.fetch_or(SchemePrune::FamilyBit(drawn), std::memory_order_acq_rel);
                }
            }

            if (original != nullptr)
            {
                if (rewritten)
                {
                    // One line per distinct final scheme, not per call. Two
                    // viewports on different schemes alternate, so a single
                    // "last logged" slot re-logged every call (~355 each).
                    static std::unordered_set<std::string> s_logged;
                    if (s_logged.size() < 64 && s_logged.insert(finalScheme).second)
                    {
                        LogShimA(LogLevel::Info, kLogTag,
                                 "scheme rewrite incoming=%hs final=%hs",
                                 incomingRaw,
                                 finalScheme.c_str());
                    }
                    original(viewport, finalScheme);
                }
                else if (scheme != nullptr)
                {
                    original(viewport, *scheme);
                }
                else
                {
                    original(viewport, std::string());
                }
            }

            SyncLegacyTrnSharedParamsIfDirty();

            if (effective == Profile::Retro && rewritten)
            {
                // Re-assert Glow suppression immediately on viewport
                // rebuilds so Retro never flashes stock bloom.
                SetGlowCompositorEnabled(viewport, false);
                s_glowSuppressedByRetro = true;
            }

            // Deferred-profile drain. Ogre state must only be mutated from the
            // game/render thread, so off-thread requesters (backend observation,
            // companion bridge) publish s_reapplyPending and THIS hook — which
            // the engine invokes on its own thread via the ~1 Hz settings-
            // reassert loop and viewport creation — performs the actual
            // viewport/compositor application here. The reapply path calls
            // Ogre exports directly (not this IAT site), so no recursion.
            //
            // Snapshot BEFORE consuming: everything published up to now is
            // covered by this pass. A publish racing in after the snapshot is
            // simply drained by the next call instead (under-report, never
            // over-report).
            if (s_reapplyPending.exchange(false, std::memory_order_acq_rel))
            {
                const uint64_t coveredEpoch = s_applyTracker.SnapshotPublished();
                if (ReapplyEffectiveProfileToViewports("deferred apply"))
                {
                    s_applyTracker.MarkApplied(coveredEpoch);
                }
                else
                {
                    // No viewport yet: keep the request for the next call
                    // rather than dropping it.
                    s_reapplyPending.store(true, std::memory_order_release);
                }
            }
        }

        void __fastcall ViewportSetMaterialSchemeHookForward(void* viewport,
                                                             void* edx,
                                                             const std::string* scheme)
        {
            ViewportSetMaterialSchemeHookImpl(viewport, edx, scheme);
        }

        bool InstallSchemeTakeover()
        {
            if (s_schemeTakeoverInstalled.load(std::memory_order_acquire))
            {
                return true;
            }
            if (!SchemeTakeoverAddressesBound())
            {
                return false;
            }

            // Verify every site before writing anything: a partially applied
            // takeover would be worse than none.
            for (const SchemeCallSite& site : kSchemeCallSites)
            {
                uint8_t bytes[6] = {};
                SIZE_T read = 0;
                if (!ReadProcessMemory(GetCurrentProcess(),
                                       reinterpret_cast<const void*>(site.address),
                                       bytes, sizeof(bytes), &read) ||
                    read != sizeof(bytes))
                {
                    LogShimA(LogLevel::Warn, kLogTag,
                             "scheme takeover skipped: unreadable call site 0x%08X (%s)",
                             static_cast<uint32_t>(site.address), site.identity);
                    return false;
                }
                const uint32_t disp = *reinterpret_cast<const uint32_t*>(bytes + 2);
                const uint32_t expectedDisp =
                    static_cast<uint32_t>(g_ViewportSetMaterialSchemeIat);
                if (bytes[0] != 0xFF || bytes[1] != 0x15 || disp != expectedDisp)
                {
                    LogShimA(LogLevel::Warn, kLogTag,
                             "scheme takeover skipped: identity mismatch at 0x%08X "
                             "(%02X %02X disp=0x%08X expected=0x%08X) %s",
                             static_cast<uint32_t>(site.address),
                             bytes[0], bytes[1], disp, expectedDisp, site.identity);
                    return false;
                }
            }

            const void* operandValue =
                reinterpret_cast<const void*>(&s_hookTrampolinePtr);

            constexpr size_t kSchemeCallSiteCount =
                sizeof(kSchemeCallSites) / sizeof(kSchemeCallSites[0]);

            // Phase 1: make EVERY site writable before touching ANY bytes. A
            // protection failure past the first site must not leave earlier
            // sites redirected while later ones still call the import table
            // (the partial-ownership state this function exists to prevent).
            DWORD oldProtect[kSchemeCallSiteCount] = {};
            size_t protectedCount = 0;
            for (; protectedCount < kSchemeCallSiteCount; ++protectedCount)
            {
                const SchemeCallSite& site = kSchemeCallSites[protectedCount];
                uint8_t* target = reinterpret_cast<uint8_t*>(site.address);
                if (!VirtualProtect(target, 6, PAGE_EXECUTE_READWRITE,
                                    &oldProtect[protectedCount]))
                {
                    LogShimA(LogLevel::Warn, kLogTag,
                             "scheme takeover skipped: VirtualProtect failed at 0x%08X err=%lu",
                             static_cast<uint32_t>(site.address),
                             static_cast<unsigned long>(GetLastError()));
                    break;
                }
            }
            if (protectedCount < kSchemeCallSiteCount)
            {
                // Nothing was written yet; undo the protections already taken.
                for (size_t i = 0; i < protectedCount; ++i)
                {
                    DWORD ignored = 0;
                    VirtualProtect(reinterpret_cast<uint8_t*>(
                                       kSchemeCallSites[i].address),
                                   6, oldProtect[i], &ignored);
                }
                return false;
            }

            // Phase 2: every target page is writable, so these writes cannot
            // fail on protection; no partial-write rollback is possible.
            // Keep FF 15; replace only the displacement so the instruction
            // calls through our pointer cell instead of the import table.
            // The IAT entry stays pristine and remains how we invoke the
            // real function from inside the hook.
            for (const SchemeCallSite& site : kSchemeCallSites)
            {
                uint8_t* target = reinterpret_cast<uint8_t*>(site.address);
                std::memcpy(target + 2, &operandValue, sizeof(operandValue));
                FlushInstructionCache(GetCurrentProcess(), target + 2,
                                      sizeof(operandValue));
                LogShimA(LogLevel::Info, kLogTag,
                         "scheme takeover installed at 0x%08X (%s)",
                         static_cast<uint32_t>(site.address), site.identity);
            }

            // Phase 3: restore the original page protections.
            for (size_t i = 0; i < kSchemeCallSiteCount; ++i)
            {
                DWORD ignored = 0;
                VirtualProtect(reinterpret_cast<uint8_t*>(
                                   kSchemeCallSites[i].address),
                               6, oldProtect[i], &ignored);
            }

            s_schemeTakeoverInstalled.store(true, std::memory_order_release);
            return true;
        }

        // ---- active-viewport application API --------------------------------
        //
        // Export resolution and SEH-free wrappers; the guarded cores live in
        // small noinline POD-only functions below.

        struct OgreViewportApi
        {
            FnVpGetScheme getScheme = nullptr;
            FnVpSetScheme setScheme = nullptr;
            FnRootGetSingletonPtr rootSingleton = nullptr;
            FnRootGetRenderSystem getRenderSystem = nullptr;
            FnRsGetViewport rsGetViewport = nullptr;
            FnRootGetAutoWindow getAutoWindow = nullptr;
            FnRtGetNumViewports rtGetNumViewports = nullptr;
            FnRtGetViewport rtGetViewport = nullptr;
            FnVpGetTarget vpGetTarget = nullptr;
            FnCompositorGetSingletonPtr compositorSingleton = nullptr;
            FnCompositorSetEnabled compositorSetEnabled = nullptr;
            bool attempted = false;
        };

        OgreViewportApi g_ogreViewportApi;

        void EnsureOgreViewportApi()
        {
            if (g_ogreViewportApi.attempted)
            {
                return;
            }
            g_ogreViewportApi.attempted = true;

            g_ogreViewportApi.getScheme = ResolveOgreExport<FnVpGetScheme>(
                "?getMaterialScheme@Viewport@Ogre@@QBEABV?$basic_string@DU?$char_traits@D@std@@"
                "V?$allocator@D@2@@std@@XZ");
            g_ogreViewportApi.setScheme = ResolveOgreExport<FnVpSetScheme>(
                "?setMaterialScheme@Viewport@Ogre@@QAEXABV?$basic_string@DU?$char_traits@D@std@@"
                "V?$allocator@D@2@@std@@@Z");
            g_ogreViewportApi.rootSingleton =
                ResolveOgreExport<FnRootGetSingletonPtr>("?getSingletonPtr@Root@Ogre@@SAPAV12@XZ");
            g_ogreViewportApi.getRenderSystem =
                ResolveOgreExport<FnRootGetRenderSystem>("?getRenderSystem@Root@Ogre@@QAEPAVRenderSystem@2@XZ");
            g_ogreViewportApi.rsGetViewport =
                ResolveOgreExport<FnRsGetViewport>("?_getViewport@RenderSystem@Ogre@@UAEPAVViewport@2@XZ");
            g_ogreViewportApi.getAutoWindow =
                ResolveOgreExport<FnRootGetAutoWindow>("?getAutoCreatedWindow@Root@Ogre@@QAEPAVRenderWindow@2@XZ");
            g_ogreViewportApi.rtGetNumViewports =
                ResolveOgreExport<FnRtGetNumViewports>("?getNumViewports@RenderTarget@Ogre@@UBEGXZ");
            g_ogreViewportApi.rtGetViewport =
                ResolveOgreExport<FnRtGetViewport>("?getViewport@RenderTarget@Ogre@@UAEPAVViewport@2@G@Z");
            g_ogreViewportApi.vpGetTarget =
                ResolveOgreExport<FnVpGetTarget>("?getTarget@Viewport@Ogre@@QBEPAVRenderTarget@2@XZ");
            g_ogreViewportApi.compositorSingleton =
                ResolveOgreExport<FnCompositorGetSingletonPtr>("?getSingletonPtr@CompositorManager@Ogre@@SAPAV12@XZ");
            g_ogreViewportApi.compositorSetEnabled =
                ResolveOgreExport<FnCompositorSetEnabled>(
                    "?setCompositorEnabled@CompositorManager@Ogre@@QAEXPAVViewport@2@"
                    "ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@_N@Z");

            LogShimA(LogLevel::Info, kLogTag,
                     "ogre viewport api resolved: scheme=%d set=%d root=%d compositor=%d",
                     g_ogreViewportApi.getScheme ? 1 : 0,
                     g_ogreViewportApi.setScheme ? 1 : 0,
                     (g_ogreViewportApi.rootSingleton && g_ogreViewportApi.getRenderSystem &&
                      g_ogreViewportApi.rsGetViewport) ? 1 : 0,
                     (g_ogreViewportApi.compositorSingleton &&
                      g_ogreViewportApi.compositorSetEnabled) ? 1 : 0);
        }

        __declspec(noinline) static bool GuardedReadViewportScheme(
            FnVpGetScheme fn, void* viewport, std::string* out)
        {
            __try
            {
                *out = fn(viewport);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ReadViewportScheme(void* viewport, std::string& out)
        {
            EnsureOgreViewportApi();
            if (viewport == nullptr || g_ogreViewportApi.getScheme == nullptr)
            {
                return false;
            }
            return GuardedReadViewportScheme(
                g_ogreViewportApi.getScheme, viewport, &out);
        }

        __declspec(noinline) static bool GuardedWriteViewportScheme(
            FnVpSetScheme fn, void* viewport, const std::string* scheme)
        {
            __try
            {
                fn(viewport, *scheme);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                LogShimA(LogLevel::Warn, kLogTag,
                         "setMaterialScheme crashed viewport=%p", viewport);
                return false;
            }
        }

        bool WriteViewportScheme(void* viewport, const std::string& scheme)
        {
            EnsureOgreViewportApi();
            if (viewport == nullptr || g_ogreViewportApi.setScheme == nullptr)
            {
                return false;
            }
            return GuardedWriteViewportScheme(
                g_ogreViewportApi.setScheme, viewport, &scheme);
        }

        __declspec(noinline) static bool GuardedSetCompositorEnabled(
            FnCompositorSetEnabled fn, void* manager, void* viewport,
            const std::string* name, int enabled)
        {
            __try
            {
                fn(manager, viewport, *name, enabled != 0);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool SetGlowCompositorEnabled(void* viewport, bool enabled)
        {
            EnsureOgreViewportApi();
            if (viewport == nullptr || g_ogreViewportApi.compositorSingleton == nullptr ||
                g_ogreViewportApi.compositorSetEnabled == nullptr)
            {
                return false;
            }
            void* manager = g_ogreViewportApi.compositorSingleton();
            if (manager == nullptr)
            {
                return false;
            }
            static const std::string glowName("Glow");
            return GuardedSetCompositorEnabled(
                g_ogreViewportApi.compositorSetEnabled, manager, viewport,
                &glowName, enabled ? 1 : 0);
        }

        __declspec(noinline) static void* GuardedGetCurrentViewport(
            FnRootGetSingletonPtr rootSingleton,
            FnRootGetRenderSystem getRenderSystem,
            FnRsGetViewport rsGetViewport)
        {
            __try
            {
                void* root = (rootSingleton != nullptr) ? rootSingleton() : nullptr;
                if (root == nullptr || getRenderSystem == nullptr || rsGetViewport == nullptr)
                {
                    return nullptr;
                }
                void* renderSystem = getRenderSystem(root);
                return (renderSystem != nullptr) ? rsGetViewport(renderSystem) : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        __declspec(noinline) static void* GuardedGetAutoWindow(
            FnRootGetSingletonPtr rootSingleton, FnRootGetAutoWindow getAutoWindow)
        {
            __try
            {
                void* root = (rootSingleton != nullptr) ? rootSingleton() : nullptr;
                return (root != nullptr && getAutoWindow != nullptr) ? getAutoWindow(root) : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        __declspec(noinline) static void* GuardedGetViewportTarget(
            FnVpGetTarget vpGetTarget, void* viewport)
        {
            __try
            {
                return (viewport != nullptr && vpGetTarget != nullptr) ? vpGetTarget(viewport) : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        // Every viewport on a render target, walked the way the engine's own
        // settings loop does (getNumViewports / getViewport(i)).
        __declspec(noinline) static size_t GuardedGetTargetViewports(
            FnRtGetNumViewports getNum, FnRtGetViewport getViewport, void* target,
            void** out, size_t capacity)
        {
            size_t count = 0;
            __try
            {
                if (target == nullptr || getNum == nullptr || getViewport == nullptr)
                {
                    return 0;
                }
                const unsigned short total = getNum(target);
                for (unsigned short i = 0; i < total && count < capacity; ++i)
                {
                    out[count++] = getViewport(target, i);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            return count;
        }

        size_t CollectActiveViewports(void** outViewports, size_t capacity)
        {
            EnsureOgreViewportApi();
            size_t count = 0;
            auto addUnique = [&](void* viewport)
            {
                if (viewport == nullptr)
                {
                    return;
                }
                for (size_t i = 0; i < count; ++i)
                {
                    if (outViewports[i] == viewport)
                    {
                        return;
                    }
                }
                if (count < capacity)
                {
                    outViewports[count++] = viewport;
                }
            };

            void* current = GuardedGetCurrentViewport(
                g_ogreViewportApi.rootSingleton,
                g_ogreViewportApi.getRenderSystem,
                g_ogreViewportApi.rsGetViewport);
            addUnique(current);
            // The render system's current viewport is only the one it last
            // rendered (outside a frame that can be an overlay pass), so walk
            // the game window and that viewport's own target as well.
            void* window = GuardedGetAutoWindow(g_ogreViewportApi.rootSingleton,
                                                g_ogreViewportApi.getAutoWindow);
            void* currentTarget = GuardedGetViewportTarget(g_ogreViewportApi.vpGetTarget, current);
            for (void* target : { window, currentTarget == window ? nullptr : currentTarget })
            {
                void* found[8] = {};
                const size_t n = GuardedGetTargetViewports(
                    g_ogreViewportApi.rtGetNumViewports, g_ogreViewportApi.rtGetViewport,
                    target, found, 8);
                for (size_t i = 0; i < n; ++i)
                {
                    addUnique(found[i]);
                }
            }
            return count;
        }

        // The engine sets its viewport scheme once at graphics init and not
        // again until the mission. When graphics init beats the patch thread,
        // the takeover misses that call: no quality tier is recorded, so the
        // import prune stays off while Modable parses and every material keeps
        // all of its base's techniques (about 1.4 GB in a large mod, enough to
        // run a 32-bit game out of memory). Pass the scheme each viewport
        // already has through the hook. Runs on the engine thread, between
        // parses, where the hook's own first call normally lands.
        void ReplayMissedViewportSchemes()
        {
            if (s_seenTierMask.load(std::memory_order_acquire) != 0 ||
                !s_schemeTakeoverInstalled.load(std::memory_order_acquire))
            {
                return;
            }
            void* viewports[8] = {};
            const size_t count = CollectActiveViewports(viewports, 8);
            size_t replayed = 0;
            for (size_t i = 0; i < count; ++i)
            {
                std::string scheme;
                if (ReadViewportScheme(viewports[i], scheme) && IsModernMaterialScheme(scheme))
                {
                    ViewportSetMaterialSchemeHookImpl(viewports[i], nullptr, &scheme);
                    ++replayed;
                }
            }
            LogShimA(LogLevel::Info, kLogTag,
                     "scheme takeover missed the engine's first call; replayed %zu of %zu viewports "
                     "before Modable parsing (tiers=0x%X)",
                     replayed, count, s_seenTierMask.load(std::memory_order_acquire));
        }
    } // anonymous namespace

    bool AreEnhancedResourcesReady()
    {
        return EnhancedResourcesAvailable();
    }

    uint32_t SeenQualityTierMask()
    {
        return s_seenTierMask.load(std::memory_order_acquire);
    }

    uint32_t SeenSchemeFamilyMask()
    {
        return s_seenFamilyMask.load(std::memory_order_acquire);
    }

    // Applies the effective profile immediately when called on the engine's
    // render thread. The pending flag stays set: the next scheme-hook drain
    // reapplies idempotently, so an off-thread publish racing this one is
    // still covered.
    static void ApplyNowOnEngineThread(const char* context)
    {
        const DWORD engine = s_engineThreadId.load(std::memory_order_acquire);
        if (engine == 0 || engine != GetCurrentThreadId() ||
            !s_schemeTakeoverInstalled.load(std::memory_order_acquire))
        {
            return;
        }
        const uint64_t coveredEpoch = s_applyTracker.SnapshotPublished();
        if (ReapplyEffectiveProfileToViewports(context))
        {
            s_applyTracker.MarkApplied(coveredEpoch);
        }
    }

    // Returns true when at least one active viewport was found and processed;
    // false means "nothing to apply to" (the request stays deferred from the
    // ABI's point of view).
    bool ReapplyEffectiveProfileToViewports(const char* context)
    {
        void* viewports[8] = {};
        const size_t count = CollectActiveViewports(viewports, 8);
        if (count == 0)
        {
            return false;
        }

        const Profile effective = static_cast<Profile>(
            s_effectiveProfileAtomic.load(std::memory_order_acquire));
        // Retro owns the Glow compositor's off state and re-asserts it because
        // the engine re-enables Glow when it rebuilds a viewport. Any other
        // profile only restores what Retro suppressed; the engine's own state
        // is otherwise left alone, like a foreign scheme. Runs on the engine
        // thread (the deferred apply inside the scheme hook).
        SyncLegacyTrnSharedParamsIfDirty();
        const GlowAction glowAction = DecideGlowCompositor(effective, s_glowSuppressedByRetro);
        bool changedAny = false;
        size_t foreignCount = 0;

        for (size_t i = 0; i < count; ++i)
        {
            std::string current;
            if (!ReadViewportScheme(viewports[i], current))
            {
                continue;
            }
            // Same fail-open rule as the setMaterialScheme hook: a foreign or
            // custom scheme is left exactly as found (render_profile.h).
            const ViewportReapplyDecision decision =
                DecideViewportSchemeReapply(effective, current, LastModernBase());
            if (decision.foreignScheme)
            {
                ++foreignCount;
            }
            else if (decision.rewriteScheme)
            {
                WriteViewportScheme(viewports[i], std::string(decision.scheme));
                // Bypasses the setMaterialScheme hook, so record the family
                // here: the import prune keeps only families seen drawing.
                s_seenFamilyMask.fetch_or(SchemePrune::FamilyBit(decision.scheme), std::memory_order_acq_rel);
                changedAny = true;
            }
            if (glowAction == GlowAction::Disable)
            {
                SetGlowCompositorEnabled(viewports[i], false);
            }
            else if (glowAction == GlowAction::Restore)
            {
                SetGlowCompositorEnabled(viewports[i], true);
            }
        }
        if (glowAction == GlowAction::Disable)
        {
            s_glowSuppressedByRetro = true;
        }
        else if (glowAction == GlowAction::Restore)
        {
            s_glowSuppressedByRetro = false;
        }

        LogShimA(LogLevel::Info, kLogTag,
                 "reapply (%s): viewports=%zu effective=%s changed=%d foreign=%zu glow=%s",
                 context != nullptr ? context : "?",
                 count,
                 ProfileName(effective),
                 changedAny ? 1 : 0,
                 foreignCount,
                 glowAction == GlowAction::Disable    ? "off"
                 : glowAction == GlowAction::Restore  ? "restored"
                                                      : "engine");
        return true;
    }

    void RequestContentRenderProfile(ContentRequest request, const char* context)
    {
        {
            AcquireSRWLockExclusive(&s_stateLock);
            s_contentRequest = request;
            s_contentOverridePresent = (request != ContentRequest::Inherit);
            ResolveAndPublishLocked(context);
            ReleaseSRWLockExclusive(&s_stateLock);
        }
        // The companion bridge can be called from any thread; defer the Ogre
        // mutation to the game/render-thread scheme hook, unless this is that
        // thread (an EXU mission request), which can apply now.
        PublishReapplyPending();
        ApplyNowOnEngineThread(context);
    }

    void ClearContentRenderProfileOverride(const char* context)
    {
        bool hadOverride = false;
        {
            AcquireSRWLockExclusive(&s_stateLock);
            hadOverride = s_contentOverridePresent;
            s_contentRequest = ContentRequest::Inherit;
            s_contentOverridePresent = false;
            ResolveAndPublishLocked(context);
            ReleaseSRWLockExclusive(&s_stateLock);
        }
        if (hadOverride)
        {
            PublishReapplyPending();
            ApplyNowOnEngineThread(context);
        }
    }

    void NotifyRetroTrnOpened(const wchar_t* path)
    {
        if (path == nullptr || *path == L'\0')
            return;

        thread_local bool t_inTrnRead = false;
        if (t_inTrnRead)
            return;
        t_inTrnRead = true;

        LegacyTrnVisuals parsed{};
        HANDLE file = CreateFileW(
            path,
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (file != INVALID_HANDLE_VALUE)
        {
            constexpr DWORD kMaxTrnBytes = 65536;
            std::string buffer(kMaxTrnBytes, '\0');
            DWORD bytesRead = 0;
            if (ReadFile(file, buffer.data(), kMaxTrnBytes, &bytesRead, nullptr) && bytesRead > 0)
            {
                parsed = ParseLegacyTrnVisuals(std::string_view(buffer.data(), bytesRead));
            }
            CloseHandle(file);
        }

        // Wave=N: the per-corner weight from the .mat beside the .trn.
        std::vector<uint8_t> waveMask;
        int cornersX = 0;
        int cornersZ = 0;
        float waveMap[4] = {};
        const char* waveNote = "off";
        constexpr float kZoneSize = kLegacyTerrainCellSize * kLegacyTerrainZoneCells;
        const int zonesX = static_cast<int>(parsed.sizeWidth / kZoneSize);
        const int zonesZ = static_cast<int>(parsed.sizeDepth / kZoneSize);
        // The engine refuses terrains that are not whole zones; so do we.
        const bool wholeZones = zonesX > 0 && zonesZ > 0 && zonesX * kZoneSize == parsed.sizeWidth &&
                                zonesZ * kZoneSize == parsed.sizeDepth;
        if (parsed.waveCategory >= 0 && !wholeZones)
        {
            waveNote = "[Size] not whole zones";
        }
        else if (parsed.waveCategory >= 0)
        {
            waveNote = "no .mat";
            std::wstring matPath(path);
            const size_t dot = matPath.find_last_of(L'.');
            if (dot != std::wstring::npos)
                matPath.replace(dot, std::wstring::npos, L".mat");
            HANDLE mat = CreateFileW(matPath.c_str(), GENERIC_READ,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (mat != INVALID_HANDLE_VALUE)
            {
                const size_t expected = static_cast<size_t>(zonesX) * static_cast<size_t>(zonesZ) *
                                        kLegacyTerrainZoneCells * kLegacyTerrainZoneCells * 2;
                std::vector<uint8_t> bytes(expected);
                LARGE_INTEGER fileSize{};
                DWORD read = 0;
                const bool ok = GetFileSizeEx(mat, &fileSize) &&
                                static_cast<unsigned long long>(fileSize.QuadPart) == expected &&
                                ReadFile(mat, bytes.data(), static_cast<DWORD>(expected), &read, nullptr) &&
                                read == expected;
                CloseHandle(mat);
                waveMask = ok ? BuildLegacyWaveCornerMask(bytes.data(), bytes.size(), zonesX, zonesZ,
                                                          parsed.waveCategory)
                              : std::vector<uint8_t>{};
                waveNote = ok ? (waveMask.empty() ? "no waving cells" : "on") : "unreadable .mat";
            }
            if (!waveMask.empty())
            {
                cornersX = zonesX * kLegacyTerrainZoneCells + 1;
                cornersZ = zonesZ * kLegacyTerrainZoneCells + 1;
                // World XZ -> corner grid position: corner i sits at MinX + 20 i.
                waveMap[0] = 1.0f / kLegacyTerrainCellSize;
                waveMap[1] = -parsed.sizeMinX / kLegacyTerrainCellSize;
                waveMap[2] = 1.0f / kLegacyTerrainCellSize;
                waveMap[3] = -parsed.sizeMinZ / kLegacyTerrainCellSize;
            }
        }
        AcquireSRWLockExclusive(&s_legacyTrnLock);
        s_legacyTrn = parsed;
        std::memcpy(s_waveMap, waveMap, sizeof(s_waveMap));
        ReleaseSRWLockExclusive(&s_legacyTrnLock);
        s_legacyTrnEpoch.fetch_add(1u, std::memory_order_acq_rel);
        // After the shader mapping is queued, so a new mask is not read with
        // the previous map's origin.
        LegacyWaveMaskPublish(std::move(waveMask), cornersX, cornersZ);

        LogShimA(LogLevel::Info, kLogTag,
                 "legacy TRN visuals: FogBreak=%.2f ShadowLuma=%.2f GroundFog=%d(%.0f..%.0f@%.0f) Wave=%d(%s, %dx%d zones)",
                 static_cast<double>(parsed.fogBreak),
                 static_cast<double>(parsed.shadowLuma),
                 parsed.groundFogEnabled ? 1 : 0,
                 static_cast<double>(parsed.groundFogBottom),
                 static_cast<double>(parsed.groundFogTop),
                 static_cast<double>(parsed.groundFogStart),
                 parsed.waveCategory,
                 waveNote,
                 zonesX,
                 zonesZ);
    }

    void ReloadRenderProfileConfig()
    {
        AcquireSRWLockExclusive(&s_stateLock);
        LoadConfigLocked();
        ResolveAndPublishLocked("ini reload");
        ReleaseSRWLockExclusive(&s_stateLock);
        PublishReapplyPending();
    }

    // Public Seam A entry point (see header). Called ONCE from DllMain
    // (DLL_PROCESS_ATTACH); performs only loader-lock-bounded work: identity
    // checks plus a single protected IAT pointer swap. The backend transport
    // itself runs later, on the game thread, from inside the intercepted
    // startup Ogre::ConfigFile::load. Idempotent.

    void InstallEnhancedResourceBootstrap()
    {
        InstallResourceGroupBootstrap();
    }

    void InitializeOgreRenderProfiles()
    {
        static bool s_initialized = false;
        if (s_initialized)
        {
            return;
        }
        s_initialized = true;

        // The arm attempt ran under the loader lock and deliberately emitted
        // no normal logger traffic there. Report its fixed status now from the
        // patch thread, where logger locks/CRT work are safe.
        // The arm and the whole startup transport belong to the bootstrap
        // seam now (src/engine/startup_backend_seam.cpp); it has already run
        // by the time this executes. Read its published result rather than
        // recomputing what happened.
        // The arm and the whole startup transport belong to the bootstrap
        // seam now. Copy its published record rather than holding a pointer
        // into bootstrap memory, and convert the wire numbers back into our
        // own enums here -- the record crosses a module boundary, so it
        // carries fixed-width integers, not C++ enum types.
        StartupSeam::StartupRendererResult startup = {};
        const bool haveStartup = StartupSeam::CopyStartupRendererResult(
            &startup, sizeof(startup));
        const bool armed = haveStartup && startup.seamArmed != 0;
        LogShimA(
            armed ? LogLevel::Info : LogLevel::Warn,
            kLogTag,
            "backend seam arm status=%s; %s",
            haveStartup ? StartupSeam::ArmStatusText(startup.armStatus)
                        : "unavailable",
            armed ? "startup ConfigFile::load interception active"
                  : "stock renderer selection remains authoritative");

        AcquireSRWLockExclusive(&s_stateLock);
        LoadConfigLocked();
        // s_bootRequest and s_transportWrittenThisBoot describe what the
        // bootstrap already decided and did. Seeding them from the record is
        // the whole point of the split: the runtime must not independently
        // re-derive a decision that was made before it existed. The record
        // is usually not published yet here (the intercepted
        // ConfigFile::load runs seconds later on a GOG boot), so every
        // reader seeds again on the way in; see SeedBootRequestFromSeamLocked.
        if (!SeedBootRequestFromSeamLocked("runtime init"))
        {
            LogShimA(LogLevel::Info, kLogTag,
                     "backend.boot record not published yet at runtime init; "
                     "the diagnostics and the outcome report seed from it once the seam has fired");
        }
        s_resourcesValid = ValidateDeployedResourceSet();
        s_resourcesValidAtomic.store(s_resourcesValid, std::memory_order_release);
        if (!s_resourcesValid)
        {
            LogShimA(LogLevel::Warn, kLogTag,
                     "[DX11COMPAT] compat feature unavailable: renderer resource "
                     "set invalid (see Enhanced resource warning above)");
        }

        // The backend transport does NOT run here: it is triggered
        // synchronously by the intercepted startup ConfigFile::load (armed in
        // DllMain via InstallStartupBackendSeam), which is deterministic even
        // when Steam reaches graphics init in ~1 s. This initializer only
        // prepares profile state and starts the observation worker.

        // Address-dependent work needs its rows; where they do not bind the
        // takeover stays off and Enhanced reports itself unavailable instead
        // of half-working.
        if (SchemeTakeoverAddressesBound())
        {
            InstallSchemeTakeover();
            InstallResourceGroupBootstrap();
        }
        else
        {
            LogShimA(LogLevel::Info, kLogTag,
                     "scheme takeover addresses do not bind on this build; renderer-profile scheme layer inactive");
        }

        ResolveAndPublishLocked("startup");
        ReleaseSRWLockExclusive(&s_stateLock);

        HANDLE thread = reinterpret_cast<HANDLE>(
            _beginthreadex(nullptr, 0, BackendObservationThread, nullptr, 0, nullptr));
        if (thread != nullptr)
        {
            CloseHandle(thread); // detached worker; self-terminating
        }
        else
        {
            LogShimA(LogLevel::Warn, kLogTag,
                     "backend observation thread failed to start err=%lu",
                     static_cast<unsigned long>(GetLastError()));
        }
    }

    int IdentifyActiveRenderSystem()
    {
        return DetectActiveBackend();
    }

    namespace Exports
    {
        uint32_t GetRenderApiVersion()
        {
            return Abi::kRenderApiVersion;
        }

        void EnsureShellRenderGuards() noexcept
        {
            if (!s_detectedDx11Atomic.load(std::memory_order_acquire))
                return;
            // Same thread as the setMaterialScheme hook, or no hook call yet
            // (the shell case): the installs below keep unsynchronised state.
            const DWORD engine = s_engineThreadId.load(std::memory_order_acquire);
            if (engine != 0 && engine != GetCurrentThreadId())
                return;
            // Bounded: the native-input guards spend one retry per call while
            // their materials are not loaded, and those retries belong to the
            // mission-time scheme hook.
            static int s_callsLeft = 3;
            if (s_callsLeft <= 0)
                return;
            --s_callsLeft;
            EnsureEnhancedSchemeFallbackInstalled();
            EnsureNativeInputGuards();
            EnsureDx11DrawGuardInstalled();
        }

        uint32_t RequestRenderProfile(uint32_t abiRequest)
        {
            ContentRequest request;
            if (!Abi::RequestFromAbi(abiRequest, request))
            {
                return Abi::kRequestStatusRejectedValue;
            }

            // Truthful unsupported-build reporting: without the scheme-policy
            // layer an Enhanced/Retro request can never drive rendering (the
            // resolver clamps it to Redux). The request is still stored so
            // GetRequestedContentRenderProfile stays coherent; the status
            // tells the companion why it will not apply. Redux/Inherit have
            // no such dependency and always proceed.
            bool schemeLayerActive = false;
            {
                AcquireSRWLockShared(&s_stateLock);
                schemeLayerActive =
                    s_schemeTakeoverInstalled.load(std::memory_order_acquire);
                ReleaseSRWLockShared(&s_stateLock);
            }
            const Profile requestedAsProfile =
                (request == ContentRequest::Enhanced) ? Profile::Enhanced
                : (request == ContentRequest::Retro) ? Profile::Retro
                                                     : Profile::Redux;
            if (!schemeLayerActive && requestedAsProfile != Profile::Redux)
            {
                RequestContentRenderProfile(request, "EXU request");
                return Abi::kRequestStatusUnsupportedBuild;
            }

            // The actual Ogre mutation happens later on the engine thread, so
            // the honest answer right now is StoredDeferred unless a drain
            // covering this publish already completed. Viewport existence is
            // deliberately NOT consulted: it says nothing about whether the
            // deferred apply ran.
            RequestContentRenderProfile(request, "EXU request");
            const uint64_t publishedEpoch =
                s_applyTracker.SnapshotPublished();
            return s_applyTracker.AppliedSince(publishedEpoch)
                ? Abi::kRequestStatusAppliedLive
                : Abi::kRequestStatusStoredDeferred;
        }

        uint32_t GetUserRenderProfile()
        {
            AcquireSRWLockShared(&s_stateLock);
            uint32_t abi = Abi::kProfileUnknown;
            Abi::ProfileToAbi(s_userProfile, abi);
            ReleaseSRWLockShared(&s_stateLock);
            return abi;
        }

        uint32_t GetRequestedContentRenderProfile()
        {
            AcquireSRWLockShared(&s_stateLock);
            const uint32_t abi = s_contentOverridePresent
                ? static_cast<uint32_t>(static_cast<uint8_t>(s_contentRequest))
                : static_cast<uint32_t>(Abi::kRequestInherit);
            ReleaseSRWLockShared(&s_stateLock);
            return abi;
        }

        uint32_t GetEffectiveRenderProfile()
        {
            AcquireSRWLockShared(&s_stateLock);
            uint32_t abi = Abi::kProfileUnknown;
            Abi::ProfileToAbi(s_effective.effectiveProfile, abi);
            ReleaseSRWLockShared(&s_stateLock);
            return abi;
        }

        uint32_t GetActiveBackend()
        {
            AcquireSRWLockShared(&s_stateLock);
            const uint32_t backend = static_cast<uint32_t>(s_detectedBackend);
            ReleaseSRWLockShared(&s_stateLock);
            return backend;
        }

        uint32_t GetRenderCapabilities()
        {
            AcquireSRWLockShared(&s_stateLock);
            const uint32_t mask = s_capabilityMask;
            ReleaseSRWLockShared(&s_stateLock);
            return mask;
        }

        int SupportsRenderProfile(uint32_t abiProfile)
        {
            Profile profile;
            if (!Abi::ProfileFromAbi(abiProfile, profile))
            {
                return FALSE;
            }
            AcquireSRWLockShared(&s_stateLock);
            const uint32_t mask = s_capabilityMask;
            ReleaseSRWLockShared(&s_stateLock);

            // Same gate the resolver enforces: Enhanced additionally requires
            // the mandatory resource set, so a deployment with verified
            // scheme hooks but broken/missing renderer files no longer
            // claims Enhanced is usable. Redux stays always-available.
            return ProfileRequirementsMet(profile, mask) ? TRUE : FALSE;
        }
    }
} // namespace BZROpenShim::RenderProfiles

// ---- stable winmm bridge exports --------------------------------------------

extern "C" UINT WINAPI OpenShimImpl_GetRenderApiVersion()
{
    return BZROpenShim::RenderProfiles::Exports::GetRenderApiVersion();
}

extern "C" DWORD WINAPI OpenShimImpl_RequestRenderProfile(DWORD profileRequest)
{
    return BZROpenShim::RenderProfiles::Exports::RequestRenderProfile(profileRequest);
}

extern "C" DWORD WINAPI OpenShimImpl_GetUserRenderProfile()
{
    return BZROpenShim::RenderProfiles::Exports::GetUserRenderProfile();
}

extern "C" DWORD WINAPI OpenShimImpl_GetRequestedContentRenderProfile()
{
    return BZROpenShim::RenderProfiles::Exports::GetRequestedContentRenderProfile();
}

extern "C" DWORD WINAPI OpenShimImpl_GetEffectiveRenderProfile()
{
    return BZROpenShim::RenderProfiles::Exports::GetEffectiveRenderProfile();
}

extern "C" DWORD WINAPI OpenShimImpl_GetActiveRendererBackend()
{
    return BZROpenShim::RenderProfiles::Exports::GetActiveBackend();
}

extern "C" DWORD WINAPI OpenShimImpl_GetRenderCapabilities()
{
    return BZROpenShim::RenderProfiles::Exports::GetRenderCapabilities();
}

extern "C" BOOL WINAPI OpenShimImpl_SupportsRenderProfile(DWORD profile)
{
    return BZROpenShim::RenderProfiles::Exports::SupportsRenderProfile(profile)
        ? TRUE : FALSE;
}
