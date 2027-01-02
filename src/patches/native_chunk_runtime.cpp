#include "bzr_hooks_internal.h"
#include "native_chunk_mesh.h"
#include "native_chunk_cache.h"
#include "native_chunk_prune.h"
#include "live_object_gate.h"
#include "ogre_entity_liveness.h"
#include "shim_log.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <map>
#include <memory>
#include <mutex>
#include <process.h>
#include <set>
#include <sstream>

namespace BZROpenShim::Hooks
{
namespace
{
struct Ptr
{
    void *rep = nullptr;
    void *info = nullptr;
};
static_assert(sizeof(Ptr) == 8);
using GetMesh = const Ptr *(__thiscall *)(void *);
using GetString = const std::string *(__thiscall *)(void *);
using Singleton = void *(__cdecl *)();
using Open = Ptr *(__thiscall *)(void *, Ptr *, const std::string &, const std::string &, bool, void *);
using Read = size_t(__thiscall *)(void *, void *, size_t);
using Free = void(__cdecl *)(void *);
using Dtor = void(__thiscall *)(void *, unsigned);
// v4: pieces are in their bone's rotated frame and centred on their bounds.
// v3 output used model-axis offsets from the bone pivot and is ignored.
constexpr const char *kNativeFolder = OPENSHIM_CHUNK_CACHE_NATIVE_DIR;
struct Model
{
    std::map<std::string, std::string> pieces;
    bool extracted = false;
};
std::map<std::string, Model> models;
// Generated resource -> piece centre in its bone frame (Ogre axes). Used once
// per chunk, at creation, to move the physical origin onto the geometry.
std::map<std::string, std::array<float, 3>> pieceCenters;
std::mutex modelsMutex;
// Cache verification belongs to startup, before simulation. Keep only bounded
// names/counts, never source geometry or Ogre pointers, across mission hops.
std::map<std::string, std::vector<NativeChunks::CachedPiece>> readyCaches;
bool cachesWarmed = false;
size_t readyPieceCount = 0;
constexpr size_t maxReadyModels = 128;
constexpr size_t maxReadyPieces = 8192;
// Failed cache creation backs off for the rest of the mission. Do not retry
// filesystem writes every render update on a read-only installation.
int stockFallbackState = 0;
std::string lower(std::string s)
{
    for (auto &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string base(std::string s)
{
    auto p = s.find_last_of("/\\");
    if (p != std::string::npos)
        s.erase(0, p + 1);
    p = s.find_last_of('.');
    if (p != std::string::npos)
        s.resize(p);
    return lower(s);
}
// Redux's two-word SharedPtr ABI and StdAllocPolicy are already used by the
// terrain proxy. Release a stream with the owning DLL's virtual destructor
// and allocator, including the final reference; never free Ogre memory in CRT.
// SharedPtrInfo::useCount sits at +0x14 in the shipped build (a mutex-backed
// AtomicScalar follows the vtable; see ogre_script_import_cache.cpp), not the
// header's +4. Decrementing +4 left every stream, and its open file, alive.
constexpr size_t kUseCountOffset = 0x14;
void release(Ptr &p, Free deallocate)
{
    if (!p.rep || !p.info)
        return;
    auto *count = reinterpret_cast<volatile LONG *>(static_cast<uint8_t *>(p.info) + kUseCountOffset);
    // Fail closed: openResource hands back a fresh stream we alone own, so any
    // count but 1 means the layout is not what we think. Leak the stream
    // rather than write into Ogre's block, and say so once.
    if (*count != 1)
    {
        static LONG s_warned = 0;
        if (InterlockedExchange(&s_warned, 1) == 0)
            LogShimA(LogLevel::Warn, "CHUNKCACHE",
                     "[CHUNKCACHE] stream SharedPtr layout check failed (useCount@+0x%X=%ld); streams are left open",
                     static_cast<unsigned>(kUseCountOffset), static_cast<long>(*count));
        p = {};
        return;
    }
    if (InterlockedDecrement(count) == 0)
    {
        auto destructor = reinterpret_cast<Dtor>((*static_cast<void ***>(p.info))[0]);
        destructor(p.info, 0);
        deallocate(p.info);
    }
    p = {};
}
bool readResource(void *manager, const std::string &name, const std::string &group, std::vector<uint8_t> &bytes)
{
    static auto open = ResolveOgreProc<Open>("?openResource@ResourceGroupManager@Ogre@@QAE?AV?$SharedPtr@VDataStream@"
                                             "Ogre@@@2@ABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@"
                                             "@0_NPAVResource@2@@Z");
    static auto free = ResolveOgreProc<Free>("?deallocateBytes@StdAllocPolicy@Ogre@@SAXPAX@Z");
    if (!open || !free)
        return false;
    Ptr stream;
    try
    {
        open(manager, &stream, name, group, false, nullptr);
        if (!stream.rep)
            return false;
        // Redux's DataStream ABI: isReadable, isWriteable, deleting destructor,
        // read. Read into shim-owned storage. getAsString returns an Ogre-owned
        // STL allocation whose large-buffer alignment differs from our CRT.
        auto read = reinterpret_cast<Read>((*static_cast<void ***>(stream.rep))[3]);
        std::array<uint8_t, 16384> block{};
        bytes.clear();
        while (true)
        {
            const size_t n = read(stream.rep, block.data(), block.size());
            if (n > block.size() || bytes.size() + n > 64 * 1024 * 1024)
            {
                release(stream, free);
                bytes.clear();
                return false;
            }
            if (!n)
                break;
            bytes.insert(bytes.end(), block.begin(), block.begin() + n);
        }
        release(stream, free);
        return !bytes.empty();
    }
    catch (...)
    {
        if (stream.rep)
            release(stream, free);
        return false;
    }
}
using ResourceText = std::array<char, LiveObjectGate::kMaxEntityNameLength + 1>;
// Copies an engine string into a fixed buffer, length checked first. Copying a
// freed object's string straight into a std::string allocates whatever length
// the dead memory holds, and the fault that follows leaks it (#1593: 1.4 GB).
bool copyResourceText(const std::string *text, ResourceText &out)
{
    if (!text)
        return false;
    const size_t size = text->size();
    if (!LiveObjectGate::IsEntityNameShaped(size, text->capacity()) || size >= out.size())
        return false;
    std::memcpy(out.data(), text->data(), size);
    out[size] = '\0';
    return true;
}
// A craft breaking up can hand the fragment hooks an Entity Ogre has already
// destroyed. Only one the live scene still owns may be read through.
bool entityUsable(void *entity)
{
    void *const sceneManager = GetOgreSceneManagerRuntime();
    if (sceneManager && OgreEntityLiveness::IsOgreEntityObject(entity) &&
        OgreEntityLiveness::EntityProvenLive(sceneManager, entity))
        return true;
    static uint32_t refused = 0;
    ++refused;
    if ((refused & (refused - 1)) == 0) // 1, 2, 4, 8, ...
        LogChunkDiagnostic("chunknative", L"[CHUNKNATIVE] no live source entity, its mesh was not read (count=%u)\n",
                           refused);
    return false;
}
bool prepare(void *entity, char *sourceName, size_t capacity)
{
    static auto getMesh = ResolveOgreProc<GetMesh>("?getMesh@Entity@Ogre@@QBEABV?$SharedPtr@VMesh@Ogre@@@2@XZ");
    static auto getName =
        ResolveOgreProc<GetString>("?getName@Resource@Ogre@@UBEABV?$basic_string@DU?$char_traits@D@std@@V?$"
                                   "allocator@D@2@@std@@XZ");
    static auto getGroup =
        ResolveOgreProc<GetString>("?getGroup@Resource@Ogre@@UBEABV?$basic_string@DU?$char_traits@D@std@@V?$"
                                   "allocator@D@2@@std@@XZ");
    static auto singleton = ResolveOgreProc<Singleton>("?getSingletonPtr@ResourceGroupManager@Ogre@@SAPAV12@XZ");
    if (!entity || !getMesh || !getName || !getGroup || !singleton || !entityUsable(entity))
        return false;
    const Ptr *mesh = getMesh(entity);
    if (!mesh || !mesh->rep)
        return false;
    ResourceText nameText, groupText;
    if (!copyResourceText(getName(mesh->rep), nameText) || !copyResourceText(getGroup(mesh->rep), groupText))
        return false;
    const std::string name = nameText.data(), group = groupText.data(), key = base(name);
    if (sourceName && capacity)
        strncpy_s(sourceName, capacity, name.c_str(), _TRUNCATE);
    if (models.count(key))
        return models[key].extracted;
    auto &result = models[key];
    const auto started = std::chrono::steady_clock::now();
    void *manager = singleton();
    if (!manager)
        return false;
    std::vector<uint8_t> bytes, skeleton;
    std::string error;
    if (!readResource(manager, name, group, bytes))
        return false;
    auto skeletonName = NativeChunks::SkeletonName(bytes);
    if (skeletonName.empty() || !readResource(manager, skeletonName, group, skeleton))
        return false;
    // Bump kNativeChunkAlgorithmVersion whenever Extract's output changes, so
    // caches written by an older algorithm are not reused.
    constexpr uint8_t kNativeChunkAlgorithmVersion = 3; // 2: open boundary loops of each piece are capped; 3: cap UVs at one tile per 4 m
    uint64_t hash = (14695981039346656037ull ^ kNativeChunkAlgorithmVersion) * 1099511628211ull;
    for (const auto *source : {&bytes, &skeleton})
        for (uint8_t c : *source)
        {
            hash ^= c;
            hash *= 1099511628211ull;
        }
    // Resource names include the content fingerprint: two mods reusing a
    // basename cannot inherit each other's generated meshes, even after hops.
    std::ostringstream hex;
    hex << std::hex << hash;
    const std::string folder = std::string(kNativeFolder) + hex.str();
    const auto root = GetNativeChunkCacheDirectory();
    std::vector<NativeChunks::CachedPiece> cached;
    const auto ready = readyCaches.find(folder);
    const bool reused = ready != readyCaches.end()
                            ? (cached = ready->second, true)
                            : NativeChunks::ReadCache(root / folder, cached, 128 * 1024 * 1024, nullptr,
                                                      NativeChunks::CacheValidationMode::SizeAndMtime);
    NativeChunks::ChunkCapStats capStats;
    if (!reused)
    {
        std::vector<NativeChunks::Piece> pieces;
        if (!NativeChunks::Extract(bytes, skeleton, pieces, error, &capStats))
        {
            LogChunkDiagnostic("chunknative", L"[CHUNKNATIVE] unsupported mesh=%hs reason=%hs\n", name.c_str(),
                               error.c_str());
            return false;
        }
        // Preserve the previous per-group filename policy: an exporter's
        // unusable bone name must not suppress all of its other valid pieces.
        pieces.erase(std::remove_if(pieces.begin(), pieces.end(), [](const NativeChunks::Piece &piece) {
                         return piece.name.empty() || piece.name.size() >= 80 ||
                                piece.name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                                             "0123456789_-") != std::string::npos;
                     }),
                     pieces.end());
        if (!NativeChunks::WriteCache(root / folder, pieces, cached))
            return false;
    }
    if (ready == readyCaches.end() && readyCaches.size() < maxReadyModels &&
        cached.size() <= maxReadyPieces - readyPieceCount)
    {
        readyCaches.emplace(folder, cached);
        readyPieceCount += cached.size();
    }
    uint32_t triangles = 0;
    for (const auto &piece : cached)
    {
        const std::string resource = folder + "/" + piece.name + ".mesh";
        result.pieces[piece.name] = resource;
        pieceCenters[lower(resource)] = {piece.center[0], piece.center[1], piece.center[2]};
        triangles += piece.triangles;
    }
    result.extracted = !result.pieces.empty();
    if (result.extracted)
        NativeChunks::TouchCacheFolder(root / folder);
    LogChunkDiagnostic("chunknative",
                       L"[CHUNKNATIVE] %hs mesh=%hs group=%hs pieces=%zu "
                       L"triangles=%u capLoops=%u openLoops=%u cache=%hs prepareMs=%.3f\n",
                       reused ? "reused" : "generated", name.c_str(), group.c_str(), result.pieces.size(), triangles,
                       capStats.capLoops, capStats.openLoops,
                       (root / folder).string().c_str(),
                       std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
    return result.extracted;
}
// The chunk's legacy matrix is engine memory: touch it only under SEH, with no
// C++ objects in this frame.
bool shiftOriginSafe(uint8_t *objectBytes, const float center[3], double shift[3])
{
    __try
    {
        auto *transform = reinterpret_cast<LegacyMat3 *>(objectBytes + 0x20);
        const float right[3] = {transform->right_x, transform->right_y, transform->right_z};
        const float up[3] = {transform->up_x, transform->up_y, transform->up_z};
        const float front[3] = {transform->front_x, transform->front_y, transform->front_z};
        if (!NativeChunks::FragmentOriginShift(right, up, front, center, shift))
            return false;
        const double x = transform->posit_x + shift[0], y = transform->posit_y + shift[1],
                     z = transform->posit_z + shift[2];
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
            return false;
        transform->posit_x = x;
        transform->posit_y = y;
        transform->posit_z = z;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}
bool prepareCppSafe(void *entity, char *sourceName, size_t capacity)
{
    try
    {
        return prepare(entity, sourceName, capacity);
    }
    catch (...)
    {
        return false;
    }
}
bool prepareSafe(void *entity, char *sourceName, size_t capacity)
{
    __try
    {
        return prepareCppSafe(entity, sourceName, capacity);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}
} // namespace
std::filesystem::path GetNativeChunkCacheDirectory()
{
    return GetMainModuleDirectory() / "openshim" / "cache" / "chunks";
}
bool PrepareNativeChunkPayloads(void *entity, char *sourceName, size_t capacity)
{
    if (!g_EnableChunkMeshProxy)
        return false;
    // Keep lock ownership outside the SEH leaf: a bad engine pointer must
    // not bypass a C++ lock_guard destructor and strand the render thread.
    std::lock_guard<std::mutex> lock(modelsMutex);
    return prepareSafe(entity, sourceName, capacity);
}
void ResetNativeChunkPayloads()
{
    std::lock_guard<std::mutex> lock(modelsMutex);
    models.clear();
    pieceCenters.clear();
    stockFallbackState = 0;
}
namespace
{
// <= 0 or unparsable -> the supplied default only when the variable is absent.
bool readCacheLimit(const char *name, int64_t maxValue, int64_t &out)
{
    char buffer[32] = {};
    const DWORD length = GetEnvironmentVariableA(name, buffer, static_cast<DWORD>(sizeof(buffer)));
    if (length == 0 || length >= sizeof(buffer))
        return false;
    char *end = nullptr;
    const long long value = std::strtoll(buffer, &end, 10);
    if (end == buffer)
        return false;
    out = std::clamp<long long>(value, 0, maxValue);
    return true;
}
} // namespace
// Bounded pruning of the generated chunk cache. Synchronous on purpose: it is
// a few hundred directory entries, and a background thread could delete a
// folder that startup warming or the first mission is about to read.
void PruneNativeChunkCache()
{
    static bool done = false;
    if (done)
        return;
    done = true;
    try
    {
        int64_t maxMB = 256, maxAgeDays = 30; // [General] ChunkCacheMaxMB / ChunkCacheMaxAgeDays
        readCacheLimit("OPENSHIM_CHUNK_CACHE_MAX_MB", 1048576, maxMB);
        readCacheLimit("OPENSHIM_CHUNK_CACHE_MAX_AGE_DAYS", 36500, maxAgeDays);
        NativeChunks::PrunePolicy policy;
        policy.maxBytes = static_cast<uint64_t>(maxMB) * 1024 * 1024;
        policy.maxAgeSeconds = maxAgeDays * 24 * 3600;
        const auto started = std::chrono::steady_clock::now();
        const auto result = NativeChunks::PruneChunkCache(GetNativeChunkCacheDirectory(), policy);
        if (!result.scanned)
            return;
        for (const auto &tree : result.obsoleteTrees)
            LogShimA(LogLevel::Info, "CHUNKCACHE", "removed obsolete cache tree %s", tree.c_str());
        LogShimA(LogLevel::Info, "CHUNKCACHE",
                 "prune removed=%zu freedMB=%.1f kept=%zu sizeMB=%.1f ms=%.1f", result.removed,
                 result.freedBytes / 1048576.0, result.keptModels, result.keptBytes / 1048576.0,
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
    }
    catch (...)
    {
    }
}
void WarmNativeChunkCaches()
{
    if (!g_EnableChunkMeshProxy)
        return;
    try
    {
        std::lock_guard<std::mutex> lock(modelsMutex);
        if (cachesWarmed)
            return;
        cachesWarmed = true;
        const auto start = std::chrono::steady_clock::now();
        const auto root = GetNativeChunkCacheDirectory() / kNativeFolder;
        std::error_code ec;
        std::filesystem::directory_iterator directories(root, ec);
        if (ec)
            return;
        uintmax_t remainingBytes = 64 * 1024 * 1024;
        size_t inspected = 0;
        for (auto end = std::filesystem::directory_iterator(); directories != end; directories.increment(ec))
        {
            if (ec || ++inspected > 512 || readyCaches.size() >= maxReadyModels ||
                readyPieceCount >= maxReadyPieces || !remainingBytes)
                break;
            const auto name = directories->path().filename().string();
            if (name.empty() || name.size() > 16 || name.find_first_not_of("0123456789abcdef") != std::string::npos)
                continue;
            std::vector<NativeChunks::CachedPiece> pieces;
            uintmax_t bytes = 0;
            const bool valid = NativeChunks::ReadCache(directories->path(), pieces, remainingBytes, &bytes,
                                                       NativeChunks::CacheValidationMode::SizeAndMtime);
            remainingBytes -= std::min(remainingBytes, bytes);
            if (!valid || pieces.size() > maxReadyPieces - readyPieceCount)
                continue;
            readyPieceCount += pieces.size();
            readyCaches.emplace(std::string(kNativeFolder) + name, std::move(pieces));
        }
        LogChunkDiagnostic("chunknative", L"[CHUNKNATIVE] startup cache validation models=%zu pieces=%zu ms=%.3f\n",
                           readyCaches.size(), readyPieceCount,
                           std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    catch (...)
    {
        // Cache warming is optional; the guarded first-use path still works.
    }
}
bool TryResolveGeneratedStockChunkFallback(const char *seed, char *out, size_t capacity)
{
    if (!out || !capacity)
        return false;
    out[0] = 0;
    if (!g_EnableChunkMeshProxy)
        return false;
    try
    {
        std::lock_guard<std::mutex> lock(modelsMutex);
        if (stockFallbackState < 0)
            return false;
        constexpr const char *folder = OPENSHIM_CHUNK_CACHE_FALLBACK_DIR;
        if (!stockFallbackState)
        {
            stockFallbackState = -1;
            const auto root = GetNativeChunkCacheDirectory();
            std::error_code ec;
            std::filesystem::create_directories(root / folder, ec);
            if (ec)
                return false;
            for (unsigned kind = 1; kind <= 2; ++kind)
            {
                const auto piece = NativeChunks::StockFallbackMesh(kind);
                if (piece.mesh.empty())
                    return false;
                std::ofstream file(root / folder / (piece.name + ".mesh"), std::ios::binary | std::ios::trunc);
                if (!file)
                    return false;
                file.write(reinterpret_cast<const char *>(piece.mesh.data()),
                           static_cast<std::streamsize>(piece.mesh.size()));
                file.close();
                if (!file)
                    return false;
            }
            stockFallbackState = 1;
            LogChunkDiagnostic("chunknative",
                               L"[CHUNKNATIVE] generated stock debris fallback (2 templates, no asset pack)\n");
        }
        const auto kind = NativeChunks::StockFallbackKind(seed ? seed : "");
        const std::string resource = std::string(folder) + "stock_chunk" + std::to_string(kind) + ".mesh";
        if (resource.size() + 1 > capacity)
            return false;
        strncpy_s(out, capacity, resource.c_str(), _TRUNCATE);
        return true;
    }
    catch (...)
    {
        return false;
    }
}
bool RecenterNativeChunkObject(uint8_t *objectBytes, const char *payloadMeshName, const void *geomRef)
{
    if (!objectBytes || !payloadMeshName || !*payloadMeshName || !g_EnableChunkMeshProxy)
        return false;
    static const bool disabled = EnvFlagEnabled("OPENSHIM_DISABLE_NATIVE_CHUNK_RECENTER");
    if (disabled)
        return false;
    float center[3] = {};
    try
    {
        std::lock_guard<std::mutex> lock(modelsMutex);
        const auto found = pieceCenters.find(lower(payloadMeshName));
        if (found == pieceCenters.end())
            return false;
        std::copy(found->second.begin(), found->second.end(), center);
    }
    catch (...)
    {
        return false;
    }
    if (center[0] == 0 && center[1] == 0 && center[2] == 0)
        return false;
    // ChunkEffect::Simulate integrates, spins, terrain-tests, smokes and
    // finally explodes at this origin only, so moving it once at creation
    // makes the piece tumble and land about its own geometry. The rendered
    // mesh is centred to match; the visible pose at spawn is unchanged.
    double shift[3] = {};
    if (!shiftOriginSafe(objectBytes, center, shift))
        return false;
    if (AcquireChunkLogSlot())
    {
        // Frame check against the fragment's node-local legacy geometry.
        // Redux stores those arrays turned 180 degrees about Y relative to
        // the rendered mesh frame: geo = (-cx, cy, cz) for a piece centre c.
        // (The render side itself matches Redux's own object placement,
        // FUN_006802b0, which is what the origin shift above follows.)
        // Live GOG probe, 1.0.0.46: 86 of 86 pieces across ivsabr, ivrecy
        // (24 rotated bones), ibcmmd and fbcomm2 agree. A miss means this
        // model's piece frame disagrees; diagnostic only, nothing is undone.
        uint32_t count = 0;
        float lo[3] = {}, hi[3] = {};
        if (geomRef && TryComputeChunkGeomLocalBounds(geomRef, count, lo, hi))
        {
            const double expected[3] = {-static_cast<double>(center[0]), center[1], center[2]};
            double miss = 0, extent = 0;
            for (int axis = 0; axis < 3; ++axis)
            {
                const double d = (lo[axis] + hi[axis]) * 0.5 - expected[axis];
                miss += d * d;
                extent = std::max(extent, static_cast<double>(hi[axis] - lo[axis]));
            }
            miss = std::sqrt(miss);
            LogChunkDiagnostic("chunknative",
                               L"[CHUNKNATIVE] recentred obj=0x%08X mesh=%hs shift=(%.3f, %.3f, %.3f) "
                               L"frame=%hs geoCentre=(%.3f, %.3f, %.3f) expected=(%.3f, %.3f, %.3f) miss=%.3f "
                               L"extent=%.3f verts=%u\n",
                               static_cast<uint32_t>(reinterpret_cast<uintptr_t>(objectBytes)), payloadMeshName,
                               shift[0], shift[1], shift[2], miss <= std::max(0.05, extent * 0.02) ? "match" : "MISMATCH",
                               (lo[0] + hi[0]) * 0.5, (lo[1] + hi[1]) * 0.5, (lo[2] + hi[2]) * 0.5, expected[0],
                               expected[1], expected[2], miss, extent, count);
        }
        else
            LogChunkDiagnostic("chunknative",
                               L"[CHUNKNATIVE] recentred obj=0x%08X mesh=%hs shift=(%.3f, %.3f, %.3f) frame=unchecked\n",
                               static_cast<uint32_t>(reinterpret_cast<uintptr_t>(objectBytes)), payloadMeshName,
                               shift[0], shift[1], shift[2]);
    }
    return true;
}
bool TryResolveNativeChunkPayload(const char *mesh, const char *geom, char *out, size_t capacity, bool &handled)
{
    handled = false;
    if (!mesh || !geom || !out || !capacity)
        return false;
    std::lock_guard<std::mutex> lock(modelsMutex);
    auto m = models.find(base(mesh));
    if (m == models.end() || !m->second.extracted)
        return false;
    handled = true;
    const std::string key = base(geom);
    if (key.empty())
        return false;
    auto p = m->second.pieces.find(key);
    // Duplicate-suffixed geometry bones are used by several Redux exporters.
    // Only accept one candidate, and only when the original group is empty.
    if (p == m->second.pieces.end())
    {
        auto match = m->second.pieces.end();
        for (auto i = m->second.pieces.begin(); i != m->second.pieces.end(); ++i)
        {
            if (i->first.size() > key.size() && i->first.compare(0, key.size(), key) == 0 &&
                i->first.find_first_not_of("0123456789", key.size()) == std::string::npos)
            {
                if (match != m->second.pieces.end())
                    return false;
                match = i;
            }
        }
        p = match;
    }
    if (p == m->second.pieces.end())
        return false;
    strncpy_s(out, capacity, p->second.c_str(), _TRUNCATE);
    return out[0] != 0;
}
// ---------------------------------------------------------------------------
// SkinnedGibs payloads. Cached apart from vehicle chunks (gibs/v6/<hash>), so
// generating gibs never rewrites or invalidates a native/v4 cache.
namespace
{
constexpr const char *kGibFolder = OPENSHIM_CHUNK_CACHE_GIBS_DIR;
struct GibModelEntry
{
    bool ready = false;
    BZROpenShim::Hooks::SkinnedGibModelInfo info;
};
std::map<std::string, GibModelEntry> gibModels;
std::mutex gibModelsMutex;
bool safeGibName(const std::string &name)
{
    return !name.empty() && name.size() < 80 &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
               std::string::npos;
}
// <payload root>/<lower mesh basename>/gibs.txt, as written by
// scripts/export_gib_payloads.py:
//   piece <name> bone <bone name> pivot <x> <y> <z> radius <r> tris <n>
// Pieces are in model (bind) space minus the pivot. Every listed mesh must
// exist or the whole override is ignored, so a half-copied pack cannot
// leave a body with missing limbs.
bool loadAuthoredGibs(const std::string &key, BZROpenShim::Hooks::SkinnedGibModelInfo &out)
{
    using namespace BZROpenShim::Hooks;
    if (g_ChunkPayloadResourceDirectories.empty())
        RefreshChunkPayloadResourceDirectories();
    for (const auto &root : g_ChunkPayloadResourceDirectories)
    {
        std::error_code ec;
        const auto folder = root / key;
        const auto manifest = folder / "gibs.txt";
        if (!std::filesystem::is_regular_file(manifest, ec) || ec ||
            std::filesystem::file_size(manifest, ec) > 64 * 1024 || ec)
            continue;
        std::ifstream input(manifest);
        std::string text;
        SkinnedGibModelInfo info;
        info.authored = true;
        info.source = manifest.string();
        bool valid = true;
        while (valid && std::getline(input, text))
        {
            std::istringstream line(text);
            std::vector<std::string> tokens;
            for (std::string token; line >> token;)
                tokens.push_back(token);
            if (tokens.empty() || tokens[0][0] == '#')
                continue;
            const auto pivot = std::find(tokens.begin(), tokens.end(), "pivot");
            if (tokens.size() < 10 || tokens[0] != "piece" || tokens[2] != "bone" || pivot == tokens.end() ||
                pivot - tokens.begin() < 4 || tokens.end() - pivot < 6 || pivot[4] != "radius" ||
                !safeGibName(tokens[1]) || info.pieces.size() >= 64)
            {
                valid = false;
                break;
            }
            SkinnedGibPieceInfo piece;
            for (auto bone = tokens.begin() + 3; bone != pivot; ++bone)
                piece.boneName += (piece.boneName.empty() ? "" : " ") + *bone;
            char *end = nullptr;
            for (int axis = 0; axis < 3 && valid; ++axis)
            {
                piece.offset[axis] = std::strtof(pivot[1 + axis].c_str(), &end);
                valid = end && !*end && std::isfinite(piece.offset[axis]) && std::abs(piece.offset[axis]) < 100000;
            }
            piece.radius = std::strtof(pivot[5].c_str(), &end);
            valid = valid && end && !*end && std::isfinite(piece.radius) && piece.radius >= 0 && piece.radius < 1000;
            piece.weapon = lower(tokens[1]).find("weapon") != std::string::npos;
            piece.resource = key + "/" + tokens[1] + ".mesh";
            valid = valid && std::filesystem::is_regular_file(folder / (tokens[1] + ".mesh"), ec) && !ec;
            info.pieces.push_back(std::move(piece));
        }
        if (valid && !info.pieces.empty())
        {
            out = std::move(info);
            return true;
        }
        LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] ignored invalid authored manifest %hs\n",
                           manifest.string().c_str());
    }
    return false;
}
bool prepareGibs(const std::string &meshName, const std::string &group, BZROpenShim::Hooks::SkinnedGibModelInfo &out)
{
    using namespace BZROpenShim::Hooks;
    const std::string key = base(meshName);
    if (key.empty())
        return false;
    const auto found = gibModels.find(key);
    if (found != gibModels.end())
    {
        if (found->second.ready)
            out = found->second.info;
        return found->second.ready;
    }
    // Any failure below is remembered for the mission: no retry per death.
    auto &entry = gibModels[key];
    const auto started = std::chrono::steady_clock::now();
    if (loadAuthoredGibs(key, entry.info))
    {
        entry.ready = true;
        out = entry.info;
        LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] authored mesh=%hs pieces=%zu manifest=%hs\n",
                           meshName.c_str(), entry.info.pieces.size(), entry.info.source.c_str());
        return true;
    }
    static auto singleton = ResolveOgreProc<Singleton>("?getSingletonPtr@ResourceGroupManager@Ogre@@SAPAV12@XZ");
    void *manager = singleton ? singleton() : nullptr;
    std::vector<uint8_t> bytes, skeleton;
    if (!manager || !readResource(manager, meshName, group, bytes))
        return false;
    const auto skeletonName = NativeChunks::SkeletonName(bytes);
    if (skeletonName.empty() || !readResource(manager, skeletonName, group, skeleton))
    {
        LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] unsupported mesh=%hs reason=no skeleton\n", meshName.c_str());
        return false;
    }
    uint64_t hash = 14695981039346656037ull;
    for (const auto *source : {&bytes, &skeleton})
        for (uint8_t c : *source)
        {
            hash ^= c;
            hash *= 1099511628211ull;
        }
    std::ostringstream hex;
    hex << std::hex << hash;
    const std::string folder = std::string(kGibFolder) + hex.str();
    const auto root = GetNativeChunkCacheDirectory();
    std::vector<NativeChunks::CachedGib> cached;
    const bool reused =
        NativeChunks::ReadGibCache(root / folder, cached, NativeChunks::CacheValidationMode::SizeAndMtime);
    if (!reused)
    {
        std::vector<NativeChunks::GibPiece> gibs;
        std::string error;
        if (!NativeChunks::ExtractGibs(bytes, skeleton, NativeChunks::GibOptions{}, gibs, error))
        {
            LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] unsupported mesh=%hs reason=%hs\n", meshName.c_str(),
                               error.c_str());
            return false;
        }
        if (!NativeChunks::WriteGibCache(root / folder, gibs, cached))
        {
            LogChunkDiagnostic("skinnedgibs", L"[SKINNEDGIBS] cache write failed mesh=%hs dir=%hs\n",
                               meshName.c_str(), (root / folder).string().c_str());
            return false;
        }
    }
    SkinnedGibModelInfo info;
    info.source = (root / folder).string();
    uint32_t triangles = 0;
    for (const auto &gib : cached)
    {
        SkinnedGibPieceInfo piece;
        piece.resource = folder + "/" + gib.piece.name + ".mesh";
        piece.boneName = gib.boneName;
        piece.bone = gib.bone;
        std::copy(gib.piece.center, gib.piece.center + 3, piece.offset);
        piece.radius = gib.radius;
        piece.weapon = gib.weapon;
        triangles += gib.piece.triangles;
        info.pieces.push_back(std::move(piece));
    }
    entry.info = std::move(info);
    entry.ready = !entry.info.pieces.empty();
    if (entry.ready)
    {
        NativeChunks::TouchCacheFolder(root / folder);
        out = entry.info;
    }
    LogChunkDiagnostic("skinnedgibs",
                       L"[SKINNEDGIBS] %hs mesh=%hs group=%hs pieces=%zu triangles=%u cache=%hs prepareMs=%.3f\n",
                       reused ? "reused" : "generated", meshName.c_str(), group.c_str(), entry.info.pieces.size(),
                       triangles, entry.info.source.c_str(),
                       std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
    return entry.ready;
}
bool prepareGibsCppSafe(const std::string &meshName, const std::string &group,
                        BZROpenShim::Hooks::SkinnedGibModelInfo &out)
{
    try
    {
        return prepareGibs(meshName, group, out);
    }
    catch (...)
    {
        return false;
    }
}
bool prepareGibsSafe(const std::string &meshName, const std::string &group,
                     BZROpenShim::Hooks::SkinnedGibModelInfo &out)
{
    __try
    {
        return prepareGibsCppSafe(meshName, group, out);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}
// FractureOnePiece payloads: same piece cache as the gibs under fracture/v1/<hash>/,
// plus fracture.txt (cap statistics) and fracture.none, the negative marker for
// a model that is too small or too sparse, so later deaths and later
// sessions only read and hash the resources.
std::map<std::string, GibModelEntry> fractureModels;
// Hash of a model's mesh and skeleton bytes, by mesh and group, for the
// mission. FracturePerPart looks up one cache folder per part, and reading and
// hashing a whole model for each took 4 to 20 ms on the main thread.
std::map<std::string, uint64_t> fractureSourceHashes;
// A model cut with shed parts left out is its own entry: base name, then the
// exclude key. No excludes keeps the plain base name. A one-part cut
// (FracturePerPart) appends "|in=" and its include key; none keeps the key
// exactly as before.
std::string fractureModelKey(const std::string &meshName, const std::string &excludeKey,
                             const std::string &includeKey = {})
{
    const std::string name = base(meshName);
    if (name.empty())
        return name;
    if (!includeKey.empty())
        return name + '|' + excludeKey + "|in=" + includeKey;
    return excludeKey.empty() ? name : name + '|' + excludeKey;
}
// One cut: the mesh and skeleton bytes are read from Ogre on the main thread,
// everything after that is computation on those bytes and cache files.
struct FractureCutJob
{
    std::string meshName;
    std::filesystem::path directory;
    std::vector<uint8_t> bytes, skeleton;
    std::vector<std::string> excludeBones, includeBones;
};
// Cuts the model and writes the piece cache, or the fracture.none marker for a
// model that does not fracture. Any thread. False when there are no pieces.
bool cutFractureToDisk(const FractureCutJob &job, std::vector<BZROpenShim::NativeChunks::CachedGib> &cached,
                       BZROpenShim::NativeChunks::FractureStats &stats)
{
    using namespace BZROpenShim::Hooks;
    namespace NativeChunks = BZROpenShim::NativeChunks;
    std::error_code ec;
    std::vector<NativeChunks::GibPiece> pieces;
    std::string error;
    NativeChunks::FractureOptions options;
    options.excludeBones = job.excludeBones;
    options.includeBones = job.includeBones;
    if (!NativeChunks::ExtractFracture(job.bytes, job.skeleton, options, pieces, error, &stats))
    {
        // Deterministic in the bytes: remember it on disk too. An
        // out-of-memory failure is not, so it is only skipped this time.
        if (stats.transient)
        {
            LogChunkDiagnostic("skinnedgibs", L"[FRACTURE] skip mesh=%hs reason=%hs (not cached)\n",
                               job.meshName.c_str(), error.c_str());
            return false;
        }
        std::filesystem::create_directories(job.directory, ec);
        std::ofstream marker(job.directory / "fracture.none", std::ios::binary | std::ios::trunc);
        marker << error << '\n';
        marker.close();
        NativeChunks::TouchCacheFolder(job.directory);
        LogChunkDiagnostic("skinnedgibs", L"[FRACTURE] skip mesh=%hs reason=%hs\n", job.meshName.c_str(),
                           error.c_str());
        return false;
    }
    if (!NativeChunks::WriteGibCache(job.directory, pieces, cached))
    {
        LogChunkDiagnostic("skinnedgibs", L"[FRACTURE] cache write failed mesh=%hs dir=%hs\n", job.meshName.c_str(),
                           job.directory.string().c_str());
        return false;
    }
    std::ofstream statsFile(job.directory / "fracture.txt", std::ios::binary | std::ios::trunc);
    statsFile << stats.cuts << ' ' << stats.capLoops << ' ' << stats.fanLoops << ' ' << stats.openLoops << ' '
              << stats.islandSplits << '\n';
    return true;
}
// Background cut for the prewarm (#1465): a cold cut takes up to 2 s, so it
// runs on a low-priority thread and the prewarm then loads it from the cache.
// One at a time. All of this state is guarded by gibModelsMutex; the thread
// only touches its own job, and never takes that mutex.
HANDLE fractureCutThread = nullptr;
FractureCutJob *fractureCutJob = nullptr;
std::set<std::string> failedFractureCuts; // folders a background cut left without a cache
void runFractureCutCpp(const FractureCutJob &job)
{
    try
    {
        const auto started = std::chrono::steady_clock::now();
        std::vector<BZROpenShim::NativeChunks::CachedGib> cached;
        BZROpenShim::NativeChunks::FractureStats stats;
        if (cutFractureToDisk(job, cached, stats))
            BZROpenShim::Hooks::LogChunkDiagnostic(
                "skinnedgibs", L"[FRACTURE] cut in background mesh=%hs part=%hs pieces=%zu ms=%.1f\n",
                job.meshName.c_str(), job.includeBones.empty() ? "" : job.includeBones.front().c_str(), cached.size(),
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
    }
    catch (...)
    {
    }
}
unsigned __stdcall fractureCutProc(void *param)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    __try
    {
        runFractureCutCpp(*static_cast<const FractureCutJob *>(param));
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return 0;
}
// True while a cut is running, after waiting up to waitMs for it. Releases a
// finished one, and remembers its folder if it left nothing to load.
bool fractureCutRunning(DWORD waitMs = 0)
{
    if (!fractureCutThread)
        return false;
    if (WaitForSingleObject(fractureCutThread, waitMs) == WAIT_TIMEOUT)
        return true;
    CloseHandle(fractureCutThread);
    fractureCutThread = nullptr;
    const std::unique_ptr<FractureCutJob> job(fractureCutJob);
    fractureCutJob = nullptr;
    std::error_code ec;
    std::vector<BZROpenShim::NativeChunks::CachedGib> cached;
    if (!std::filesystem::is_regular_file(job->directory / "fracture.none", ec) &&
        !BZROpenShim::NativeChunks::ReadGibCache(job->directory, cached,
                                                 BZROpenShim::NativeChunks::CacheValidationMode::SizeAndMtime))
        failedFractureCuts.insert(job->directory.string());
    return false;
}
// Opens and reads piece files once before the main thread loads them. The
// first open of a file waits for the virus scanner (about 5 ms each on
// Windows Defender), a later one takes 0.04 ms, and a model has dozens of
// pieces. One batch at a time; the handle is guarded by gibModelsMutex and the
// thread owns its list. Only unload and exit wait for it, after asking it to stop.
HANDLE pieceWarmThread = nullptr;
std::atomic<bool> pieceWarmStop{false};
unsigned __stdcall pieceWarmProc(void *param)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const std::unique_ptr<std::vector<std::wstring>> paths(static_cast<std::vector<std::wstring> *>(param));
    for (const std::wstring &path : *paths)
    {
        if (pieceWarmStop.load(std::memory_order_relaxed))
            break;
        const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            continue;
        char block[16384];
        DWORD got = 0;
        while (ReadFile(file, block, sizeof(block), &got, nullptr) && got)
        {
        }
        CloseHandle(file);
    }
    return 0;
}
bool pieceWarmRunning(DWORD waitMs = 0)
{
    if (!pieceWarmThread)
        return false;
    if (WaitForSingleObject(pieceWarmThread, waitMs) == WAIT_TIMEOUT)
        return true;
    CloseHandle(pieceWarmThread);
    pieceWarmThread = nullptr;
    return false;
}
// Moves job to the thread. False, with job untouched, when no thread could be
// started. The caller has checked that no cut is running.
bool startFractureCut(FractureCutJob &job)
{
    auto owned = std::make_unique<FractureCutJob>(std::move(job));
    const uintptr_t thread = _beginthreadex(nullptr, 0, fractureCutProc, owned.get(), 0, nullptr);
    if (!thread)
    {
        job = std::move(*owned);
        return false;
    }
    fractureCutThread = reinterpret_cast<HANDLE>(thread);
    fractureCutJob = owned.release();
    return true;
}
bool prepareFracture(const std::string &meshName, const std::string &group,
                     BZROpenShim::Hooks::SkinnedGibModelInfo &out, bool cachedOnly,
                     const std::vector<std::string> &excludeBones, const std::vector<std::string> &includeBones,
                     bool *pending)
{
    using namespace BZROpenShim::Hooks;
    const std::string excludeKey = NativeChunks::FractureExcludeKey(excludeBones);
    const std::string includeKey = NativeChunks::FractureExcludeKey(includeBones);
    const std::string key = fractureModelKey(meshName, excludeKey, includeKey);
    if (key.empty())
        return false;
    const auto found = fractureModels.find(key);
    if (found != fractureModels.end())
    {
        if (found->second.ready)
            out = found->second.info;
        return found->second.ready;
    }
    // Any failure below is remembered for the mission: no retry per death.
    auto &entry = fractureModels[key];
    // A cached-only call (the mission-start prewarm) that ends without a
    // verdict from the disk cache forgets its entry, so the first real death
    // still generates the cache or retries a failed read as before.
    bool verdict = !cachedOnly;
    struct ForgetWithoutVerdict
    {
        const std::string &key;
        const bool &verdict;
        ~ForgetWithoutVerdict()
        {
            if (!verdict)
                fractureModels.erase(key);
        }
    } forget{key, verdict};
    const auto started = std::chrono::steady_clock::now();
    static auto singleton = ResolveOgreProc<Singleton>("?getSingletonPtr@ResourceGroupManager@Ogre@@SAPAV12@XZ");
    void *manager = singleton ? singleton() : nullptr;
    std::vector<uint8_t> bytes, skeleton;
    if (!manager)
        return false;
    const auto readSource = [&] {
        if (!readResource(manager, meshName, group, bytes))
            return false;
        const auto skeletonName = NativeChunks::SkeletonName(bytes);
        if (!skeletonName.empty() && !readResource(manager, skeletonName, group, skeleton))
        {
            LogChunkDiagnostic("skinnedgibs", L"[FRACTURE] skip mesh=%hs reason=skeleton unreadable\n",
                               meshName.c_str());
            return false;
        }
        return true;
    };
    // Bump kFractureAlgorithmVersion whenever the cutter, caps or FractureOptions
    // defaults change: it is hashed in, so old positive and negative caches miss.
    constexpr uint8_t kFractureAlgorithmVersion = 6; // 3: any skinned hull is one piece (turret models are gated by the caller); 4: cap UVs at one tile per 4 m; 5: split disconnected islands; 6: explicit diffuse byte order
    uint64_t hash = (14695981039346656037ull ^ kFractureAlgorithmVersion) * 1099511628211ull;
    const std::string sourceKey = meshName + '|' + group;
    const auto knownSource = fractureSourceHashes.find(sourceKey);
    if (knownSource != fractureSourceHashes.end())
    {
        hash = knownSource->second; // bytes are only read below if a cut needs them
    }
    else
    {
        if (!readSource())
            return false;
        for (const auto *source : {&bytes, &skeleton})
            for (uint8_t c : *source)
            {
                hash ^= c;
                hash *= 1099511628211ull;
            }
        fractureSourceHashes[sourceKey] = hash;
    }
    // The exclude set after a separator; none leaves the hash as it always was.
    if (!excludeKey.empty())
    {
        hash ^= 0xFFu;
        hash *= 1099511628211ull;
        for (const char c : excludeKey)
        {
            hash ^= static_cast<uint8_t>(c);
            hash *= 1099511628211ull;
        }
    }
    // The include set after its own separator, the same way.
    if (!includeKey.empty())
    {
        hash ^= 0xFEu;
        hash *= 1099511628211ull;
        for (const char c : includeKey)
        {
            hash ^= static_cast<uint8_t>(c);
            hash *= 1099511628211ull;
        }
    }
    std::ostringstream hex;
    hex << std::hex << hash;
    const std::string folder = std::string(OPENSHIM_CHUNK_CACHE_FRACTURE_DIR) + hex.str();
    const auto root = GetNativeChunkCacheDirectory();
    const auto directory = root / folder;
    // The background cut may be writing this very folder, and only one runs at
    // a time. Not a verdict: the next call finds the finished cache.
    if (fractureCutRunning() && (pending || fractureCutJob->directory == directory))
    {
        if (pending)
            *pending = true;
        verdict = false;
        return false;
    }
    std::error_code ec;
    if (std::filesystem::is_regular_file(directory / "fracture.none", ec) && !ec)
    {
        NativeChunks::TouchCacheFolder(directory);
        verdict = true;
        return false; // known not to fracture
    }
    std::vector<NativeChunks::CachedGib> cached;
    int capLoops = -1, openLoops = -1, islandSplits = -1;
    bool reused = NativeChunks::ReadGibCache(directory, cached, NativeChunks::CacheValidationMode::SizeAndMtime);
    if (reused)
    {
        std::ifstream stats(directory / "fracture.txt");
        int cuts = 0, fans = 0;
        if (!(stats >> cuts >> capLoops >> fans >> openLoops))
            capLoops = openLoops = -1;
        else if (!(stats >> islandSplits))
            islandSplits = -1; // cut before island splits were recorded
    }
    else if (cachedOnly)
    {
        return false; // the cutter is left to the first death
    }
    else
    {
        if (bytes.empty() && !readSource())
            return false;
        FractureCutJob job{meshName, directory, std::move(bytes), std::move(skeleton), excludeBones, includeBones};
        // Cut once already this session without leaving a cache (out of memory
        // or a failed write): do not queue it again this mission. Not a
        // verdict, so a death still retries it.
        if (pending && failedFractureCuts.count(job.directory.string()))
        {
            verdict = false;
            return false;
        }
        if (pending && startFractureCut(job))
        {
            *pending = true;
            verdict = false;
            return false;
        }
        NativeChunks::FractureStats stats;
        if (!cutFractureToDisk(job, cached, stats))
            return false;
        capLoops = static_cast<int>(stats.capLoops);
        openLoops = static_cast<int>(stats.openLoops);
        islandSplits = static_cast<int>(stats.islandSplits);
    }
    SkinnedGibModelInfo info;
    info.source = directory.string();
    info.capLoops = capLoops;
    info.openLoops = openLoops;
    uint32_t triangles = 0;
    for (const auto &gib : cached)
    {
        SkinnedGibPieceInfo piece;
        piece.resource = folder + "/" + gib.piece.name + ".mesh";
        piece.boneName = gib.boneName;
        piece.bone = gib.bone;
        std::copy(gib.piece.center, gib.piece.center + 3, piece.offset);
        piece.radius = gib.radius;
        triangles += gib.piece.triangles;
        info.pieces.push_back(std::move(piece));
    }
    entry.info = std::move(info);
    entry.ready = entry.info.pieces.size() >= 2;
    verdict = true;
    if (entry.ready)
    {
        NativeChunks::TouchCacheFolder(directory);
        out = entry.info;
    }
    LogChunkDiagnostic("skinnedgibs",
                       L"[FRACTURE] %hs mesh=%hs group=%hs pieces=%zu triangles=%u capLoops=%d openLoops=%d islandSplits=%d cache=%hs "
                       L"prepareMs=%.3f\n",
                       reused ? "reused" : "generated", meshName.c_str(), group.c_str(), entry.info.pieces.size(),
                       triangles, capLoops, openLoops, islandSplits, entry.info.source.c_str(),
                       std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
    return entry.ready;
}
bool prepareFractureCppSafe(const std::string &meshName, const std::string &group,
                            BZROpenShim::Hooks::SkinnedGibModelInfo &out, bool cachedOnly,
                            const std::vector<std::string> &excludeBones, const std::vector<std::string> &includeBones,
                            bool *pending)
{
    try
    {
        return prepareFracture(meshName, group, out, cachedOnly, excludeBones, includeBones, pending);
    }
    catch (...)
    {
        return false;
    }
}
// An SEH fault skips C++ destructors (/EHsc), so ForgetWithoutVerdict never
// runs: forget the prewarm's entry here, or one bad read would mark the model
// as non-fracturing for the whole mission.
void forgetFractureModel(const std::string &meshName, const std::vector<std::string> &excludeBones,
                         const std::vector<std::string> &includeBones)
{
    try
    {
        fractureModels.erase(fractureModelKey(meshName, NativeChunks::FractureExcludeKey(excludeBones),
                                              NativeChunks::FractureExcludeKey(includeBones)));
    }
    catch (...)
    {
    }
}
bool prepareFractureSafe(const std::string &meshName, const std::string &group,
                         BZROpenShim::Hooks::SkinnedGibModelInfo &out, bool cachedOnly,
                         const std::vector<std::string> &excludeBones, const std::vector<std::string> &includeBones,
                         bool *pending)
{
    __try
    {
        return prepareFractureCppSafe(meshName, group, out, cachedOnly, excludeBones, includeBones, pending);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        if (cachedOnly)
            forgetFractureModel(meshName, excludeBones, includeBones);
        return false;
    }
}
bool captureIdentityCpp(void *entity, char *outName, size_t nameCapacity, char *outGroup, size_t groupCapacity)
{
    static auto getMesh = ResolveOgreProc<GetMesh>("?getMesh@Entity@Ogre@@QBEABV?$SharedPtr@VMesh@Ogre@@@2@XZ");
    static auto getName =
        ResolveOgreProc<GetString>("?getName@Resource@Ogre@@UBEABV?$basic_string@DU?$char_traits@D@std@@V?$"
                                   "allocator@D@2@@std@@XZ");
    static auto getGroup =
        ResolveOgreProc<GetString>("?getGroup@Resource@Ogre@@UBEABV?$basic_string@DU?$char_traits@D@std@@V?$"
                                   "allocator@D@2@@std@@XZ");
    if (!entity || !getMesh || !getName || !getGroup)
        return false;
    try
    {
        const Ptr *mesh = getMesh(entity);
        if (!mesh || !mesh->rep)
            return false;
        const std::string *name = getName(mesh->rep), *group = getGroup(mesh->rep);
        if (!name || !group || name->empty() || name->size() >= nameCapacity || group->size() >= groupCapacity)
            return false;
        strncpy_s(outName, nameCapacity, name->c_str(), _TRUNCATE);
        strncpy_s(outGroup, groupCapacity, group->c_str(), _TRUNCATE);
        return true;
    }
    catch (...)
    {
        return false;
    }
}
} // namespace
bool TryCaptureEntityMeshIdentity(void *entity, char *outName, size_t nameCapacity, char *outGroup,
                                  size_t groupCapacity)
{
    if (!outName || !nameCapacity || !outGroup || !groupCapacity)
        return false;
    outName[0] = outGroup[0] = 0;
    __try
    {
        return captureIdentityCpp(entity, outName, nameCapacity, outGroup, groupCapacity);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}
bool PrepareSkinnedGibPayloads(const std::string &meshName, const std::string &group, SkinnedGibModelInfo &out)
{
    out = {};
    if (meshName.empty())
        return false;
    std::lock_guard<std::mutex> lock(gibModelsMutex);
    return prepareGibsSafe(meshName, group, out);
}
bool PrepareFracturePayloads(const std::string &meshName, const std::string &group, SkinnedGibModelInfo &out,
                             bool cachedOnly, const std::vector<std::string> &excludeBones,
                             const std::vector<std::string> &includeBones, bool *pending)
{
    out = {};
    if (pending)
        *pending = false;
    if (meshName.empty())
        return false;
    std::lock_guard<std::mutex> lock(gibModelsMutex);
    return prepareFractureSafe(meshName, group, out, cachedOnly, excludeBones, includeBones, pending);
}
bool IsFractureCutRunning(uint32_t waitMs)
{
    try
    {
        std::lock_guard<std::mutex> lock(gibModelsMutex);
        return fractureCutRunning(waitMs);
    }
    catch (...)
    {
        return false; // out of memory while releasing a finished cut
    }
}
// None of these may throw: the prewarm tick calls the first two from the
// game's own simulate call, and exit calls the last.
bool IsChunkPieceWarmRunning()
{
    try
    {
        std::lock_guard<std::mutex> lock(gibModelsMutex);
        return pieceWarmRunning();
    }
    catch (...)
    {
        return false;
    }
}
void StopChunkPieceWarm(uint32_t waitMs)
{
    pieceWarmStop = true;
    try
    {
        std::lock_guard<std::mutex> lock(gibModelsMutex);
        pieceWarmRunning(waitMs);
    }
    catch (...)
    {
    }
}
bool StartChunkPieceWarm(const std::vector<std::string> &resources)
{
    try
    {
        std::lock_guard<std::mutex> lock(gibModelsMutex);
        if (resources.empty() || pieceWarmStop || pieceWarmRunning())
            return false;
        const auto root = GetNativeChunkCacheDirectory();
        auto paths = std::make_unique<std::vector<std::wstring>>();
        paths->reserve(resources.size());
        for (const std::string &resource : resources)
            paths->push_back((root / resource).wstring());
        const uintptr_t thread = _beginthreadex(nullptr, 0, pieceWarmProc, paths.get(), 0, nullptr);
        if (!thread)
            return false;
        paths.release(); // the thread's now
        pieceWarmThread = reinterpret_cast<HANDLE>(thread);
        return true;
    }
    catch (...)
    {
        return false; // out of memory or an unusable path: the pieces load directly
    }
}
void ResetSkinnedGibPayloads()
{
    std::lock_guard<std::mutex> lock(gibModelsMutex);
    gibModels.clear();
    fractureModels.clear();
    fractureSourceHashes.clear();
    failedFractureCuts.clear();
}
} // namespace BZROpenShim::Hooks
