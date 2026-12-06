// dx11_enhanced_refraction_policy.h
//
// SPDX-License-Identifier: MIT
//
// Pure decisions for the DX11 Enhanced special refraction pass
// ([DX11Enhanced] SpecialRefraction, src/patches/dx11_enhanced_refraction.cpp,
// Docs/DX11_ENHANCED_SPECIAL_REFRACTION.md): which special a unit is running,
// whether the local player may see its effect, how the player's own craft
// shows it, and where on screen the effect goes. No Windows, D3D or engine
// types; host-tested in tests/dx11_enhanced_refraction_policy_tests.cpp.
//
// Flag bits, GOG Redux 2.2.301 (owner = *(special+0x18), the unit's obj76;
// the word is obj76+0x14, ObjectLayout kObjStateFlagsOffset):
//   ImageRefract::Activate FUN_004f2d20  owner+0x14 |= 0x40000400
//   ImageRefract::IsActive FUN_004f2ce0  tests 0x40000000
//   RadarDamper::Activate  FUN_005b1d30  owner+0x14 |= 0x20000001
// Both bits of a pair are required, so one stray bit never lights a unit up.
#pragma once

#include <cmath>
#include <cstdint>
#include <optional>

namespace BZROpenShim
{
    namespace RefractionPolicy
    {
        constexpr std::uint32_t kImageRefractActiveBits = 0x40000400u;
        constexpr std::uint32_t kRadarDamperActiveBits = 0x20000001u;

        enum class SpecialKind : std::uint32_t
        {
            None = 0,
            Cloak = 1,     // Phantom VIR, class imagerefract: unit hidden
            RedField = 2,  // RED Field, class radardamper: radar jamming
        };

        inline SpecialKind DecodeSpecial(std::uint32_t stateFlags)
        {
            if ((stateFlags & kImageRefractActiveBits) == kImageRefractActiveBits)
                return SpecialKind::Cloak;
            if ((stateFlags & kRadarDamperActiveBits) == kRadarDamperActiveBits)
                return SpecialKind::RedField;
            return SpecialKind::None;
        }

        // Same team, or an ally per the engine's GameObject::IsAlly; team 0
        // (neutral) and unknown teams are never friendly.
        inline bool IsFriendly(int localTeam, int unitTeam, bool engineSaysAlly)
        {
            if (localTeam <= 0 || unitTeam <= 0)
                return false;
            return unitTeam == localTeam || engineSaysAlly;
        }

        // Who sees an effect (the player is meant to learn what the effects
        // look like, so they are not limited to friendly units):
        //  - a friendly unit always draws;
        //  - a non-friendly unit draws in single player, and in multiplayer
        //    only while MpGateLiftActive() (every peer on the same OpenShim
        //    build, host-authoritative so all peers agree);
        //  - a non-friendly unit never draws without a depth test, which is
        //    what keeps it from showing through terrain.
        // The local player's own craft goes through OwnCraftCue instead.
        inline bool ShouldDraw(SpecialKind kind, bool friendly, bool singlePlayer, bool mpGateLift,
                               bool depthTested)
        {
            if (kind != SpecialKind::Cloak && kind != SpecialKind::RedField)
                return false;
            if (friendly)
                return true;
            if (!depthTested)
                return false;
            return singlePlayer || mpGateLift;
        }

        // View mode 1 is the cockpit view (the CurrentViewMode global; EXU
        // GetCameraView reads the same int), as in
        // weapon_presentation_native_policy.h.
        constexpr int kCockpitViewMode = 1;

        enum class OwnCraftDraw : std::uint32_t
        {
            None = 0,
            Normal = 1, // external view: the same ellipse as any other unit
            Edge = 2,   // cockpit view: screen-edge vignette, centre untouched
        };

        // The local player's own craft with a special active. In cockpit view
        // the camera sits inside the bubble, so the ellipse would smear the
        // whole screen; a screen-edge cue replaces it. An unreadable view
        // mode counts as cockpit, the view where the ellipse would hurt.
        inline OwnCraftDraw OwnCraftCue(SpecialKind kind, std::optional<int> viewMode)
        {
            if (kind != SpecialKind::Cloak && kind != SpecialKind::RedField)
                return OwnCraftDraw::None;
            if (!viewMode || *viewMode == kCockpitViewMode)
                return OwnCraftDraw::Edge;
            return OwnCraftDraw::Normal;
        }

