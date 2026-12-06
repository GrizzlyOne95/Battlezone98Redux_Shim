// mp_match_modifiers.cpp -- host-set multiplayer scrap and damage multipliers
// (GitHub #1107). Docs/MP_MATCH_MODIFIERS.md has the design and test plan;
// pure logic in include/mp_match_modifiers_policy.h.
//
// Static analysis, GOG Redux 2.2.301 (Ghidra; bytes re-read from the shipped
// exe 2026-12-05). Every site is a guarded engine_addresses row in
// scripts/patches.json; any mismatch leaves every site stock.
//
// Scrap. Stock doubles unloaded scrap in network games with `shl ecx,1`, no
// constant. The only four UnloadScrap (0x005B50A0) callers each run
//   call UnloadScrap / call Net_IsNetGame (0x00572A70) / test eax,eax / je +8 /
//   mov ecx,[ebp-X] / shl ecx,1 / mov [ebp-X],ecx / mov edx,[ebp-X] / push edx /
//   ... call Team::AddScrap (0x005E1010)
// with X = 0x0C and 0x10 (FUN_005C2720 Scavenger::Simulate), 0x08 (FUN_005B8280
// ScavGotoDrop::DoNear) and 0x04 (FUN_005C6490 ScrapDropoff::GivePower). The
// `je +8` lands right after the 8-byte mov/shl/mov, so nothing branches into
// it. It becomes `call <site stub>` + 3 NOPs. Entry contract: ebp is the
// caller's frame, [ebp-X] holds UnloadScrap's result; eax holds
// Net_IsNetGame's non-zero result and edx is dead (the next instruction reloads
// it). The stub stores ScaleScrap([ebp-X]) into [ebp-X] and into ecx, as stock
// leaves it, and preserves eax and edx. No XMM/x87 state is live: the
// Net_IsNetGame call just before already clobbers it.
//
// Damage. FUN_004AA630 (Craft::DamageAlloc) at 0x004AAD3F:
//   movss xmm0,[ebp-0xFC] / mulss xmm0,[0x008A2870] (7.0f) /
//   divss xmm0,[0x008A2864] (6.0f) / movss [ebp-0xFC],xmm0
// The two constants are shared by many other sites, so they are left alone;
// only the mulss disp32 (0x004AAD4B) is pointed at g_DamageMul here, which
// holds 7.0f (bit-identical stock) or 6.0f (x1) while a host-picked value is
// latched; the divss keeps reading the stock 6.0f. A change is one aligned
// 4-byte store, so the site never sees a factor other than the old or the new
// one. That 7/6 only runs for a locally owned target whose DAMAGE flags mark
// a remote shooter (bit 5 of DAMAGE+8), i.e. only vehicles hit by units another
// machine owns (Docs/MP_MATCH_MODIFIERS.md). A picked value is meant for every
// hit, so it is applied at the entry instead: hud_feedback.cpp's four DamageAlloc entry adapters (Building,
// Craft, Person, Powerup) multiply DAMAGE::value (+0x0C) by DamageEntryScale
// for the outermost call and restore it after. Every peer runs the same
// replicated hit and only the owner applies health, so all peers agree. A
// peer whose adapters are not live announces "not installed" in the
// handshake, which keeps the match stock.
// unit_damage.cpp's detour at 0x004AA6A0 is 8 bytes and far from this range.
//
// Sync. The host publishes "osMatchMods" = "<scrapCenti>,<damageCenti>"
// (policy Encode) through the shared lobby-data hooks (mp_lobby_data.h), next
// to "gameSettings", never inside it; guests read it. A lobby whose host never
// picked anything carries no key at all. Every peer then announces, in the
// OpenShim handshake's trailing field (os_version_handshake_policy.h), that
// its match modifiers are installed and which lobby values it read. At match
// start the values are latched for the match only when every remote player
// confirmed the same active values (policy MatchLatch); otherwise stock for
// everyone, logged with the reason and peer. Mid-match only a peer-set change
// re-evaluates, and a newcomer that does not confirm drops the match to stock.
//
// Threads. Tick runs from both per-frame drivers in bzr_hooks.cpp (the world
// render-queue hook and ChunkEffect::Simulate), and Craft::DamageAlloc runs in
// the simulation; all three are on the main game thread (the same thread the
// RTS order hooks issue game orders from in that render-queue driver), so
// g_DamageMul never changes during a DamageAlloc call. The single 4-byte store
// keeps it safe even if that were not so.

