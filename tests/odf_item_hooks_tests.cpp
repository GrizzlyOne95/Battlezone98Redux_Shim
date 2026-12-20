// Lock arithmetic of the ODF item detours, driven against a fake engine.
//
// The engine resolves item bodies through UseItem / GetItemSize / UnlockItem
// and keeps a per-item lock count. The detours cache a processed copy per
// name and count holders themselves. Audit item P1-7
// (Docs/Archive/2026/CODE_AUDIT_20260925.md): a cached UseItem hit returned the copy
// without calling the engine while every UnlockItem forwarded, so N holders
// left the engine at one lock and its count ended at 1-N as they released;
// the first release also freed the engine's bytes under every passthrough
// holder. These tests pin the invariant that the engine sees exactly one
// UseItem and one UnlockItem per holder, whichever bytes the holder was
// served, and that a record exists for every holder served while armed.
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT

#include "german_text_files_policy.h"
#include "map_folder_items.h"
#include "odf_item_hooks.h"
#include "shim_log.h"
#include "shim_log_sink.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#include "test_check.h"

using OpenShimTest::Check;

namespace BZROpenShim
{
// The detours read their switches through this (bzr_hooks.cpp). The seam
// fixes the switches directly, so the ini is never consulted here.
bool TryGetUserConfigBool(const char*, const char*, bool&)
{
    return false;
}
// The log sink asks for the game's logs directory; keep the test out of it.
std::string GetGameLogPath(const char* fileName)
{
    return fileName;
}
namespace LongMapNameFix
{
bool AcquireItem(const char*, void*&) { return false; }
bool ItemSize(const char*, size_t&) { return false; }
bool ReleaseItem(const char*) { return false; }
const char* ResolveLuaScriptAlias(const char* name) noexcept { return name; }
} // namespace LongMapNameFix
} // namespace BZROpenShim

