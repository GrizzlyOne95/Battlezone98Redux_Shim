#pragma once
// Pure decision rules for the failed-mesh retry limiter
// (src/patches/failed_mesh_retry.cpp). No Windows calls, so
// tests/failed_mesh_retry_policy_tests.cpp can exercise them directly.
//
// The render-node sync FUN_00680BD0 rebuilds an object's Ogre entity and
// scene node (FUN_0067F480) every time it runs while the node is still null.
// When the mesh cannot load (a missing material makes createEntity throw),
// the node stays null and the build is retried every frame for the rest of
// the mission. Per mesh name: when the last retry failed less than
// kRetryIntervalMs ago the call is skipped; otherwise it runs and its result
// is recorded. A success forgets the name. The table holds kMaxNames names;
// a new failure in a full table replaces the name whose last failure is
// oldest. The caller clears it at every mission run-state edge.
//
// Nothing here allocates or throws.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace FailedMeshRetry
    {
        constexpr uint64_t kRetryIntervalMs = 5000;
        constexpr size_t kMaxNames = 64;
        // Stock builds the file name with "%.*s.mesh" and precision 10, so
        // only the first 10 bytes of the name name the mesh.
        constexpr size_t kNameCap = 10;

        struct MeshName
        {
            char text[kNameCap + 1] = {};
        };

        // The mesh name as stock reads it: up to kNameCap bytes, stopping at
        // the first NUL.
        inline MeshName MakeName(const char* src)
        {
            MeshName name;
            if (!src)
                return name;
            for (size_t i = 0; i < kNameCap && src[i] != '\0'; ++i)
                name.text[i] = src[i];
            return name;
        }

        struct Decision
        {
            bool call = true;        // run the stock build
            bool firstLimit = false; // this is the first skip for this name
        };

        class FailureTable
        {
        public:
            // Before a build of `name`.
            Decision Before(const MeshName& name, uint64_t nowMs)
            {
                Decision d;
                Entry* e = Find(name);
                if (!e || nowMs - e->lastFailMs >= kRetryIntervalMs)
                    return d;
                d.call = false;
                d.firstLimit = !e->reported;
                e->reported = true;
                return d;
            }

            // After a build of `name` ran; `loaded` = it produced a node.
            void After(const MeshName& name, bool loaded, uint64_t nowMs)
            {
                Entry* e = Find(name);
                if (loaded)
                {
                    if (e)
                        *e = Entry{};
                    return;
                }
                if (!e)
                {
                    e = FreeOrOldest();
                    *e = Entry{};
                    e->used = true;
                    std::memcpy(e->name, name.text, sizeof(e->name));
                }
                e->lastFailMs = nowMs;
            }

            void Clear()
            {
                m_entries.fill(Entry{});
            }

            size_t Size() const
            {
                size_t n = 0;
                for (const Entry& e : m_entries)
                    n += e.used ? 1 : 0;
                return n;
            }

        private:
            struct Entry
            {
                uint64_t lastFailMs = 0;
                bool used = false;
                bool reported = false;
                char name[kNameCap + 1] = {};
            };

            Entry* Find(const MeshName& name)
            {
                for (Entry& e : m_entries)
                    if (e.used && std::memcmp(e.name, name.text, sizeof(e.name)) == 0)
                        return &e;
                return nullptr;
            }

            Entry* FreeOrOldest()
            {
                Entry* oldest = nullptr;
                for (Entry& e : m_entries)
                {
                    if (!e.used)
                        return &e;
                    if (!oldest || e.lastFailMs < oldest->lastFailMs)
                        oldest = &e;
                }
                return oldest;
            }

            std::array<Entry, kMaxNames> m_entries = {};
        };
    }
}