        // Shader kind (gParams.x in shaders/dx11_enhanced_refraction.hlsl):
        // 1/2 the unit ellipses, 3/4 the own-craft screen-edge cues.
        constexpr float kShaderSelfCloakEdge = 3.0f;
        constexpr float kShaderSelfRedEdge = 4.0f;

        inline float ShaderKind(SpecialKind kind, bool edge)
        {
            if (edge)
                return kind == SpecialKind::RedField ? kShaderSelfRedEdge : kShaderSelfCloakEdge;
            return static_cast<float>(static_cast<std::uint32_t>(kind));
        }

        // The RED Field bubble is wider than the hull; the cloak hugs it.
        inline float BubbleScale(SpecialKind kind)
        {
            return kind == SpecialKind::RedField ? 1.6f : 1.0f;
        }

        constexpr float kMaxDistance = 400.0f;
        // Full strength out to 60% of the range, then a linear fade.
        constexpr float kFadeStartFraction = 0.6f;
        // Craft bounding radii are a few metres; reject junk.
        constexpr float kMaxRadius = 100.0f;
        // Effects below this on-screen radius are invisible; skip the draw.
        constexpr float kMinPixelRadius = 2.0f;
        // Screen half-extent (NDC) where a bubble starts fading, and where it
        // is gone, so a unit right beside the camera never smears the view.
        constexpr float kLargeFadeStart = 0.6f;
        constexpr float kLargeFadeEnd = 1.2f;

        inline float DistanceFade(float distance, float maxDistance)
        {
            if (!(distance >= 0.0f) || !(maxDistance > 0.0f) || distance >= maxDistance)
                return 0.0f;
            const float start = maxDistance * kFadeStartFraction;
            if (distance <= start)
                return 1.0f;
            return (maxDistance - distance) / (maxDistance - start);
        }

        struct ScreenEllipse
        {
            float centerX = 0.0f;  // NDC, +x right
            float centerY = 0.0f;  // NDC, +y up
            float radiusX = 0.0f;  // NDC half-extent
            float radiusY = 0.0f;
            float depth = 0.0f;    // NDC depth of the sphere's near point (D3D 0..1)
            float distance = 0.0f; // camera to centre, metres
            float strength = 0.0f; // 0..1, distance and size fade
        };

        // Ogre Matrix4 layout: row-major m[row*4+col], column vectors
        // (clip = projection * view * world).
        inline void TransformPoint(const float m[16], const float in[3], float out[4])
        {
            for (int row = 0; row < 4; ++row)
                out[row] = m[row * 4 + 0] * in[0] + m[row * 4 + 1] * in[1] + m[row * 4 + 2] * in[2] + m[row * 4 + 3];
        }