namespace
{
using namespace BZROpenShim;


std::string Lower(const char* name)
{
    std::string out(name ? name : "");
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

struct FakeItem
{
    std::string bytes;        // what the engine serves
    void* servePtr = nullptr; // overrides bytes.data() when set (unreadable-memory case)
    size_t serveSize = 0;     // overrides bytes.size() when servePtr is set
    int locks = 0;
    int minLocks = 0; // the lowest the count ever went
    int useCalls = 0;
    int unlockCalls = 0;
    bool vanished = false; // the engine answers null and takes no lock
};

// The engine's item table is case-insensitive, as the detours' key is.
std::map<std::string, FakeItem> g_engine;
int g_unknownUnlocks = 0;
std::vector<std::string> g_logLines;

void __cdecl CaptureLog(uint32_t, const char* component, const char* message)
{
    g_logLines.push_back(std::string(component ? component : "") + ": " +
                         (message ? message : ""));
}

void* __cdecl FakeUseItem(const char* name)
{
    if (!name)
        return nullptr;
    auto it = g_engine.find(Lower(name));
    if (it == g_engine.end() || it->second.vanished)
        return nullptr;
    ++it->second.useCalls;
    ++it->second.locks;
    return it->second.servePtr ? it->second.servePtr
                               : static_cast<void*>(it->second.bytes.data());
}

size_t __cdecl FakeGetItemSize(const char* name)
{
    if (!name)
        return 0;
    auto it = g_engine.find(Lower(name));
    if (it == g_engine.end())
        return 0;
    return it->second.servePtr ? it->second.serveSize : it->second.bytes.size();
}

void __cdecl FakeUnlockItem(const char* name)
{
    if (!name)
        return;
    auto it = g_engine.find(Lower(name));
    if (it == g_engine.end())
    {
        ++g_unknownUnlocks;
        return;
    }
    ++it->second.unlockCalls;
    --it->second.locks;
    it->second.minLocks = (std::min)(it->second.minLocks, it->second.locks);
}

void ResetEngine()
{
    g_engine.clear();
    g_unknownUnlocks = 0;
    g_logLines.clear();
    OdfItemHookTest::SetEngine(&FakeUseItem, &FakeGetItemSize, &FakeUnlockItem);
}

FakeItem& AddItem(const char* name, const char* bytes)
{
    FakeItem& item = g_engine[Lower(name)];
    item.bytes = bytes;
    return item;
}

bool LogContains(const char* needle)
{
    for (const auto& line : g_logLines)
        if (line.find(needle) != std::string::npos)
            return true;
    return false;
}

// A legacy section header the remap rewrites (MagnetClass -> MagnetMineClass,
// four bytes longer), so the served copy differs from the engine's bytes.
// odf_compat_tests covers the rewrite itself.
const char* const kLegacyMagnet =
    "[GameObjectClass]\r\nclassLabel = \"magnet\"\r\n\r\n[MagnetClass]\r\ntriggerDelay = 2.0\r\n";
const char* const kPlain = "[GameObjectClass]\r\nclassLabel = \"wingman\"\r\n";

void TestCachedHitStillLocksTheEngine()
{
    ResetEngine();
    OdfItemHookTest::SetOptions(true, false, false);
    FakeItem& item = AddItem("magnet.odf", kLegacyMagnet);
    const void* stock = item.bytes.data();

    void* first = OdfUseItemDetour("magnet.odf");
    void* second = OdfUseItemDetour("magnet.odf");
    void* third = OdfUseItemDetour("MAGNET.ODF"); // the record key is case-folded

    Check(first != nullptr && first != stock, "first use serves a processed copy, not the engine's bytes");
    Check(second == first && third == first, "every holder gets the same copy");
    Check(item.useCalls == 3, "the engine saw one UseItem per holder (cached hits used to skip it)");
    Check(item.locks == 3, "the engine holds one lock per holder");
    Check(OdfItemHookTest::CachedRefcount("magnet.odf") == 3, "the record counts three holders");
    Check(OdfGetItemSizeDetour("magnet.odf") == std::strlen(kLegacyMagnet) + 4,
          "size reports the processed length");
    Check(std::memcmp(first, "[GameObjectClass]", 17) == 0, "the copy is the processed text");

    OdfUnlockItemDetour("magnet.odf");
    Check(item.locks == 2 && OdfItemHookTest::CachedRefcount("magnet.odf") == 2,
          "one release drops both counts by one");
    Check(std::memcmp(first, "[GameObjectClass]", 17) == 0, "the copy survives while holders remain");
    OdfUnlockItemDetour("magnet.odf");
    OdfUnlockItemDetour("magnet.odf");
    Check(item.unlockCalls == 3, "the engine saw one UnlockItem per holder");
    Check(item.locks == 0, "the engine's lock count returns to zero");
    Check(item.minLocks == 0, "the engine's lock count never went negative (it used to end at -2)");
    Check(OdfItemHookTest::CachedItemCount() == 0, "the last release drops the record");
}

// The engine's ODF parser asks for the size, then takes the item.
void TestSizeBeforeUseMatchesTheServedCopy()
{
    ResetEngine();
    OdfItemHookTest::SetOptions(true, false, false);
    FakeItem& item = AddItem("magnet.odf", kLegacyMagnet);
    const size_t size = OdfGetItemSizeDetour("magnet.odf");
    Check(size == std::strlen(kLegacyMagnet) + 4, "the first size query already has the processed length");
    Check(item.locks == 0 && OdfItemHookTest::CachedItemCount() == 0, "the size query holds nothing");
    Check(g_logLines.empty(), "the size query logs no remap");
    const char* text = static_cast<const char*>(OdfUseItemDetour("magnet.odf"));
    Check(std::memcmp(text + size - 5, "2.0\r\n", 5) == 0, "the last value is complete within that size");
    Check(LogContains("remap"), "the real use logs the remap");
    OdfUnlockItemDetour("magnet.odf");
    Check(item.locks == 0 && item.minLocks == 0, "size-first releases balance");

    AddItem("wingman.odf", kPlain);
    Check(OdfGetItemSizeDetour("wingman.odf") == std::strlen(kPlain), "an unchanged item keeps the stock size");
    Check(OdfGetItemSizeDetour("missing.odf") == 0, "a missing item has size zero");
    Check(OdfItemHookTest::CachedItemCount() == 0, "no records left");
}

void TestPassthroughRecordCountsEveryHolder()
{
    ResetEngine();
    OdfItemHookTest::SetOptions(false, true, false); // unknown-section logging only: nothing rewrites
    FakeItem& item = AddItem("wingman.odf", kPlain);

    void* a = OdfUseItemDetour("wingman.odf");
    void* b = OdfUseItemDetour("wingman.odf");
    Check(a == item.bytes.data() && b == a, "an unchanged item is served from the engine's own bytes");
    Check(item.useCalls == 2 && item.locks == 2, "the engine locked once per holder");
    Check(OdfItemHookTest::CachedRefcount("wingman.odf") == 2, "the passthrough record counts holders");
    Check(OdfGetItemSizeDetour("wingman.odf") == item.bytes.size(), "size is the stock length");

    OdfUnlockItemDetour("wingman.odf");
    OdfUnlockItemDetour("wingman.odf");
    Check(item.locks == 0 && item.minLocks == 0 && item.unlockCalls == 2, "passthrough releases balance");
    Check(OdfItemHookTest::CachedItemCount() == 0, "passthrough record released");
}

void TestUnarmedForwardsEverything()
{
    ResetEngine();
    OdfItemHookTest::SetOptions(false, false, false);
    FakeItem& item = AddItem("magnet.odf", kLegacyMagnet);

    void* a = OdfUseItemDetour("magnet.odf");
    void* b = OdfUseItemDetour("magnet.odf");
    Check(a == item.bytes.data() && b == a, "no feature armed: stock bytes");
    Check(item.useCalls == 2, "unarmed: the engine is called per use");
    Check(OdfItemHookTest::CachedItemCount() == 0, "unarmed: no record");
    Check(OdfGetItemSizeDetour("magnet.odf") == item.bytes.size(), "unarmed: stock size");

    OdfUnlockItemDetour("magnet.odf");
    OdfUnlockItemDetour("magnet.odf");
    Check(item.locks == 0 && item.minLocks == 0, "unarmed releases balance");
}

void TestNonOdfNamesBypassTheCache()
{
    ResetEngine();
    OdfItemHookTest::SetOptions(true, true, true);
    FakeItem& item = AddItem("spritea.st", "not an odf");

    void* a = OdfUseItemDetour("spritea.st");
    Check(a == item.bytes.data(), "a sprite table passes through");
    Check(OdfItemHookTest::CachedItemCount() == 0, "no record for a non-odf");
    Check(OdfGetItemSizeDetour("spritea.st") == item.bytes.size(), "non-odf: stock size");

    OdfUnlockItemDetour("spritea.st");
    Check(item.locks == 0 && item.useCalls == 1 && item.unlockCalls == 1, "non-odf: one lock, one unlock");
}

// A stock German objective file the table corrects, ten bytes longer.
const char* const kStockObjective = "Denken Sie an die Tarnung!\r\n";
const char* const kFixedObjective = "Denken Sie an die Tarnung! (Taste G)\r\n";
bool g_german = false;
bool FakeIsGerman()
{
    return g_german;
}

void TestGermanTextFiles()
{
    ResetEngine();
    OdfItemHookTest::SetOptions(true, true, true);
    FakeItem& item = AddItem("ch04004.otf", kStockObjective);
    GermanTextFiles::g_IsGerman = &FakeIsGerman;

    g_german = false;
    Check(OdfGetItemSizeDetour("ch04004.otf") == item.bytes.size(), "not German: stock size");
    Check(OdfUseItemDetour("ch04004.otf") == item.bytes.data(), "not German: stock bytes");
    OdfUnlockItemDetour("ch04004.otf");

    g_german = true;
    const size_t size = OdfGetItemSizeDetour("CH04004.OTF");
    Check(size == std::strlen(kFixedObjective), "German: corrected size before the item is taken");
    Check(item.locks == 0, "the size query leaves no lock");
    const void* text = OdfUseItemDetour("CH04004.OTF");
    Check(text != item.bytes.data() && std::memcmp(text, kFixedObjective, size) == 0, "German: corrected bytes");
    Check(OdfGetItemSizeDetour("ch04004.otf") == size, "same size while held");
    Check(item.locks == 1, "one engine lock for the holder");
    OdfUnlockItemDetour("CH04004.OTF");
    Check(item.locks == 0 && item.minLocks == 0, "German releases balance");

    item.bytes[0] = 'X';
    Check(OdfUseItemDetour("ch04004.otf") == item.bytes.data(), "a mod's version is left alone");
    Check(OdfGetItemSizeDetour("ch04004.otf") == item.bytes.size(), "with its own size");
    OdfUnlockItemDetour("ch04004.otf");
    Check(OdfGetItemSizeDetour("bd15002.otf") == 0, "a listed file the engine lacks has size zero");
    Check(item.locks == 0 && item.minLocks == 0, "stock releases balance");
    GermanTextFiles::g_IsGerman = nullptr;

    for (size_t i = 0; i < GermanTextFiles::kFixCount; ++i)
    {
        const GermanTextFiles::Fix& fix = GermanTextFiles::kFixes[i];
        Check(GermanTextFiles::Find(fix.file) == i, "each file appears once");
        Check(fix.offset + std::strlen(fix.stock) <= fix.size, "the change lies inside the file");
    }
}

void TestUnknownAndNullNames()
{
    ResetEngine();
    OdfItemHookTest::SetOptions(true, false, false);

    Check(OdfUseItemDetour("missing.odf") == nullptr, "an item the engine lacks is null");
    Check(OdfItemHookTest::CachedItemCount() == 0, "a null answer leaves no record");
    OdfUnlockItemDetour("missing.odf");
    Check(g_unknownUnlocks == 1, "an unlock for an unknown name still reaches the engine");

    Check(OdfUseItemDetour(nullptr) == nullptr, "a null name is null");
    Check(OdfGetItemSizeDetour(nullptr) == 0, "a null name has size zero");
    OdfUnlockItemDetour(nullptr);
    Check(g_unknownUnlocks == 1, "a null name is not forwarded to UnlockItem");
}

void TestUnreadableBytesStillTakeARecord()
{
    ResetEngine();
    OdfItemHookTest::SetOptions(true, false, false);
    void* guarded = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_NOACCESS);
    Check(guarded != nullptr, "guard page allocated");
    FakeItem& item = AddItem("broken.odf", "");
    item.servePtr = guarded;
    item.serveSize = 64;

    void* a = OdfUseItemDetour("broken.odf");
    Check(a == guarded, "unreadable bytes are served as the engine gave them");
    Check(LogContains("unreadable item bytes"), "the unreadable copy is logged");
    Check(OdfItemHookTest::CachedRefcount("broken.odf") == 1, "a stock-served holder still has a record");

    void* b = OdfUseItemDetour("broken.odf");
    Check(b == guarded, "the second holder is served the same way");
    Check(OdfItemHookTest::CachedRefcount("broken.odf") == 2 && item.useCalls == 2,
          "the second holder is counted and locked");

    OdfUnlockItemDetour("broken.odf");
    OdfUnlockItemDetour("broken.odf");
    Check(item.locks == 0 && item.minLocks == 0, "stock-served releases balance");
    Check(OdfItemHookTest::CachedItemCount() == 0, "stock-served record released");
    VirtualFree(guarded, 0, MEM_RELEASE);
}

void TestEngineNullOnAHitIsMirrored()
{
    ResetEngine();
    OdfItemHookTest::SetOptions(true, false, false);
    FakeItem& item = AddItem("magnet.odf", kLegacyMagnet);

    void* a = OdfUseItemDetour("magnet.odf");
    Check(a != nullptr, "first use succeeds");
    item.vanished = true;
    Check(OdfUseItemDetour("magnet.odf") == nullptr, "when the engine answers null so does the detour");
    Check(OdfItemHookTest::CachedRefcount("magnet.odf") == 1 && item.locks == 1,
          "a null answer takes no lock and adds no holder");
    item.vanished = false;

    OdfUnlockItemDetour("magnet.odf");
    Check(item.locks == 0 && OdfItemHookTest::CachedItemCount() == 0, "the one real holder releases");
}

void TestOwnedOdfRead()
{
    ResetEngine();
    OdfItemHookTest::SetOptions(false, false, false);
    FakeItem& item = AddItem("avtank.odf", "[HoverCraft]\nflameColor=green\n");
    std::string text;
    Check(OdfReadItemText("avtank.odf", text) && text == item.bytes,
          "ODF read uses the engine-selected item even with compatibility options disabled");
    Check(item.locks == 0 && item.useCalls == 1 && item.unlockCalls == 1,
          "owned read releases its engine lock before returning");
    item.bytes = "replaced";
    Check(text == "[HoverCraft]\nflameColor=green\n", "result owns its bytes after engine release");
    Check(!OdfReadItemText("missing.odf", text) && text.empty() && g_unknownUnlocks == 0,
          "missing items return empty without an unmatched unlock");
    Check(!OdfReadItemText(nullptr, text) && !OdfReadItemText("bad.mesh", text),
          "only ODF names accepted");

    void* guarded = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_NOACCESS);
    Check(guarded != nullptr, "guard page allocated for owned reader");
    item.servePtr = guarded;
    item.serveSize = 64;
    Check(!OdfReadItemText("avtank.odf", text) && text.empty() && item.locks == 0,
          "unreadable bytes fail closed and release the lock");
    item.serveSize = 9u * 1024u * 1024u;
    Check(!OdfReadItemText("avtank.odf", text) && item.locks == 0,
          "oversized reads fail closed and release the lock");
    VirtualFree(guarded, 0, MEM_RELEASE);

