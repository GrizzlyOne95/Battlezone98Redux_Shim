// mesh_bone_assignments.cpp
// BZR Open Shim - a mesh that names a skeleton but has a part with no bone
// assignments crashes the first time it animates on the CPU (#1762): Ogre's
// Mesh::softwareVertexBlend reads the part's blend-indices element without
// checking that there is one.
//
// Ogre compiles a mesh's assignments when its first entity sets up animation.
// After it has, give each part that still has none a full weight on bone 0, the
// root, and compile again. The part then moves rigidly with the unit, and every
// later skinning path finds the data it expects.
#include "mesh_bone_assignments.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "patcher.h"
#include <Windows.h>
#include <cstdint>
#include <cstring>
#include <string>

namespace BZROpenShim
{
    namespace Hooks
    {
        namespace
        {
            // Ogre::VertexBoneAssignment_s.
            struct BoneAssignment
            {
                uint32_t vertexIndex;
                uint16_t boneIndex;
                float weight;
            };
            static_assert(sizeof(BoneAssignment) == 12, "Ogre::VertexBoneAssignment_s layout");

            // Ogre::SharedPtr<Skeleton>; only the object pointer is read.
            struct SkeletonRef
            {
                void* skeleton;
            };

            using FnMeshVoid = void(__thiscall*)(void* mesh);
            using FnGetSkeleton = const SkeletonRef*(__thiscall*)(void* mesh);
            using FnGetU16 = uint16_t(__thiscall*)(void* self);
            using FnPtrAt16 = void*(__thiscall*)(void* mesh, uint16_t index);
            using FnFindElement = const void*(__thiscall*)(void* declaration, int semantic, uint16_t index);
            using FnAddAssignment = void(__thiscall*)(void* meshOrSubMesh, const BoneAssignment& assignment);
            using FnGetName = const std::string*(__thiscall*)(void* resource);

            constexpr int kVesBlendIndices = 3;
            constexpr long kMaxLogs = 32;

            FnMeshVoid g_UpdateAssignments = nullptr;
            FnGetSkeleton g_GetSkeleton = nullptr;
            FnGetU16 g_GetNumBones = nullptr;
            FnGetU16 g_GetNumSubMeshes = nullptr;
            FnPtrAt16 g_GetSubMesh = nullptr;
            FnPtrAt16 g_GetVertexData = nullptr; // 0 = shared, i + 1 = submesh i
            FnFindElement g_FindElement = nullptr;
            FnAddAssignment g_AddToMesh = nullptr;
            FnAddAssignment g_AddToSubMesh = nullptr;
            FnGetName g_GetName = nullptr;

            InlineDetour32 g_Detour{};
            bool g_Installed = false;
            bool g_FailureLogged = false;
            volatile long g_Logs = 0;

            // Vertices of a part with no blend data, or 0 when it needs nothing.
            uint32_t UnassignedVertices(void* vertexData)
            {
                if (!vertexData)
                    return 0; // the part uses the mesh's shared vertices
                auto* bytes = static_cast<uint8_t*>(vertexData);
                void* declaration = *reinterpret_cast<void**>(bytes + 0x04);
                const uint32_t vertexCount = *reinterpret_cast<uint32_t*>(bytes + 0x14);
                if (!declaration || g_FindElement(declaration, kVesBlendIndices, 0))
                    return 0;
                return vertexCount;
            }

            void AssignToRoot(FnAddAssignment add, void* owner, uint32_t vertexCount)
            {
                for (uint32_t vertex = 0; vertex < vertexCount; ++vertex)
                    add(owner, BoneAssignment{ vertex, 0, 1.0f });
            }

            // Mesh::_updateCompiledBoneAssignments, thiscall, no arguments.
            void __fastcall UpdateAssignmentsHook(void* mesh, void*)
            {
                g_UpdateAssignments(mesh);

                const SkeletonRef* ref = g_GetSkeleton(mesh);
                if (!ref || !ref->skeleton || g_GetNumBones(ref->skeleton) == 0)
                    return;

                uint32_t parts = 0;
                if (const uint32_t count = UnassignedVertices(g_GetVertexData(mesh, 0)))
                {
                    AssignToRoot(g_AddToMesh, mesh, count);
                    ++parts;
                }
                const uint16_t subMeshes = g_GetNumSubMeshes(mesh);
                for (uint16_t i = 0; i < subMeshes; ++i)
                {
                    const uint32_t count = UnassignedVertices(
                        g_GetVertexData(mesh, static_cast<uint16_t>(i + 1)));
                    if (count == 0)
                        continue;
                    AssignToRoot(g_AddToSubMesh, g_GetSubMesh(mesh, i), count);
                    ++parts;
                }
                if (parts == 0)
                    return;

                g_UpdateAssignments(mesh);
                if (InterlockedIncrement(&g_Logs) <= kMaxLogs)
                {
                    const std::string* name = g_GetName(mesh);
                    Log(L"[MESHGUARD] \"%hs\" has a skeleton but %u part(s) with no bone assignments; "
                        L"attached to the root bone\n", name ? name->c_str() : "?", parts);
                }
            }

