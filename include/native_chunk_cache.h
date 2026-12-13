#pragma once
#include "native_chunk_mesh.h"
#include <filesystem>

namespace BZROpenShim::NativeChunks
{
struct CachedPiece
{
    std::string name;
    uint32_t triangles = 0;
    float center[3] = {0, 0, 0};
};
uint64_t Fingerprint(const std::vector<uint8_t> &bytes);
enum class CacheValidationMode
{
    ContentHash,
    SizeAndMtime,
};
// Only complete, bounded manifests with matching payloads are usable.
// The caller supplies a directory keyed by both source resources and emitter
// version. Corrupt, partial or stale caches fail closed and can be regenerated.
// ContentHash re-reads and FNV-hashes every piece file; SizeAndMtime validates
// regular-file type, byte size, and recorded mtime (falling back to ContentHash
// on legacy V4 manifests and upgrading them to V5).
bool ReadCache(const std::filesystem::path &directory, std::vector<CachedPiece> &pieces,
               uintmax_t byteBudget = 128 * 1024 * 1024, uintmax_t *validatedBytes = nullptr,
               CacheValidationMode validation = CacheValidationMode::ContentHash);
// WriteCache split in two: SerializeCache validates and builds the manifest and
// per-piece content hashes in memory (the piece .mesh bytes already exist);
// WriteCache then writes them. Used by tests/native_chunk_bench.cpp.
struct CacheImage
{
    std::string manifest;
    std::vector<CachedPiece> cached;
    std::vector<uint64_t> hashes;
};
bool SerializeCache(const std::vector<Piece> &pieces, CacheImage &image);
bool WriteCache(const std::filesystem::path &directory, const std::vector<Piece> &pieces,
                std::vector<CachedPiece> &cached);
// Skinned gib caches: the same content-validated piece cache plus a
// gibs.cache sidecar carrying each piece's driving bone and bound radius.
// A missing, stale or mismatched sidecar fails the whole cache closed.
struct CachedGib
{
    CachedPiece piece;
    uint16_t bone = 0;
    std::string boneName;
    float radius = 0;
    uint32_t capTriangles = 0;
    bool weapon = false;
};
bool ReadGibCache(const std::filesystem::path &directory, std::vector<CachedGib> &gibs,
                  CacheValidationMode validation = CacheValidationMode::ContentHash);
bool WriteGibCache(const std::filesystem::path &directory, const std::vector<GibPiece> &gibs,
                   std::vector<CachedGib> &cached);
} // namespace BZROpenShim::NativeChunks