    // #1603: the engine's size runs past the end of the bytes it serves. One
    // readable page with nothing committed behind it; the item's last 16
    // bytes sit at the end of that page.
    char* pages = static_cast<char*>(VirtualAlloc(nullptr, 8192, MEM_RESERVE, PAGE_NOACCESS));
    Check(pages != nullptr && VirtualAlloc(pages, 4096, MEM_COMMIT, PAGE_READWRITE) == pages,
          "readable page with a reserved page behind it");
    if (pages)
        std::memset(pages, 'x', 4096);
    FakeItem& tail = AddItem("pagetail.odf", "");
    tail.servePtr = pages + 4096 - 16;
    tail.serveSize = 16;
    Check(OdfReadItemText("pagetail.odf", text) && text == std::string(16, 'x') && tail.locks == 0,
          "a read that ends exactly at the last readable byte succeeds");
    Check(!LogContains("ReadItemText(pagetail.odf)"), "a whole read logs nothing");
    tail.serveSize = 4096;
    Check(!OdfReadItemText("pagetail.odf", text) && text.empty() && tail.locks == 0,
          "a size that runs past the readable bytes fails closed and releases the lock");
    Check(LogContains("ReadItemText(pagetail.odf): game reports 4096 bytes but only 16 are readable"),
          "the short item is named, with both sizes");
    const size_t linesAfterFirst = g_logLines.size();
    Check(!OdfReadItemText("PAGETAIL.ODF", text) && g_logLines.size() == linesAfterFirst,
          "the same item is reported once");
    VirtualFree(pages, 0, MEM_RELEASE);