#include "mp_match_modifiers.h"
#include "mp_match_modifiers_policy.h"
#include "mp_lobby_data.h"

#include "bzr_hooks.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "hook_engine.h"
#include "hud_feedback.h"
#include "os_version_handshake.h"
#include "shell_screens.h"
#include "shim_log.h"

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

namespace BZROpenShim { namespace MatchModifiers {

namespace
{
namespace Policy = MatchModifiersPolicy;
namespace Shell = ShellScreens;

constexpr char kComponent[] = "mpmods";
constexpr char kKey[] = "osMatchMods";
constexpr char kIniSection[] = "Network";
constexpr char kIniScrap[] = "MpScrapMultiplier";
constexpr char kIniDamage[] = "MpDamageMultiplier";
constexpr char kIniEnable[] = "MpMatchModifiers";

// engine_addresses rows: each scrap row starts at the UnloadScrap call; the
// 8-byte mov/shl/mov sits 14 bytes in.
constexpr uint32_t kScrapPatchOffset = 14;
constexpr uint8_t kScrapStub[3] = { 0x90, 0x90, 0x90 };
// The damage row starts at the movss load; mulss disp32 at +0x0C, divss at +0x14.
constexpr uint32_t kDamageMulDispOffset = 0x0C;

constexpr uint32_t kCreateScreenId = 0xF;
constexpr char kCreateRtti[] = ".?AVcUI_Multiplayer_Create@@";
constexpr size_t kScreenMiddleOverlay = 0x150;
// Below the left settings column (rows 510/575 at x 50/400, FUN_00796880).
// Placement UNVERIFIED live; see Docs/MP_MATCH_MODIFIERS.md.
const Shell::Rect kScrapRect{ 50.0f, 640.0f, 300.0f, 60.0f };
const Shell::Rect kDamageRect{ 400.0f, 640.0f, 300.0f, 60.0f };
const Shell::ButtonSkin kSkin{ "sync_join_off.png", "sync_join_over.png", "sync_join_on.png" };

std::atomic<bool> g_CodeInstalled{false};
std::atomic<bool> g_InstallTried{false};
std::atomic<bool> g_UiInstalled{false};
std::atomic<bool> g_UiGaveUp{false};

// Host's own picks (ini), the lobby's value (host: own picks; guest: read),
// and what the sites use now.
std::atomic<int> g_LocalScrap{Policy::kScrapStock};
std::atomic<int> g_LocalDamage{Policy::kDamageStock};
std::atomic<int> g_LobbyScrap{Policy::kScrapStock};
std::atomic<int> g_LobbyDamage{Policy::kDamageStock};
std::atomic<int> g_EffScrap{Policy::kScrapStock};
int g_EffDamage = Policy::kDamageStock;   // game thread only
std::atomic<bool> g_BadLobbyLogged{false};
// The lobby the values were read from (FNV-1a of its 16-byte id; 0 = none),
// so joining another lobby starts from stock.
std::atomic<uint64_t> g_LobbyIdHash{0};

// Per-match latch and the values it latched (game thread only).
Policy::MatchLatch g_Latch;
int g_MatchScrap = Policy::kScrapStock;
int g_MatchDamage = Policy::kDamageStock;

// The damage site's mulss operand (the divss keeps the stock 6.0f). Written
// only on the game thread (Tick), the same thread that runs DamageAlloc.
alignas(4) volatile float g_DamageMul = 7.0f;
// Factor for DAMAGE::value at the outermost DamageAlloc entry
// (hud_feedback.cpp's four entry adapters). Game thread only.
float g_DamageEntryScale = 1.0f;

uint32_t g_CreateVtable = 0;

// Buttons on the live lobby screen (owned by it).
void* volatile g_ButtonScreen = nullptr;
void* volatile g_ScrapButton = nullptr;
void* volatile g_DamageButton = nullptr;
// Guest notice of the host's non-stock values still to show (game thread).
bool g_NoticePending = false;

int LoadIniCenti(const char* key, int stockCenti)
{
    std::string raw;
    if (!TryGetUserConfigString(kIniSection, key, raw))
        return stockCenti;
    raw = TrimAsciiCopy(raw);
    if (raw.empty())
        return stockCenti;
    int centi = stockCenti;
    if (!Policy::ParseMultiplier(raw.c_str(), centi))
    {
        LogShimA(LogLevel::Warn, kComponent, "[MPMODS] [%s] %s = \"%s\" is not a number; stock", kIniSection, key,
                 raw.c_str());
        return stockCenti;
    }
    return centi;
}

// Host toggle: [Network] MpMatchModifiers (default 0). Off = this machine as
// host builds no buttons and publishes nothing; the code sites and handshake
// stay installed so it can still confirm a host's pick as a guest. Read each
// time a lobby is built or a button is clicked, so no restart is needed.
bool HostModifiersEnabled()
{
    // OPENSHIM_DISABLE_MP_MATCH_MODIFIERS is the kill switch (nothing installs),
    // so it is not a spelling of this toggle.
    if (EnvFlagEnabled("OPENSHIM_ENABLE_MP_MATCH_MODIFIERS") || EnvFlagEnabled("BZR_ENABLE_MP_MATCH_MODIFIERS"))
        return true;
    bool enabled = false;
    if (TryGetUserConfigBool(kIniSection, kIniEnable, enabled))
        return enabled;
    return false;
}

// With the toggle off the host's own picks are stock whatever the ini holds.
void LoadLocal()
{
    const bool on = HostModifiersEnabled();
    g_LocalScrap.store(on ? LoadIniCenti(kIniScrap, Policy::kScrapStock) : Policy::kScrapStock);
    g_LocalDamage.store(on ? LoadIniCenti(kIniDamage, Policy::kDamageStock) : Policy::kDamageStock);
}

void SaveLocal(const char* key, int centi)
{
    char text[16] = {};
    Policy::FormatMultiplier(centi, text, sizeof(text));
    if (!WriteShimUserConfigValue(kIniSection, key, text))
        LogShimA(LogLevel::Warn, kComponent, "[MPMODS] could not save [%s] %s = %s", kIniSection, key, text);
}

// ---- code sites -------------------------------------------------------------

// Evidence for live tests: how many unloads went through a stub and the last
// in/out pair, logged from Tick when the count moves.
std::atomic<uint32_t> g_ScrapApplied{0};
std::atomic<int32_t> g_ScrapLastIn{0};
std::atomic<int32_t> g_ScrapLastOut{0};
uint32_t g_ScrapAppliedLogged = 0;

int32_t __cdecl ScaleScrapNow(int32_t value)
{
    const int32_t out = Policy::ScaleScrap(value, g_EffScrap.load(std::memory_order_relaxed));
    g_ScrapLastIn.store(value, std::memory_order_relaxed);
    g_ScrapLastOut.store(out, std::memory_order_relaxed);
    g_ScrapApplied.fetch_add(1, std::memory_order_relaxed);
    return out;
}

// Entry contract in the file header: called in place of
// `mov ecx,[ebp-X] / shl ecx,1 / mov [ebp-X],ecx`.
#define MPMODS_SCRAP_STUB(Name, Slot)              \
    void __declspec(naked) Name()                  \
    {                                              \
        __asm push eax                             \
        __asm push edx                             \
        __asm push dword ptr [ebp - Slot]          \
        __asm call ScaleScrapNow                   \
        __asm add esp, 4                           \
        __asm mov dword ptr [ebp - Slot], eax      \
        __asm mov ecx, eax                         \
        __asm pop edx                              \
        __asm pop eax                              \
        __asm ret                                  \
    }

MPMODS_SCRAP_STUB(ScrapStubScavA, 0x0C)
MPMODS_SCRAP_STUB(ScrapStubScavB, 0x10)
MPMODS_SCRAP_STUB(ScrapStubGotoDrop, 0x08)
MPMODS_SCRAP_STUB(ScrapStubDropoff, 0x04)

#undef MPMODS_SCRAP_STUB

struct ScrapSite
{
    const char* row;
    uint8_t slot;
    void (*stub)();
    uint32_t addr;
};

ScrapSite g_ScrapSites[] = {
    { "MpModsScrapScavengerA", 0x0C, &ScrapStubScavA, 0 },
    { "MpModsScrapScavengerB", 0x10, &ScrapStubScavB, 0 },
    { "MpModsScrapGotoDrop", 0x08, &ScrapStubGotoDrop, 0 },
    { "MpModsScrapDropoff", 0x04, &ScrapStubDropoff, 0 },
};
uint32_t g_DamageSite = 0;
// Address of the 7.0f constant the stock mulss reads (row MpModsDamageMulConstant).
uint32_t g_DamageMulConst = 0;
// DAMAGE::value getter (fld [arg+0x0C]); bound only to pin the offset the
// entry scale writes.
uint32_t g_DamageValueGetter = 0;

bool PatchScrapSite(const ScrapSite& site)
{
    // The row's guard already matched; re-check the exact 8 bytes we replace.
    const uint8_t stock[8] = { 0x8B, 0x4D, static_cast<uint8_t>(0x100 - site.slot), 0xD1, 0xE1,
                               0x89, 0x4D, static_cast<uint8_t>(0x100 - site.slot) };
    const uint32_t at = site.addr + kScrapPatchOffset;
    if (!ExpectedBytesMatchAt(at, stock, sizeof(stock)))
        return false;
    uint8_t patch[8] = {};
    const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(site.stub)) - static_cast<int32_t>(at + 5);
    patch[0] = 0xE8;
    std::memcpy(patch + 1, &rel, 4);
    std::memcpy(patch + 5, kScrapStub, 3);
    return Hooks::WritePatchBytes(at, patch, sizeof(patch));
}

bool PatchDamageSite()
{
    const uint32_t mulAt = g_DamageSite + kDamageMulDispOffset;
    uint8_t stockMul[4] = {};
    std::memcpy(stockMul, &g_DamageMulConst, sizeof(stockMul));
    if (!ExpectedBytesMatchAt(mulAt, stockMul, 4))
        return false;
    // g_DamageMul holds 7.0f here, so the site reads the stock 7/6 either way.
    const uint32_t mulPtr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_DamageMul));
    return Hooks::WritePatchBytes(mulAt, reinterpret_cast<const uint8_t*>(&mulPtr), 4);
}

