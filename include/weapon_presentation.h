#pragma once

// Engine-independent weapon presentation. Native hooks supply
// copied identities/poses; this layer never reads game memory or changes aim.
// The native adapter remains gated pending live Windows lifetime/order
// qualification. See Docs/WEAPON_PRESENTATION_IMPLEMENTATION.md.

#include "weapon_convergence.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace BZROpenShim::WeaponPresentation
{
    using Matrix = WeaponConvergence::Matrix;

    inline constexpr float kRecoilKick = 0.6f;
    inline constexpr float kRecoilReturnSpeed = 3.0f;
    inline constexpr size_t kMeshIdBytes = 8;
    inline constexpr size_t kMaxBindings = 4096;

    struct MuzzleRenderConfig
    {
        std::string effect;
        float duration = 0.08f;
        WeaponConvergence::Vec3 offset = {};
        bool Valid() const noexcept;
    };

    struct FlashConfig
    {
        std::string effect;
        float duration = 0.0f;
        std::string mesh = {};
        std::string material = {};
        float startScale = 1;
        float finishScale = 1;
        WeaponConvergence::Vec3 offset = {};
        float rollDegrees = 0;
        MuzzleRenderConfig muzzleRender = {};
        bool IsMesh() const noexcept { return !mesh.empty(); }
        bool Valid() const noexcept;
    };

    // An absent value inherits. An explicitly empty name disables; malformed
    // duration must be supplied as an invalid value, never as "absent".
    FlashConfig ResolveFlashConfig(const FlashConfig& parent,
        std::optional<std::string_view> name,
        std::optional<float> duration);

    using MeshId = std::array<char, kMeshIdBytes>;
    std::optional<MeshId> ParseMeshId(std::string_view name) noexcept;
    // Lower-cased copy of a C string into folded; false when empty or longer than
    // kMeshIdBytes (a longer name can never match a native node). Reads name unguarded.
    bool FoldNodeName(const char* name, char (&folded)[kMeshIdBytes + 1], size_t& length) noexcept;
    bool ValidPose(const Matrix& pose) noexcept;

    struct MeshNodeView
    {
        MeshId id = {};
        uintptr_t child = 0;
        uintptr_t sibling = 0;
    };
    using ReadMeshNode = bool (*)(uintptr_t, MeshNodeView&, void*);
    enum class MeshLookupStatus { Found, NotFound, Ambiguous, InvalidGraph, LimitExceeded };
    struct MeshLookupResult
    {
        MeshLookupStatus status = MeshLookupStatus::NotFound;
        uintptr_t node = 0;
    };
    // Reader must validate the memory/lifetime. Traverse bounded child/sibling
    // edges; refuse cycles, duplicate matches, failed reads and partial graphs.
    MeshLookupResult FindMeshNode(uintptr_t root, const MeshId& id,
        ReadMeshNode read, void* user, size_t limit = kMaxBindings);

    // One native node's local MAT_3D (relative to its parent) and parent edge.
    struct NodeFrameView
    {
        Matrix local = WeaponConvergence::Identity();
        uintptr_t parent = 0;
    };
    using ReadNodeFrame = bool (*)(uintptr_t, NodeFrameView&, void*);
    inline constexpr size_t kMaxNodeDepth = 64;
    // World frame of `node`, composed the way obj_rel_parent_matrix(node, nullptr)
    // does it: node.local * parent.local * ... up to the parentless node, which
    // must be `root`. Refuses failed reads, cycles, a chain that ends anywhere
    // but `root`, chains deeper than `limit` and an invalid composed pose.
    bool ComposeNodeWorld(uintptr_t root, uintptr_t node, ReadNodeFrame read,
        void* user, Matrix& out, size_t limit = kMaxNodeDepth);

    struct Identity
    {
        uintptr_t address = 0;
        uint64_t lifetime = 0; // native object lifetime/handle, not just address
        bool Valid() const noexcept { return address != 0 && lifetime != 0; }
        bool operator==(const Identity& rhs) const noexcept;
        bool operator<(const Identity& rhs) const noexcept;
    };

    struct BindingToken
    {
        uint64_t epoch = 0;
        uint64_t serial = 0;
        bool Valid() const noexcept { return epoch != 0 && serial != 0; }
    };

    struct Settings
    {
        bool muzzleFlash = false;
        bool meshRecoil = false;
    };

    struct RecoilBinding
    {
        Identity node;
        Matrix unrecoiledPose = WeaponConvergence::Identity();
        float distance = kRecoilKick;
        float returnSpeed = kRecoilReturnSpeed;
    };

    struct AnimationBinding
    {
        std::string clip;
        float length = 0.0f;
        float playbackRate = 1.0f;
        bool cockpit = true;
        bool spin = false; // maintain phase while accepted shots renew the hold
        float hold = 0.15f;
        // Optional animation-time completion limit, independent of Ogre's
        // resource length. Short resources can hold their final pose to it.
        float completionLimit = 0.0f; // 0 = length
        bool holdAtEnd = false;
        bool Valid() const noexcept;
    };

    // Alternate flash placement for one bound weapon: the mesh offset and the
    // muzzleRender offset that replace flash.offset / flash.muzzleRender.offset
    // for a shot fired with cockpit placement (craft cockpitFlashOffset<N>).
    struct FlashOffsets
    {
        WeaponConvergence::Vec3 mesh = {};
        WeaponConvergence::Vec3 render = {};
        bool Valid() const noexcept;
    };

    struct BindRequest
    {
        Identity owner;
        Identity weapon;
        FlashConfig flash;
        // Optional cockpit placement; an invalid value is dropped at Bind.
        std::optional<FlashOffsets> cockpitFlash;
        std::optional<RecoilBinding> recoil;
        // A present animation takes precedence over the generated node slide.
        std::optional<AnimationBinding> animation;
    };

    struct ShotResult
    {
        bool observed = false;
        bool flashStarted = false;
        bool recoilReset = false;
    };

    struct MeshFlashToken
    {
        uint32_t id = 0;
        uint64_t cookie = 0;
        explicit operator bool() const noexcept { return id != 0; }
    };

    class Backend
    {
    public:
        virtual ~Backend() = default;
        // storage has a stable address until detach clears it or native
        // back-references are proven gone. Ogre scene loss alone is insufficient.
        // Native renderers can keep &storage and zero it on expiry.
        // Backend methods must catch native faults, validate identities and run
        // only on the engine's safe rendering thread. No callbacks from Fire.
        virtual bool CreateFlash(std::string_view effect, const Matrix& pose,
            void*& storage) noexcept = 0;
        // Updating passes the same stable slot: native Attach stores its
        // address again. A local temporary slot would leave a dangling write.
        virtual bool UpdateFlash(void*& storage, const Matrix& pose) noexcept = 0;
        virtual bool DetachFlash(void*& storage) noexcept = 0;
        // This writes a presentation pose only; never the gameplay MAT_3D.
        virtual bool ApplyRecoil(const Identity& owner, const Identity& node,
            const Matrix& visualPose) noexcept = 0;
        virtual bool ApplyAnimation(const Identity&, const AnimationBinding&,
            float, bool) noexcept { return false; }
        // EXU owns these pool entries. IDs are values, never native pointers.
        virtual bool CreateMeshFlash(const FlashConfig&, const Identity&,
            const Matrix&, float, MeshFlashToken&) noexcept { return false; }
        virtual bool CancelMeshFlash(MeshFlashToken&) noexcept { return false; }
    };

    struct Snapshot
    {
        size_t bindings = 0;
        size_t retiredBindings = 0;
        size_t nativeAttachments = 0;
        size_t sharedRecoilNodes = 0;
        size_t sharedAnimationClips = 0;
        size_t meshFlashAttachments = 0;
    };

    class Runtime
    {
    public:
        Runtime();
        ~Runtime();
        Runtime(const Runtime&) = delete;
        Runtime& operator=(const Runtime&) = delete;
        Runtime(Runtime&&) = delete;
        Runtime& operator=(Runtime&&) = delete;

        void Configure(Settings settings) noexcept;
        // Production bridge passes true (presentation only; runs in every session).
        // A transition out invalidates tokens and queues restoration/detach.
        void SetSession(bool singleplayer, bool missionRunning) noexcept;
        bool AcceptingBindings() const noexcept;
        std::optional<BindingToken> Bind(const BindRequest& request);
        bool Release(BindingToken token) noexcept;

        // Called only AFTER the native path has accepted/committed a shot.
        // Serial is monotonically increasing per binding, including pellets'
        // shared logical shot. Matrix is the copied final factory argument.
        // cockpitPlacement selects the binding's cockpitFlash offsets (when
        // bound) for each flash layer this shot starts; that choice holds for
        // the flash's life, including SetMuzzlePose refreshes.
        ShotResult Fire(BindingToken token, uint64_t shotSerial,
            const Matrix& committedPose, bool cockpitPlacement = false) noexcept;
        bool SetMuzzlePose(BindingToken token, const Matrix& worldPose) noexcept;
        // Static-translation node contract: refresh live orientation without
        // recapturing rest from an already displaced renderer pose.
        bool SetRecoilPose(const Identity& owner, const Identity& node,
            const Matrix& unrecoiledPose) noexcept;
        // Stage a copy for the native-to-Ogre writer; the source gameplay
        // matrix remains untouched, including when stock aiming writes again.
        bool TryGetVisualRecoilPose(const Identity& owner, const Identity& node,
            Matrix& visualPose) const noexcept;

        // Call at global simulation-pass entry, before accepted shots in that
        // pass. A repeated serial cannot recover a shared node twice. Rendering
        // never supplies dt. Zero dt freezes; invalid dt/serial is rejected.
        bool BeginSimulationStep(uint64_t stepSerial, float dt) noexcept;
        // PosesOnly skips every flash create and cancel/detach (scene object
        // creation and destruction) and leaves them due for the next Full
        // call; animation, recoil and flash pose updates still run. The world
        // render-queue hook uses it (include/scene_mutation_drain_policy.h).
        enum class SceneAccess : uint8_t { Full, PosesOnly };
        void SynchronizeVisuals(Backend& backend, SceneAccess access = SceneAccess::Full) noexcept;

        // Paired around native scene destruction. Nested clearScene ->
        // destroyAllMovableObjects retains stable slots through the outer return.
        // Completion removes only cleared slots: Ogre destruction alone does
        // not establish that native ParticleRender back-references are gone.
        void BeginSceneTeardown() noexcept;
        void EndSceneTeardown() noexcept;
        // Use only AFTER native objects/back-references have ceased to exist.
        void InvalidateResources() noexcept;
        Snapshot Inspect() const noexcept;
        float RecoilDisplacement(const Identity& owner, const Identity& node) const noexcept;

    private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };
}