            void LogFailureOnce(const wchar_t* reason)
            {
                if (!g_FailureLogged)
                    Log(L"[MESHGUARD] Not installed: %s\n", reason);
                g_FailureLogged = true;
            }
        }

        void InstallMeshBoneAssignmentFixIfPossible()
        {
            if (g_Installed || !GetModuleHandleA("OgreMain.dll"))
                return;

            auto* body = ResolveOgreProc<uint8_t*>("?_updateCompiledBoneAssignments@Mesh@Ogre@@QAEXXZ");
            g_GetSkeleton = ResolveOgreProc<FnGetSkeleton>(
                "?getSkeleton@Mesh@Ogre@@QBEABV?$SharedPtr@VSkeleton@Ogre@@@2@XZ");
            g_GetNumBones = ResolveOgreProc<FnGetU16>("?getNumBones@Skeleton@Ogre@@UBEGXZ");
            g_GetNumSubMeshes = ResolveOgreProc<FnGetU16>("?getNumSubMeshes@Mesh@Ogre@@QBEGXZ");
            g_GetSubMesh = ResolveOgreProc<FnPtrAt16>("?getSubMesh@Mesh@Ogre@@QBEPAVSubMesh@2@G@Z");
            g_GetVertexData = ResolveOgreProc<FnPtrAt16>(
                "?getVertexDataByTrackHandle@Mesh@Ogre@@QAEPAVVertexData@2@G@Z");
            g_FindElement = ResolveOgreProc<FnFindElement>(
                "?findElementBySemantic@VertexDeclaration@Ogre@@UBEPBVVertexElement@2@W4VertexElementSemantic@2@G@Z");
            g_AddToMesh = ResolveOgreProc<FnAddAssignment>(
                "?addBoneAssignment@Mesh@Ogre@@QAEXABUVertexBoneAssignment_s@2@@Z");
            g_AddToSubMesh = ResolveOgreProc<FnAddAssignment>(
                "?addBoneAssignment@SubMesh@Ogre@@QAEXABUVertexBoneAssignment_s@2@@Z");
            g_GetName = ResolveOgreProc<FnGetName>(
                "?getName@Resource@Ogre@@UBEABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@XZ");
            if (!body || !g_GetSkeleton || !g_GetNumBones || !g_GetNumSubMeshes || !g_GetSubMesh ||
                !g_GetVertexData || !g_FindElement || !g_AddToMesh || !g_AddToSubMesh || !g_GetName)
            {
                LogFailureOnce(L"OgreMain exports unresolved");
                return;
            }
            // The export is an incremental-link `jmp rel32`; calls inside Ogre
            // reach the body through it too.
            if (body[0] == 0xE9)
            {
                int32_t rel = 0;
                std::memcpy(&rel, body + 1, sizeof(rel));
                body += 5 + rel;
            }

            // push esi / push edi / mov edi,ecx / cmp byte ptr [edi+160h],0.
            // Position-independent; the branch after it is not overwritten.
            static const uint8_t kExpected[] =
                { 0x56, 0x57, 0x8B, 0xF9, 0x80, 0xBF, 0x60, 0x01, 0x00, 0x00, 0x00 };
            const uintptr_t target = reinterpret_cast<uintptr_t>(body);
            if (!ExpectedBytesMatchAt(target, kExpected, sizeof(kExpected)) ||
                !InstallInlineDetour32(g_Detour, target, reinterpret_cast<void*>(UpdateAssignmentsHook),
                                       sizeof(kExpected), kExpected, sizeof(kExpected),
                                       BZROpenShim::PublishTrampolineSlot(g_UpdateAssignments)))
            {
                LogFailureOnce(L"unexpected bytes in Mesh::_updateCompiledBoneAssignments");
                return;
            }
            g_UpdateAssignments = reinterpret_cast<FnMeshVoid>(g_Detour.trampoline);
            g_Installed = true;
            Log(L"[MESHGUARD] Installed the missing bone assignment fix at 0x%08X\n",
                static_cast<uint32_t>(target));
        }
    }
}