    ResetEngine();
    OdfItemHookTest::SetOptions(true, false, false);
    FakeItem& shared = AddItem("magnet.odf", kLegacyMagnet);
    void* holder = OdfUseItemDetour("magnet.odf");
    Check(OdfReadItemText("magnet.odf", text) && text == kLegacyMagnet,
          "owned reader sees original text alongside compatibility rewrite holders");
    Check(shared.locks == 1 && OdfItemHookTest::CachedRefcount("magnet.odf") == 1 && holder,
          "owned reader does not disturb another holder's record or engine lock");
    OdfUnlockItemDetour("magnet.odf");
    Check(shared.locks == 0, "remaining holder releases normally");
    OdfItemHookTest::SetEngine(nullptr, nullptr, nullptr);
    Check(!OdfReadItemText("magnet.odf", text) && text.empty(), "unavailable loader fails closed");
}

// The waiting room's file index lacks a map pack's folder, so the store
// serves that folder's own .vxt/.des/.odf through the detours, and only names
// the index does not have.
bool __cdecl FakeIndexHas(const char* name)
{
    return name && g_engine.count(Lower(name)) != 0;
}

void WriteFile(const std::filesystem::path& p, const char* text)
{
    std::ofstream out(p, std::ios::binary);
    out << text;
}