        // Projects a render-space bounding sphere into the viewport. False
        // (cull) when it is behind the camera, the camera is inside or almost
        // touching it, it is beyond maxDistance, entirely off screen, below
        // kMinPixelRadius, or faded to nothing. `view` and `projection` are
        // the main camera's view and render-system projection matrices.
        inline bool ProjectSphere(const float view[16], const float projection[16], const float center[3],
                                  float radius, float maxDistance, float viewportWidth, float viewportHeight,
                                  ScreenEllipse& out)
        {
            out = ScreenEllipse{};
            if (!std::isfinite(radius) || !(radius > 0.0f) || radius > kMaxRadius ||
                !(viewportWidth > 0.0f) || !(viewportHeight > 0.0f))
                return false;
            float viewPos[4] = {};
            TransformPoint(view, center, viewPos);
            if (!std::isfinite(viewPos[0]) || !std::isfinite(viewPos[1]) || !std::isfinite(viewPos[2]))
                return false;
            // Ogre cameras look down -Z in view space.
            const float depth = -viewPos[2];
            const float distance =
                std::sqrt(viewPos[0] * viewPos[0] + viewPos[1] * viewPos[1] + viewPos[2] * viewPos[2]);
            if (depth - radius < 0.5f || distance <= radius + 0.5f)
                return false;
            const float distanceFade = DistanceFade(distance, maxDistance);
            if (!(distanceFade > 0.0f))
                return false;

            float clip[4] = {};
            TransformPoint(projection, viewPos, clip);
            if (!(clip[3] > 1e-4f))
                return false;
            const float ndcX = clip[0] / clip[3];
            const float ndcY = clip[1] / clip[3];
            const float radiusX = radius * std::fabs(projection[0]) / depth;
            const float radiusY = radius * std::fabs(projection[5]) / depth;
            if (!std::isfinite(ndcX) || !std::isfinite(ndcY) || !std::isfinite(radiusX) || !std::isfinite(radiusY))
                return false;
            if (ndcX + radiusX < -1.0f || ndcX - radiusX > 1.0f || ndcY + radiusY < -1.0f || ndcY - radiusY > 1.0f)
                return false;
            const float pixelRadius = (radiusX * viewportWidth > radiusY * viewportHeight ? radiusX * viewportWidth
                                                                                         : radiusY * viewportHeight) *
                                      0.5f;
            if (pixelRadius < kMinPixelRadius)
                return false;

            const float extent = radiusX > radiusY ? radiusX : radiusY;
            float sizeFade = 1.0f;
            if (extent >= kLargeFadeEnd)
                return false;
            if (extent > kLargeFadeStart)
                sizeFade = (kLargeFadeEnd - extent) / (kLargeFadeEnd - kLargeFadeStart);

            // Near point of the sphere, toward the camera, for the depth test.
            const float pull = 1.0f - radius / distance;
            const float nearPoint[3] = { viewPos[0] * pull, viewPos[1] * pull, viewPos[2] * pull };
            float nearClip[4] = {};
            TransformPoint(projection, nearPoint, nearClip);
            float nearDepth = nearClip[3] > 1e-4f ? nearClip[2] / nearClip[3] : 0.0f;
            if (!std::isfinite(nearDepth) || nearDepth < 0.0f)
                nearDepth = 0.0f;
            if (nearDepth > 1.0f)
                nearDepth = 1.0f;

            out.centerX = ndcX;
            out.centerY = ndcY;
            out.radiusX = radiusX;
            out.radiusY = radiusY;
            out.depth = nearDepth;
            out.distance = distance;
            out.strength = distanceFade * sizeFade;
            return out.strength > 0.0f;
        }

        // ---- mesh method ---------------------------------------------------
        //
        // A unit whose Ogre::Entity can be proven live is drawn with its own
        // mesh instead of the ellipse: a Phantom VIR swaps that Entity's
        // materials to a refraction material and moves it into
        // kMeshRenderQueueGroup; a RED Field gets a shim-owned shell Entity of
        // the same mesh (sharing its skeleton) attached to the unit's node.
        // Bridge root = *(GameObject+0xF0), GOG Redux 2.2.301
        // (GameObject per-frame FUN_004db100 0x004DB484..0x004DB498 pushes it
        // to the bridge update FUN_00680bd0):
        //   root+0x00 obj76         (0x00680C75 matrix at +0x20)
        //   root+0x94 Ogre::Entity* (0x00680C06; setRenderQueueGroup = vtable+0xC8)
        //   root+0x98 SceneNode*    (0x00680BFA; setOrientation +0x24, setPosition +0x2C)
        //   root+0x9C alpha-fade wrapper (0x00680EF9; FUN_006616a0 edits the
        //             SubEntity materials while it exists)
        // FUN_00680bd0 sets the Entity's group every sim frame: 6 own craft,
        // 7 otherwise, then 0 when obj76+0x14 & 0x50000000 (0x00680EBE) or the
        // fade obj76+0xD0 > 0.999 (0x00680FB4).

        // Copy seam and mesh group. Stock uses nothing between 50 (world
        // sprites) and 60 (screen-space cUI widgets and text, see
        // reverse_engineering/notes/redux_scene_ui_boundary_20260921.md), so
        // a group 59 only exists while a refraction mesh is queued. The scene
        // copy runs at the start of the first group >= kSceneSeamGroup: 59
        // when a mesh is queued (the copy then precedes the mesh, and the
        // mesh precedes every screen-space group, so it never hides UI text),
        // 60 otherwise (unchanged from the ellipse-only pass). 59 is inside
        // the Glow mask's 10..90 range; the materials carry a `scheme glow`
        // technique that writes no colour.
        constexpr unsigned kMeshRenderQueueGroup = 59;
        constexpr unsigned kSceneSeamGroup = kMeshRenderQueueGroup;
        static_assert(kMeshRenderQueueGroup > 50 && kMeshRenderQueueGroup < 60,
                      "between the world sprites and the first screen-space group");