uint64_t HashLobbyId(const void* lobbyId)
{
    uint8_t bytes[16] = {};
    __try { std::memcpy(bytes, lobbyId, sizeof(bytes)); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    uint64_t h = 14695981039346656037ull;
    for (uint8_t b : bytes)
    {
        h ^= b;
        h *= 1099511628211ull;
    }
    return h ? h : 1;
}

// Back to the state of a fresh lobby: stock until the host's key is read
// (guest) or the host's own picks are applied (host, first lobby data).
void ResetLobbyValues()
{
    LoadLocal();
    g_NoticePending = false;
    g_LobbyScrap.store(Policy::kScrapStock);
    g_LobbyDamage.store(Policy::kDamageStock);
    g_BadLobbyLogged.store(false);
}

// ---- labels and buttons -------------------------------------------------------

void FormatLabel(const char* what, int centi, char* out, size_t outLen)
{
    char value[16] = {};
    Policy::FormatMultiplier(centi, value, sizeof(value));
    std::snprintf(out, outLen, "%s x%s", what, value);
}

__declspec(noinline) void SafeSetLabel(void* button, const char* text)
{
    if (!button || !g_BzrFn_SetButtonLabel)
        return;
    __try { g_BzrFn_SetButtonLabel(button, text); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// Relabel only while the screen that owns the buttons is the live lobby.
void RefreshLabels()
{
    void* screen = g_ButtonScreen;
    if (!screen || LobbyData::LiveScreen(nullptr) != screen)
        return;
    char text[48] = {};
    FormatLabel("Scrap", g_LobbyScrap.load(), text, sizeof(text));
    SafeSetLabel(g_ScrapButton, text);
    FormatLabel("Damage", g_LobbyDamage.load(), text, sizeof(text));
    SafeSetLabel(g_DamageButton, text);
}

void HostClick(bool scrap)
{
    void* svc = nullptr;
    void* screen = LobbyData::LiveScreen(&svc);
    if (!screen || !svc || !LobbyData::IsHost(svc) || !HostModifiersEnabled())
        return; // guests see the host's value read-only
    if (scrap)
    {
        const int next = Policy::NextPreset(Policy::kScrapPresets, Policy::kScrapPresetCount, g_LocalScrap.load());
        g_LocalScrap.store(next);
        g_LobbyScrap.store(next);
        SaveLocal(kIniScrap, next);
    }
    else
    {
        const int next = Policy::NextPreset(Policy::kDamagePresets, Policy::kDamagePresetCount, g_LocalDamage.load());
        g_LocalDamage.store(next);
        g_LobbyDamage.store(next);
        SaveLocal(kIniDamage, next);
    }
    LogShimA(LogLevel::Info, kComponent, "[MPMODS] host click: scrap=%d damage=%d (hundredths)", g_LocalScrap.load(),
             g_LocalDamage.load());
    RefreshLabels();
    LobbyData::Republish(svc); // stock republish, then OnLobbyPublish
}

void __cdecl ScrapClick() { HostClick(true); }
void __cdecl DamageClick() { HostClick(false); }

void OnCreateScreenBuilt(void* screen)
{
    if (!g_CodeInstalled.load() || !screen)
        return;
    // A new lobby screen: the previous screen's buttons are gone whether or
    // not this one gets any (guest, toggle off), so nothing may compare
    // against or relabel them.
    g_ButtonScreen = nullptr;
    g_ScrapButton = nullptr;
    g_DamageButton = nullptr;
    if (*static_cast<uintptr_t*>(screen) != g_CreateVtable)
    {
        LogShimA(LogLevel::Warn, kComponent, "[MPMODS] stock screen 0xF is not cUI_Multiplayer_Create; no buttons");
        return;
    }
    void* middle = nullptr;
    __try { middle = *reinterpret_cast<void**>(static_cast<uint8_t*>(screen) + kScreenMiddleOverlay); }
    __except (EXCEPTION_EXECUTE_HANDLER) { middle = nullptr; }
    if (!middle)
    {
        LogShimA(LogLevel::Warn, kComponent, "[MPMODS] lobby screen has no Middle_Overlay; no buttons");
        return;
    }
    if (!HostModifiersEnabled())
        return; // host toggle off: no buttons (they double as the guest readout)
    char scrapText[48] = {}, damageText[48] = {};
    FormatLabel("Scrap", g_LobbyScrap.load(), scrapText, sizeof(scrapText));
    FormatLabel("Damage", g_LobbyDamage.load(), damageText, sizeof(damageText));
    g_ButtonScreen = nullptr;
    g_ScrapButton = Shell::AddButton(middle, middle, "OpenShimMpScrap_Button", kScrapRect, scrapText, kSkin, 1.0f,
                                     0.0f, &ScrapClick);
    g_DamageButton = Shell::AddButton(middle, middle, "OpenShimMpDamage_Button", kDamageRect, damageText, kSkin, 1.0f,
                                      0.0f, &DamageClick);
    g_ButtonScreen = screen;
    LogShimA(LogLevel::Info, kComponent, "[MPMODS] lobby buttons built: scrap=%s damage=%s",
             g_ScrapButton ? "ok" : "FAILED", g_DamageButton ? "ok" : "FAILED");
}

} // namespace

// ---- lobby-data hooks ---------------------------------------------------------

void OnLobbyScreenBuilt()
{
    if (!g_CodeInstalled.load())
        return;
    ResetLobbyValues();
    g_LobbyIdHash.store(0);
}

// Host: publish the key next to gameSettings. A non-stock pick is always
// written; stock is written only to replace an earlier non-stock value, so a
// lobby that never changed anything carries no new key (inert for stock peers).
void OnLobbyPublish(void* svc)
{
    if (!g_CodeInstalled.load() || !svc || !LobbyData::IsHost(svc))
        return;
    void* lobbyId = LobbyData::OwnGameLobbyId(svc);
    if (!lobbyId)
        return;
    char cur[16] = {};
    bool present = false;
    if (!LobbyData::ReadKey(svc, lobbyId, kKey, cur, sizeof(cur), present))
        return;
    const int s = g_LocalScrap.load(), d = g_LocalDamage.load();
    char want[16] = {};
    if (!Policy::Encode(s, d, want, sizeof(want)))
        return;
    const bool stock = s == Policy::kScrapStock && d == Policy::kDamageStock;
    if (present ? std::strcmp(cur, want) == 0 : stock)
        return;
    const bool ok = LobbyData::WriteKey(svc, lobbyId, kKey, want);
    LogShimA(LogLevel::Info, kComponent, "[MPMODS] publish %s=%s (lobby had %s) %s", kKey, want,
             present ? cur : "<absent>", ok ? "ok" : "FAILED");
}

// A guest without the Scrap/Damage buttons (MpMatchModifiers = 0 there)
// still sees the host's non-stock values: one local line in the staging
// chat. Game thread (lobby read hook, then Tick). Retried every frame until
// the staging chat accepts it (the first read can land before the staging
// screen is live); dropped when the match starts.
static void NoticeHostValues(int s, int d)
{
    // Buttons on the live lobby screen already show the values.
    void* const buttons = g_ButtonScreen;
    const bool labelled = buttons && LobbyData::LiveScreen(nullptr) == buttons;
    if (labelled || (s == Policy::kScrapStock && d == Policy::kDamageStock))
    {
        g_NoticePending = false;
        return;
    }
    char scrap[48] = {}, damage[48] = {}, line[128] = {};
    FormatLabel("Scrap", s, scrap, sizeof(scrap));
    FormatLabel("Damage", d, damage, sizeof(damage));
    std::snprintf(line, sizeof(line), "Host match modifiers: %s, %s", scrap, damage);
    LobbyChatEchoScope echo;
    g_NoticePending = !LobbyChatEchoLine(line);
    if (!g_NoticePending)
        LogShimA(LogLevel::Info, kComponent, "[MPMODS] guest notice shown: %s", line);
}

void OnLobbyRead(void* svc, void* info)
{
    if (!g_CodeInstalled.load())
        return;
    void* lobbyId = LobbyData::CurrentGameLobbyId(svc, info);
    if (!lobbyId)
        return;
    // Joined another lobby without a new lobby screen: start from stock.
    const uint64_t idHash = HashLobbyId(lobbyId);
    const uint64_t prevHash = g_LobbyIdHash.exchange(idHash);
    if (prevHash != 0 && prevHash != idHash)
    {
        LogShimA(LogLevel::Info, kComponent, "[MPMODS] lobby changed; stock until its values are read");
        ResetLobbyValues();
        RefreshLabels();
    }
    int s = Policy::kScrapStock, d = Policy::kDamageStock;
    if (LobbyData::IsHost(svc))
    {
        // The host is authoritative for its own lobby.
        s = g_LocalScrap.load();
        d = g_LocalDamage.load();
        const bool changed = g_LobbyScrap.exchange(s) != s;
        const bool changed2 = g_LobbyDamage.exchange(d) != d;
        OnLobbyPublish(svc);
        if (changed || changed2)
            RefreshLabels();
        return;
    }
    char cur[16] = {};
    bool present = false;
    if (!LobbyData::ReadKey(svc, lobbyId, kKey, cur, sizeof(cur), present))
        return;
    if (present && !Policy::Decode(cur, s, d))
    {
        if (!g_BadLobbyLogged.exchange(true))
            LogShimA(LogLevel::Warn, kComponent, "[MPMODS] lobby %s=\"%s\" malformed; stock", kKey, cur);
        s = Policy::kScrapStock;
        d = Policy::kDamageStock;
    }
    const bool changed = g_LobbyScrap.exchange(s) != s;
    const bool changed2 = g_LobbyDamage.exchange(d) != d;
    if (changed || changed2)
    {
        LogShimA(LogLevel::Info, kComponent, "[MPMODS] read scrap=%d damage=%d (key %s)", s, d,
                 present ? "present" : "absent");
        RefreshLabels();
        g_NoticePending = true;
    }
    if (g_NoticePending)
        NoticeHostValues(s, d);
}

// ---- per-frame ----------------------------------------------------------------

void Tick()
{
    if (!g_CodeInstalled.load())
        return;
    const int lobbyScrap = g_LobbyScrap.load(), lobbyDamage = g_LobbyDamage.load();
    // Announce what this machine would apply; then ask whether every remote
    // player announced the same.
    // A custom damage value needs the DamageAlloc entry adapters; until they
    // are live this machine announces "not installed", so no peer latches
    // a value it could not apply the same way.
    OsVersionHandshake::SetLocalMatchMods(HudFeedback::DamageEntryReady(), lobbyScrap, lobbyDamage);
    const OsVersionHandshake::MatchModsView view = OsVersionHandshake::QueryMatchMods(lobbyScrap, lobbyDamage);
    const uint64_t now = GetTickCount64();
    const Policy::MatchLatch::Event ev = g_Latch.Tick(view.netGame, view.peerSetGen, view.agreement.all, now);
    using Event = Policy::MatchLatch::Event;
    if (ev == Event::MatchStart)
        g_NoticePending = false;
    else if (g_NoticePending)
        NoticeHostValues(lobbyScrap, lobbyDamage);
    if (ev == Event::LatchedCustom)
    {
        g_MatchScrap = lobbyScrap;
        g_MatchDamage = lobbyDamage;
    }
    const bool custom = g_Latch.Custom();
    const int s = Policy::EffectiveCenti(custom, g_MatchScrap, Policy::kScrapStock);
    const int d = Policy::EffectiveCenti(custom, g_MatchDamage, Policy::kDamageStock);
    if (s != g_EffScrap.load() || d != g_EffDamage)
    {
        g_EffScrap.store(s);
        g_EffDamage = d;
        // One aligned 4-byte store: the site sees the old or the new factor.
        g_DamageMul = Policy::DamageMul(d);
        g_DamageEntryScale = Policy::DamageEntryScale(d);
    }
    const uint32_t applied = g_ScrapApplied.load(std::memory_order_relaxed);
    if (applied != g_ScrapAppliedLogged)
    {
        g_ScrapAppliedLogged = applied;
        LogShimA(LogLevel::Info, kComponent, "[MPMODS] scrap unload #%u: %d -> %d (scrap=%d)", applied,
                 g_ScrapLastIn.load(std::memory_order_relaxed), g_ScrapLastOut.load(std::memory_order_relaxed), s);
    }
    if (ev == Event::None)
        return;
    const char* why = OsVersionHandshake::ModsReasonText(view.agreement.reason);
    const unsigned peer = view.agreement.peer;
    switch (ev)
    {
    case Event::MatchStart:
        LogShimA(LogLevel::Info, kComponent,
                 "[MPMODS] effective scrap=%d damage=%d (match start; lobby %d/%d; stock until every peer confirms, "
                 "up to %u s)",
                 s, d, lobbyScrap, lobbyDamage, static_cast<unsigned>(Policy::kSettleMs / 1000));
        break;
    case Event::LatchedCustom:
        LogShimA(LogLevel::Info, kComponent, "[MPMODS] effective scrap=%d damage=%d (latched for the match: %s)", s, d,
                 why);
        break;
    case Event::LatchedStock:
        LogShimA(LogLevel::Info, kComponent,
                 "[MPMODS] effective scrap=%d damage=%d (latched stock for the match; lobby %d/%d; peer %u: %s)", s,
                 d, lobbyScrap, lobbyDamage, peer, why);
        break;
    case Event::Recheck:
        LogShimA(LogLevel::Info, kComponent,
                 "[MPMODS] peer set changed (peer %u: %s); keeping scrap=%d damage=%d for up to %u s while it confirms",
                 peer, why, s, d, static_cast<unsigned>(Policy::kSettleMs / 1000));
        break;
    case Event::Confirmed:
        LogShimA(LogLevel::Info, kComponent, "[MPMODS] effective scrap=%d damage=%d (peer set changed; %s)", s, d, why);
        break;
    case Event::Dropped:
        LogShimA(LogLevel::Info, kComponent,
                 "[MPMODS] effective scrap=%d damage=%d (peer %u: %s; stock for the rest of the match)", s, d, peer,
                 why);
        break;
    case Event::MatchEnd:
        // The lobby values belonged to that match; the next lobby reads its own.
        ResetLobbyValues();
        g_LobbyIdHash.store(0);
        g_MatchScrap = Policy::kScrapStock;
        g_MatchDamage = Policy::kDamageStock;
        LogShimA(LogLevel::Info, kComponent, "[MPMODS] effective scrap=%d damage=%d (left the network game)", s, d);
        break;
    case Event::None:
        break;
    }
}

// ---- install --------------------------------------------------------------------

bool WantsDamageEntry()
{
    return g_CodeInstalled.load();
}

float DamageEntryScale()
{
    return g_DamageEntryScale;
}

void InstallMatchModifiersIfPossible()
{
    if (g_InstallTried.exchange(true))
        return;
    if (EnvFlagEnabled("OPENSHIM_DISABLE_MP_MATCH_MODIFIERS"))
    {
        LogShimA(LogLevel::Info, kComponent, "[MPMODS] disabled (OPENSHIM_DISABLE_MP_MATCH_MODIFIERS)");
        return;
    }
    const HookEngine::EngineRow rows[] = {
        { "MpModsScrapScavengerA", &g_ScrapSites[0].addr },
        { "MpModsScrapScavengerB", &g_ScrapSites[1].addr },
        { "MpModsScrapGotoDrop", &g_ScrapSites[2].addr },
        { "MpModsScrapDropoff", &g_ScrapSites[3].addr },
        { "MpModsDamageScale", &g_DamageSite },
        { "MpModsDamageMulConstant", &g_DamageMulConst },
        { "MpModsDamageValueRead", &g_DamageValueGetter },
        { "MultiplayerCreateVtable", &g_CreateVtable },
    };
    if (!HookEngine::BindEngineRows("MpMatchModifiers", rows))
    {
        LogShimA(LogLevel::Warn, kComponent, "[MPMODS] a site did not verify; stock scrap and damage, no buttons");
        return;
    }
    if (!Hooks::VtableTypeNameMatches(g_CreateVtable, kCreateRtti))
    {
        LogShimA(LogLevel::Warn, kComponent, "[MPMODS] lobby vtable RTTI mismatch; stock scrap and damage");
        return;
    }
    // Sync comes first: without it no peer could agree on a value.
    if (!LobbyData::EnsureHooks())
    {
        LogShimA(LogLevel::Warn, kComponent, "[MPMODS] lobby-data hooks unavailable; stock scrap and damage");
        return;
    }
    // Every site is checked before any is written.
    for (const ScrapSite& site : g_ScrapSites)
    {
        const uint8_t stock[8] = { 0x8B, 0x4D, static_cast<uint8_t>(0x100 - site.slot), 0xD1, 0xE1,
                                   0x89, 0x4D, static_cast<uint8_t>(0x100 - site.slot) };
        if (!ExpectedBytesMatchAt(site.addr + kScrapPatchOffset, stock, sizeof(stock)))
        {
            LogShimA(LogLevel::Warn, kComponent, "[MPMODS] scrap site %s bytes not stock; stock scrap and damage",
                     site.row);
            return;
        }
    }
    // Damage first: a failure there leaves the scrap sites untouched.
    if (!PatchDamageSite())
    {
        LogShimA(LogLevel::Warn, kComponent, "[MPMODS] damage site 0x%08X not patched; stock scrap and damage",
                 g_DamageSite);
        return;
    }
    for (const ScrapSite& site : g_ScrapSites)
    {
        if (!PatchScrapSite(site))
        {
            // The stubs read g_EffScrap, which stays stock unless installed is
            // set below, so already-patched sites keep the stock doubling.
            LogShimA(LogLevel::Warn, kComponent,
                     "[MPMODS] scrap site %s (0x%08X) not patched; feature off (patched sites stay stock)", site.row,
                     site.addr + kScrapPatchOffset);
            return;
        }
    }
    LoadLocal();
    g_CodeInstalled.store(true);
    LogShimA(LogLevel::Info, kComponent,
             "[MPMODS] installed: scrap sites 0x%08X 0x%08X 0x%08X 0x%08X, damage 0x%08X; host default scrap=%d damage=%d",
             g_ScrapSites[0].addr + kScrapPatchOffset, g_ScrapSites[1].addr + kScrapPatchOffset,
             g_ScrapSites[2].addr + kScrapPatchOffset, g_ScrapSites[3].addr + kScrapPatchOffset, g_DamageSite,
             g_LocalScrap.load(), g_LocalDamage.load());
    // RunPatcher's own RetryDeferredRuntimeHooks pass ran before this stage;
    // try the buttons now, and the later passes retry if the UI rows are late.
    HookEngine::CodePatchLock lock;
    InstallMatchModifiersUiIfPossible();
}

void InstallMatchModifiersUiIfPossible()
{
    if (g_UiInstalled.load() || g_UiGaveUp.load())
        return;
    if (!g_InstallTried.load())
        return; // the code install runs first (plugin stage)
    if (!g_CodeInstalled.load())
    {
        g_UiGaveUp.store(true);
        return;
    }
    // Shared UI bindings resolve later on some launches; ask again next time.
    if (!g_BzrFn_ButtonCtor || !g_BzrFn_AddChild || !g_BzrFn_UiSetActive || !g_BzrFn_SetOnClick ||
        !g_BzrFn_SetOnHover || !g_BzrFn_SetButtonLabel)
        return;
    if (!Shell::ObserveStockScreen(kCreateScreenId, &OnCreateScreenBuilt))
    {
        g_UiGaveUp.store(true);
        LogShimA(LogLevel::Warn, kComponent, "[MPMODS] shell screen factory unavailable; no lobby buttons");
        return;
    }
    g_UiInstalled.store(true);
    LogShimA(LogLevel::Info, kComponent, "[MPMODS] lobby buttons registered (stock screen 0xF observer)");
}

}} // namespace BZROpenShim::MatchModifiers