void TestMapFolderItemsServeOnlyIndexGaps()
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "openshim_map_folder_items_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path pack = root / "3686673790";
    const fs::path other = root / "other";
    fs::create_directories(pack);
    fs::create_directories(other);
    const char* kVxt = "avobserv avobserv.des\tx\tNSDF\r\n";
    WriteFile(pack / "uarracda.vxt", kVxt);
    WriteFile(pack / "uarracda.bzn", "bzn");
    WriteFile(pack / "avobserv.des", "NSDF Observer");
    WriteFile(pack / "avtank.odf", "[GameObjectClass]\r\n");
    WriteFile(pack / "uarracda.lua", "-- not served");
    WriteFile(other / "uarracda.vxt", "no bzn beside it");

    Check(MapFolderItems::FindMapFolder({ other, pack }, "uarracda") == pack,
          "the map folder needs both <map>.vxt and <map>.bzn");
    Check(MapFolderItems::FindMapFolder({ other }, "uarracda").empty(), "a lone .vxt is no map folder");
    Check(MapFolderItems::FindMapFolder({ pack }, "..\\uarracda").empty(), "a path is never a map name");

    ResetEngine();
    OdfItemHookTest::SetOptions(true, false, false);
    MapFolderItems::ResetForTesting();
    FakeItem& stockTank = AddItem("avtank.odf", "[GameObjectClass]\r\nstock\r\n");

    MapFolderItems::SetFolder(pack);
    Check(!MapFolderItems::CanServe("uarracda.vxt"), "no index probe means nothing is served");
    MapFolderItems::SetIndexCheck(&FakeIndexHas);

    Check(MapFolderItems::CanServe("uarracda.vxt"), "an index gap in the map folder is servable");
    Check(!MapFolderItems::CanServe("avtank.odf"), "a name the index has is never shadowed");
    Check(!MapFolderItems::CanServe("uarracda.lua"), "only .vxt/.des/.odf are served");
    Check(!MapFolderItems::CanServe("missing.des"), "a file the folder lacks is not servable");

    // The loader asks the size before UseItem for each .des.
    Check(OdfGetItemSizeDetour("avobserv.des") == std::strlen("NSDF Observer"),
          "GetItemSize reports the folder file's size");
    void* vxt = OdfUseItemDetour("UARRACDA.VXT");
    Check(vxt && std::strcmp(static_cast<const char*>(vxt), kVxt) == 0,
          "UseItem serves the folder bytes, NUL-terminated, case-insensitively");
    void* again = OdfUseItemDetour("uarracda.vxt");
    Check(again == vxt && MapFolderItems::Refcount("uarracda.vxt") == 2, "a second holder shares the copy");

    void* tank = OdfUseItemDetour("avtank.odf");
    Check(tank && stockTank.useCalls == 1, "an indexed name still reaches the engine");
    OdfUnlockItemDetour("avtank.odf");
    Check(stockTank.locks == 0, "the engine releases its own item");

    // Switching maps keeps a held copy valid until its last Release.
    MapFolderItems::SetFolder({});
    Check(!MapFolderItems::CanServe("avobserv.des"), "a cleared folder serves nothing new");
    Check(static_cast<const char*>(vxt)[0] == 'a', "a held copy outlives the folder switch");
    OdfUnlockItemDetour("uarracda.vxt");
    OdfUnlockItemDetour("uarracda.vxt");
    Check(MapFolderItems::Refcount("uarracda.vxt") == -1, "the last Release frees a retired copy");
    Check(g_unknownUnlocks == 0, "no served name's unlock reaches the engine");
    Check(OdfUseItemDetour("uarracda.vxt") == nullptr, "with no folder the stock miss returns");

    MapFolderItems::ResetForTesting();
    fs::remove_all(root, ec);
}