        // RED Field shell: vertices pushed out along the normal by this
        // fraction of the mesh bounding radius.
        constexpr float kShellInflateFraction = 0.03f;

        // Renderable custom parameter the mesh shaders read (inflate, strength,
        // seed, bounding radius). LocalDamage owns 1400..1410.
        constexpr unsigned kMeshCustomParameter = 1420;

        // Records in flight at once; units beyond it keep the ellipse.
        constexpr unsigned kMaxMeshUnits = 32;

        enum class DrawMethod : std::uint32_t
        {
            None = 0,
            Ellipse = 1,
            Mesh = 2,
        };

        // How a unit that passed the visibility rule is drawn.
        //  - meshPathReady: assets, Ogre exports and the scene texture are
        //    usable this session;
        //  - entityProven: the Entity at root+0x94 passed the RTTI check and
        //    the SceneManager maps its name back to it, and root+0x98 is its
        //    parent node;
        //  - fadeWrapperActive: root+0x9C is set, so FUN_006616a0 is editing
        //    the Entity's materials. Only the cloak swaps them; the RED shell
        //    leaves the unit's Entity alone.
        inline DrawMethod ChooseDrawMethod(SpecialKind kind, bool meshPathReady, bool entityProven,
                                           bool fadeWrapperActive)
        {
            if (kind != SpecialKind::Cloak && kind != SpecialKind::RedField)
                return DrawMethod::None;
            if (!meshPathReady || !entityProven)
                return DrawMethod::Ellipse;
            if (kind == SpecialKind::Cloak && fadeWrapperActive)
                return DrawMethod::Ellipse;
            return DrawMethod::Mesh;
        }

        enum class MeshRecordAction : std::uint32_t
        {
            Keep = 0,    // still drawn with the mesh
            Restore = 1, // give the Entity its materials back / destroy the shell
            Forget = 2,  // drop the record without touching the Entity
        };

        // What happens to a unit already drawn with the mesh, each frame and
        // at every lifecycle edge (decloak, RED off, death or slot reuse,
        // option or profile off, mission end):
        //  - the SceneManager it was made in is gone or replaced, or its
        //    Entity is no longer proven live, or it is no longer the same
        //    unit: Forget (never write to an Entity the scene does not own,
        //    nor to another unit's Entity that reuses the address and name
        //    space, e.g. a wreck: putting group 0 back on it would hide it);
        //  - still wanted: Keep;
        //  - otherwise Restore.
        // sameObject: the arena sequence (+0x15C) is unchanged, root+0x94 is
        // still the recorded Entity and its parent node is still root+0x98.
        // The shell itself is shim-owned: it is destroyed whenever the
        // record ends and the shell is proven live, whatever this returns.
        inline MeshRecordAction DecideMeshRecord(bool stillWanted, bool sameObject, bool entityProven,
                                                 bool sameSceneManager)
        {
            if (!sameSceneManager || !entityProven || !sameObject)
                return MeshRecordAction::Forget;
            if (stillWanted)
                return MeshRecordAction::Keep;
            return MeshRecordAction::Restore;
        }

        // The ellipse is drawn for a unit only when the mesh does not cover it.
        inline bool DrawEllipse(SpecialKind kind, bool coveredByMesh)
        {
            return (kind == SpecialKind::Cloak || kind == SpecialKind::RedField) && !coveredByMesh;
        }

        // The render queue group the game last set (FUN_00680bd0 runs once
        // per sim frame) is remembered so a restore puts it back. A frame
        // without a sim tick still reads the mesh group; that is not the
        // game's value and keeps the previous one.
        inline unsigned NextGameGroup(unsigned remembered, unsigned observed)
        {
            return observed == kMeshRenderQueueGroup ? remembered : observed;
        }
    }
}