std::vector<std::filesystem::path> g_mpRoots;

std::filesystem::path MpFolderFor(const std::string& base)
{
    return MapFolderItems::FindMpDescriptionFolder(g_mpRoots, base);
}

// The waiting room's description load reads <stem>.mpdes; every other .des
// read (SP briefing, instant action, mod select) stays on the engine's file.
void TestMpDescriptionOnlyInsideWaitingRoomLoad()
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "openshim_mpdes_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path pack = root / "3686673790";
    const fs::path other = root / "other";
    fs::create_directories(pack);
    fs::create_directories(other);
    const char* kMp = "Co-op: hold the base with a friend.";
    WriteFile(pack / "misn02b.bzn", "bzn");
    WriteFile(pack / "misn02b.mpdes", kMp);
    WriteFile(pack / "misn02b.des", "pack SP briefing");
    WriteFile(pack / "misn03.bzn", "bzn");
    WriteFile(pack / "empty.bzn", "bzn");
    WriteFile(pack / "empty.mpdes", "");
    WriteFile(other / "misn02b.mpdes", "no bzn beside it");

    Check(MapFolderItems::FindMpDescriptionFolder({ other, pack }, "misn02b") == pack,
          "the .mpdes folder needs <map>.bzn beside it");
    Check(MapFolderItems::FindMpDescriptionFolder({ other }, "misn02b").empty(),
          "a lone .mpdes is no map folder");
    Check(MapFolderItems::FindMpDescriptionFolder({ pack }, "misn03").empty(),
          "a map without .mpdes has no override");
    Check(MapFolderItems::FindMpDescriptionFolder({ pack }, "..\\misn02b").empty(),
          "a path is never a map name");

    ResetEngine();
    OdfItemHookTest::SetOptions(false, false, false);
    MapFolderItems::ResetForTesting();
    MapFolderItems::SetIndexCheck(&FakeIndexHas);
    g_mpRoots = { other, pack };
    const char* kStock = "stock SP briefing";
    FakeItem& stock = AddItem("misn02b.des", kStock);
    FakeItem& stock3 = AddItem("misn03.des", "misn03 stock");
    AddItem("empty.des", "empty stock");

    // No resolver yet: a bracketed load is still stock.
    MapFolderItems::BeginMpDescription();
    Check(OdfGetItemSizeDetour("misn02b.des") == std::strlen(kStock), "no resolver: stock size");
    MapFolderItems::EndMpDescription();

    MapFolderItems::SetMpDescriptionResolver(&MpFolderFor);

    // Outside the waiting room's load: the engine's .des, untouched.
    Check(OdfGetItemSizeDetour("misn02b.des") == std::strlen(kStock), "SP size is the stock .des");
    void* sp = OdfUseItemDetour("misn02b.des");
    Check(sp && std::strcmp(static_cast<const char*>(sp), kStock) == 0 && stock.useCalls == 1,
          "SP reads the engine's own .des");
    OdfUnlockItemDetour("misn02b.des");
    Check(stock.locks == 0 && stock.unlockCalls == 1, "SP releases the engine's item");

    // Inside it, in the loader's order: size, use, unlock.
    MapFolderItems::BeginMpDescription();
    Check(OdfGetItemSizeDetour("MISN02B.DES") == std::strlen(kMp), "the waiting room sizes the .mpdes");
    void* mp = OdfUseItemDetour("misn02b.des");
    Check(mp && std::strcmp(static_cast<const char*>(mp), kMp) == 0,
          "the waiting room reads the .mpdes, NUL-terminated");
    Check(stock.useCalls == 1, "the engine's .des is never opened for it");
    OdfUnlockItemDetour("misn02b.des");
    Check(stock.unlockCalls == 1 && g_unknownUnlocks == 0, "its unlock never reaches the engine");

    // A map with no .mpdes, an empty .mpdes and a non-.des name stay stock.
    Check(OdfGetItemSizeDetour("misn03.des") == std::strlen("misn03 stock"), "no .mpdes: stock size");
    void* m3 = OdfUseItemDetour("misn03.des");
    Check(m3 && stock3.useCalls == 1, "no .mpdes: the engine serves the .des");
    OdfUnlockItemDetour("misn03.des");
    Check(stock3.locks == 0, "no .mpdes: the engine releases it");
    Check(OdfGetItemSizeDetour("empty.des") == std::strlen("empty stock"), "an empty .mpdes is ignored");
    Check(OdfUseItemDetour("misn02b.mpdes") == nullptr, "the .mpdes is never an item by its own name");
    MapFolderItems::EndMpDescription();
    Check(MapFolderItems::MpDescriptionItemCount() == 0, "closing the load drops unheld copies");

    // A copy still held when the load closes stays valid until its Release.
    MapFolderItems::BeginMpDescription();
    void* held = OdfUseItemDetour("misn02b.des");
    MapFolderItems::EndMpDescription();
    Check(held && MapFolderItems::MpDescriptionItemCount() == 1 &&
              static_cast<const char*>(held)[0] == 'C',
          "a held copy outlives the load");
    void* after = OdfUseItemDetour("misn02b.des");
    Check(after && std::strcmp(static_cast<const char*>(after), kStock) == 0,
          "after the load a new holder gets the stock .des");
    OdfUnlockItemDetour("misn02b.des");
    Check(stock.locks == 1 && MapFolderItems::MpDescriptionItemCount() == 0,
          "the held .mpdes copy is released first, and freed");
    OdfUnlockItemDetour("misn02b.des");
    Check(stock.locks == 0 && g_unknownUnlocks == 0, "then the engine's lock; nothing leaks");

    MapFolderItems::ResetForTesting();
    g_mpRoots.clear();
    fs::remove_all(root, ec);
}

} // namespace

int main()
{
    SetShimLogSink(&CaptureLog);

    TestCachedHitStillLocksTheEngine();
    TestSizeBeforeUseMatchesTheServedCopy();
    TestPassthroughRecordCountsEveryHolder();
    TestUnarmedForwardsEverything();
    TestNonOdfNamesBypassTheCache();
    TestGermanTextFiles();
    TestUnknownAndNullNames();
    TestUnreadableBytesStillTakeARecord();
    TestEngineNullOnAHitIsMirrored();
    TestOwnedOdfRead();
    TestMapFolderItemsServeOnlyIndexGaps();
    TestMpDescriptionOnlyInsideWaitingRoomLoad();

    OdfItemHookTest::ResetCache();
    if (OpenShimTest::FailureCount() == 0)
        std::printf("odf_item_hooks_tests: all checks passed\n");
    return OpenShimTest::ExitCode();
}
