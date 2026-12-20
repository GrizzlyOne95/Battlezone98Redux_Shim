// craft_material_owner.cpp
// BZR Open Shim - craft material owner (issue #1592,
// Docs/CRAFT_MATERIAL_OWNER.md).
//
// Holds, per craft, the state features set on it (the paint layer and the
// lights layer) and makes each part show the one material that state gives:
//   no state  -> the part's own material (the root)
//   a paint   -> <root>@ospaint_<paint>: a copy of a material with the part's
//                vertex stage, with the paint written on its en-high passes
//   lights    -> <root>@ospaint_li.empty: a copy whose emissive map is black
//                on the en-* and glow passes (a craft with nobody in it)
//   both      -> <root>@ospaint_<paint>~li.empty
// The decision per part is CraftMaterials::Reconcile
// (include/craft_material_owner_policy.h): it looks at what the part shows
// now and at the state, never at a material remembered from earlier.
//
// Paint layer. OpenShim's own en-high programs (TEAM_PAINT_ENABLED +
// OSE_TEAM_MASK_R) read the BC4 openshim_paint_*.dds weight from .r. A pass
// that also binds actMap runs a Campaign Reimagined program that reads the
// weight from alpha, so it gets CR's own crteam mask, taken from CR's
// <material>_tm twin.
//
// GPU skinning owns the vertex stage of skeletal craft. A copy made from a
// material GPU skinning has on a part keeps its vertex programs and is handed
// over through OpenShimAdoptSurfaceVariant.
//
// Lights layer ([Graphics] CraftLights, craft_lights.cpp). The running lights
// of a craft are its emissive map; "empty" binds black.png, the texture the
// base material itself uses for no emission.
//
// Render thread only. Player paint (sp_player_paint.cpp) drives every call
// from its frame listener, inside its SEH and C++ guards.
#include "craft_material_owner.h"
#include "craft_lights_policy.h"
#include "craft_material_owner_policy.h"
#include "sp_player_paint_policy.h"

#include "bzr_hooks_internal.h"
#include "gpu_skinning.h"
#include "hook_engine.h"
#include "ogre_entity_liveness.h"
#include "shim_log.h"

#include <Windows.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

extern "C" int __cdecl OpenShimAdoptSurfaceVariant(
    void* entity, unsigned int index, const char* before, const char* after);

namespace BZROpenShim::CraftMaterials
{
    namespace
    {
        using Hooks::ResolveOgreProc;
        namespace Paint = SpPlayerPaint;

        // The paint layer's log lines keep player paint's component and
        // [PAINT] prefix: test missions and the live checklist read them.
        constexpr const char* kComponent = "sp-paint";
        constexpr uint32_t kProveIntervalFrames = 15;
        constexpr uint32_t kPruneIntervalFrames = 300;
        constexpr unsigned kMaxSubEntities = 64;
        constexpr unsigned kMaxRepaints = 3;  // reverts tolerated per part before giving up
        constexpr unsigned kGiveBackTries = 30;  // frames to wait for a liveness proof
        constexpr uint16_t kMaxTechniques = 128;
        constexpr uint16_t kMaxPasses = 32;
        constexpr uint16_t kMaxUnits = 32;
        constexpr int kTexType2D = 2;  // Ogre::TEX_TYPE_2D
        constexpr size_t kSharedPtrUseCountOffset = 0x14;

        // Ogre::SharedPtr<T> as laid out by the shipping OgreMain.dll.
        struct SharedPtr
        {
            void* rep = nullptr;
            void* info = nullptr;
        };

        using FnSingleton = void* (__cdecl*)();
        using FnGetByName = SharedPtr* (__thiscall*)(void*, SharedPtr*, const std::string&, const std::string&);
        using FnRemove = void(__thiscall*)(void*, const std::string&);
        using FnClone = SharedPtr* (__thiscall*)(void*, SharedPtr*, const std::string&, bool, const std::string&);
        using FnStringRef = const std::string* (__thiscall*)(void*);
        using FnU16 = uint16_t(__thiscall*)(void*);
        using FnPtrAt16 = void* (__thiscall*)(void*, uint16_t);
        using FnU32 = uint32_t(__thiscall*)(void*);
        using FnPtrAt32 = void* (__thiscall*)(void*, uint32_t);
        using FnSharedRef = const SharedPtr* (__thiscall*)(void*);
        using FnSetMaterial = void(__thiscall*)(void*, const SharedPtr&);
        using FnSetTexture = void(__thiscall*)(void*, const std::string&, int);
        using FnBool = bool(__thiscall*)(void*);
        using FnSharedByValue = SharedPtr* (__thiscall*)(void*, SharedPtr*);
        using FnFindConstant = const void* (__thiscall*)(void*, const std::string&, bool);
        using FnSetVector4 = void(__thiscall*)(void*, const std::string&, const float*);

        struct OgreApi
        {
            FnSingleton materialManager = nullptr;
            FnGetByName getByName = nullptr;
            FnRemove removeResource = nullptr;
            FnClone cloneMaterial = nullptr;
            FnStringRef resourceName = nullptr;
            FnStringRef activeScheme = nullptr;  // optional, diagnostics only
            FnU16 techniqueCount = nullptr;
            FnPtrAt16 techniqueAt = nullptr;
            FnStringRef schemeName = nullptr;
            FnU16 passCount = nullptr;
            FnPtrAt16 passAt = nullptr;
            FnU16 unitCount = nullptr;
            FnPtrAt16 unitAt = nullptr;
            FnStringRef unitName = nullptr;
            FnStringRef unitTextureName = nullptr;
            FnSetTexture setUnitTexture = nullptr;
            FnBool hasFragmentProgram = nullptr;
            FnSharedByValue fragmentParameters = nullptr;
            FnFindConstant findConstant = nullptr;
            FnSetVector4 setVector4 = nullptr;
            FnU32 subEntityCount = nullptr;
            FnPtrAt32 subEntityAt = nullptr;
            FnSharedRef subEntityMaterial = nullptr;
            FnSetMaterial setSubEntityMaterial = nullptr;
        };
        OgreApi g_ogre;
        bool g_apiResolved = false;
        bool g_apiAvailable = false;

        // ---- State -----------------------------------------------------------
        uint32_t g_frame = 0;
        const char* g_stage = "idle";
        OgreEntityLiveness::RootEntityCache g_rootProbes;

        // The materials the owner made for crafts, by name (our SharedPtr
        // reference), and those made for the preview model, kept apart so
        // closing a shell screen releases them without touching a mission.
        std::unordered_map<std::string, SharedPtr> g_built;
        std::unordered_map<std::string, SharedPtr> g_previewBuilt;
        // CR team mask per stock material (from <material>_tm), "" = none.
        std::unordered_map<std::string, std::string> g_crMasks;
        // Owner names that cannot be made this mission (logged once).
        std::unordered_set<std::string> g_refused;
        // The scheme last logged, so the line is written only when it changes.
        std::string g_loggedScheme;
        bool g_schemeLogged = false;

        struct PartRecord
        {
            Part part;
            // The look this record's counters belong to.
            const Paint::Variant* paintedFor = nullptr;
            bool lightsFor = false;
            // The part showed the look of `settledFor` and `settledLights`
            // when last looked at: nothing to do while it still shows
            // Part::applied.
            const Paint::Variant* settledFor = nullptr;
            bool settledLights = false;
            bool settled = false;
            bool shown = false;    // the look went on this part at least once
            bool gaveUp = false;   // reverted too often: left as is
            unsigned reverts = 0;  // put on again after something replaced it
        };
        struct Craft
        {
            const Paint::Variant* paint = nullptr;
            // Nobody is in the craft: its running lights are off.
            bool lightsOff = false;
            // The state changed since the craft was last settled.
            bool dirty = true;
            void* entity = nullptr;
            // Frames its materials could not be given back yet (see Settle).
            unsigned giveBackTries = 0;
            std::vector<PartRecord> parts;
        };
        std::unordered_map<uint32_t, Craft> g_crafts;
        uint32_t g_nextPartId = 0;

        // CraftEntity() answers of this frame (a few crafts at most).
        std::vector<std::pair<uint32_t, void*>> g_seenThisFrame;

        // ---- Ogre ------------------------------------------------------------
#define OS_STR "?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@"
        bool ResolveApi()
        {
            if (g_apiResolved)
                return g_apiAvailable;
            g_apiResolved = true;
            OgreApi& o = g_ogre;
            o.materialManager = ResolveOgreProc<FnSingleton>("?getSingletonPtr@MaterialManager@Ogre@@SAPAV12@XZ");
            o.getByName = ResolveOgreProc<FnGetByName>(
                "?getByName@MaterialManager@Ogre@@QAE?AV?$SharedPtr@VMaterial@Ogre@@@2@ABV" OS_STR "0@Z");
            o.removeResource = ResolveOgreProc<FnRemove>("?remove@ResourceManager@Ogre@@UAEXABV" OS_STR "@Z");
            o.cloneMaterial = ResolveOgreProc<FnClone>(
                "?clone@Material@Ogre@@QBE?AV?$SharedPtr@VMaterial@Ogre@@@2@ABV" OS_STR "_N0@Z");
            o.resourceName = ResolveOgreProc<FnStringRef>("?getName@Resource@Ogre@@UBEABV" OS_STR "XZ");
            o.activeScheme = ResolveOgreProc<FnStringRef>("?getActiveScheme@MaterialManager@Ogre@@UBEABV" OS_STR "XZ");
            o.techniqueCount = ResolveOgreProc<FnU16>("?getNumTechniques@Material@Ogre@@QBEGXZ");
            o.techniqueAt = ResolveOgreProc<FnPtrAt16>("?getTechnique@Material@Ogre@@QAEPAVTechnique@2@G@Z");
            o.schemeName = ResolveOgreProc<FnStringRef>("?getSchemeName@Technique@Ogre@@QBEABV" OS_STR "XZ");
            o.passCount = ResolveOgreProc<FnU16>("?getNumPasses@Technique@Ogre@@QBEGXZ");
            o.passAt = ResolveOgreProc<FnPtrAt16>("?getPass@Technique@Ogre@@QAEPAVPass@2@G@Z");
            o.unitCount = ResolveOgreProc<FnU16>("?getNumTextureUnitStates@Pass@Ogre@@QBEGXZ");
            o.unitAt = ResolveOgreProc<FnPtrAt16>("?getTextureUnitState@Pass@Ogre@@QAEPAVTextureUnitState@2@G@Z");
            o.unitName = ResolveOgreProc<FnStringRef>("?getName@TextureUnitState@Ogre@@QBEABV" OS_STR "XZ");
            o.unitTextureName = ResolveOgreProc<FnStringRef>("?getTextureName@TextureUnitState@Ogre@@QBEABV" OS_STR "XZ");
            o.setUnitTexture = ResolveOgreProc<FnSetTexture>(
                "?setTextureName@TextureUnitState@Ogre@@QAEXABV" OS_STR "W4TextureType@2@@Z");
            o.hasFragmentProgram = ResolveOgreProc<FnBool>("?hasFragmentProgram@Pass@Ogre@@QBE_NXZ");
            o.fragmentParameters = ResolveOgreProc<FnSharedByValue>(
                "?getFragmentProgramParameters@Pass@Ogre@@QBE?AV?$SharedPtr@VGpuProgramParameters@Ogre@@@2@XZ");
            o.findConstant = ResolveOgreProc<FnFindConstant>(
                "?_findNamedConstantDefinition@GpuProgramParameters@Ogre@@QBEPBUGpuConstantDefinition@2@ABV" OS_STR "_N@Z");
            o.setVector4 = ResolveOgreProc<FnSetVector4>(
                "?setNamedConstant@GpuProgramParameters@Ogre@@QAEXABV" OS_STR "ABVVector4@2@@Z");
            o.subEntityCount = ResolveOgreProc<FnU32>("?getNumSubEntities@Entity@Ogre@@QBEIXZ");
            o.subEntityAt = ResolveOgreProc<FnPtrAt32>("?getSubEntity@Entity@Ogre@@QBEPAVSubEntity@2@I@Z");
            o.subEntityMaterial = ResolveOgreProc<FnSharedRef>(
                "?getMaterial@SubEntity@Ogre@@UBEABV?$SharedPtr@VMaterial@Ogre@@@2@XZ");
            o.setSubEntityMaterial = ResolveOgreProc<FnSetMaterial>(
                "?setMaterial@SubEntity@Ogre@@QAEXABV?$SharedPtr@VMaterial@Ogre@@@2@@Z");
            g_apiAvailable = o.materialManager && o.getByName && o.removeResource && o.cloneMaterial &&
                             o.resourceName && o.techniqueCount && o.techniqueAt && o.schemeName &&
                             o.passCount && o.passAt && o.unitCount && o.unitAt && o.unitName &&
                             o.unitTextureName && o.setUnitTexture && o.hasFragmentProgram &&
                             o.fragmentParameters && o.findConstant && o.setVector4 && o.subEntityCount &&
                             o.subEntityAt && o.subEntityMaterial && o.setSubEntityMaterial &&
                             OgreEntityLiveness::Available();
            return g_apiAvailable;
        }
#undef OS_STR

        // Drops our reference without ever freeing: the use count is only
        // decremented while another owner holds one (as gpu_skinning.cpp).
        void Release(SharedPtr& pointer)
        {
            if (pointer.rep && pointer.info)
            {
                auto* count = reinterpret_cast<volatile LONG*>(
                    static_cast<uint8_t*>(pointer.info) + kSharedPtrUseCountOffset);
                if (InterlockedCompareExchange(count, 0, 0) > 1)
                    InterlockedDecrement(count);
            }
            pointer = {};
        }

        // A by-value SharedPtr from an Ogre call, released on scope exit.
        struct Held
        {
            SharedPtr ptr;
            Held() = default;
            Held(const Held&) = delete;
            Held& operator=(const Held&) = delete;
            ~Held() { Release(ptr); }
        };

        const std::string kAutodetect = "Autodetect";
        const std::string kTeamPaint = "teamPaint";
        const std::string kTeamPal[4] = { "teamPal0", "teamPal1", "teamPal2", "teamPal3" };
        const std::string kEmissiveUnit = "emissiveMap";
        const std::string kNoEmission = "black.png";
        const std::string kPatternOff = "openshim_team_off.dds";
        constexpr const char* kPatternPrefix = "openshim_pattern_";

        void LookupMaterial(const std::string& name, Held& out)
        {
            void* const manager = g_ogre.materialManager();
            if (manager)
                g_ogre.getByName(manager, &out.ptr, name, kAutodetect);
        }

        bool MaterialExists(const std::string& name)
        {
            Held found;
            LookupMaterial(name, found);
            return found.ptr.rep != nullptr;
        }

        const std::string& NameOf(void* resource)
        {
            return *g_ogre.resourceName(resource);
        }

        // Once per owner name per mission.
        void Refuse(const std::string& name, const char* why)
        {
            if (g_refused.insert(name).second)
                LogShimA(LogLevel::Info, kComponent, "[PAINT] %s: %s; stock paint", name.c_str(), why);
        }

        // ---- Paint layer -----------------------------------------------------
        // CR's mask for a stock material: the texture its <material>_tm twin
        // binds on an en-high teamMap unit. "" when CR is not loaded.
        const std::string& CrMask(const std::string& key)
        {
            auto found = g_crMasks.find(key);
            if (found != g_crMasks.end())
                return found->second;
            std::string mask;
            Held twin;
            LookupMaterial(key + "_tm", twin);
            if (twin.ptr.rep)
            {
                const uint16_t techniques = g_ogre.techniqueCount(twin.ptr.rep);
                for (uint16_t t = 0; t < techniques && t < kMaxTechniques && mask.empty(); ++t)
                {
                    void* const technique = g_ogre.techniqueAt(twin.ptr.rep, t);
                    if (!technique || !Paint::IsPaintScheme(*g_ogre.schemeName(technique)))
                        continue;
                    const uint16_t passes = g_ogre.passCount(technique);
                    for (uint16_t p = 0; p < passes && p < kMaxPasses && mask.empty(); ++p)
                    {
                        void* const pass = g_ogre.passAt(technique, p);
                        const uint16_t units = pass ? g_ogre.unitCount(pass) : 0;
                        for (uint16_t u = 0; u < units && u < kMaxUnits; ++u)
                        {
                            void* const unit = g_ogre.unitAt(pass, u);
                            if (unit && *g_ogre.unitName(unit) == "teamMap")
                            {
                                mask = *g_ogre.unitTextureName(unit);
                                break;
                            }
                        }
                    }
                }
            }
            return g_crMasks.emplace(key, mask).first->second;
        }

        // The mask for a stock material: our table, else Campaign Reimagined's
        // own (materials only CR has, e.g. its Black Dogs MRU). "" = none.
        std::string MaskFor(const std::string& key)
        {
            const char* const mask = Paint::FindMask(key);
            return mask ? std::string(mask) : CrMask(key);
        }

        // The stock material a root stands for, for the mask lookup. Until
        // Campaign Reimagined sets state through the owner, a root can be one
        // of its own copies; Paint::SourceKey knows those names. That lookup
        // is the one place left that reads them (issue #1592, left work).
        std::string StockKey(const std::string& root)
        {
            return std::string(Paint::SourceKey(root));
        }

        // Writes the paint on every en-high pass of `material` that has a
        // teamMap unit and declares teamPaint: binds the mask and sets
        // teamPaint (and the pattern). Paint::kPaintOff writes it off. Returns
        // the number of passes written; `why` names the reason when none was.
        int PaintMaterial(void* material, const std::string& key, const std::string& mask,
                          const Paint::Variant& variant, const char*& why)
        {
            int painted = 0;
            bool sawScheme = false;
            bool sawTeamUnit = false;
            bool crPassWithoutMask = false;
            const uint16_t techniques = g_ogre.techniqueCount(material);
            for (uint16_t t = 0; t < techniques && t < kMaxTechniques; ++t)
            {
                void* const technique = g_ogre.techniqueAt(material, t);
                if (!technique || !Paint::IsPaintScheme(*g_ogre.schemeName(technique)))
                    continue;
                sawScheme = true;
                const uint16_t passes = g_ogre.passCount(technique);
                for (uint16_t p = 0; p < passes && p < kMaxPasses; ++p)
                {
                    void* const pass = g_ogre.passAt(technique, p);
                    if (!pass)
                        continue;
                    void* teamUnit = nullptr;
                    void* patternUnit = nullptr;
                    bool actMap = false;
                    const uint16_t units = g_ogre.unitCount(pass);
                    for (uint16_t u = 0; u < units && u < kMaxUnits; ++u)
                    {
                        void* const unit = g_ogre.unitAt(pass, u);
                        if (!unit)
                            continue;
                        const std::string& name = *g_ogre.unitName(unit);
                        if (name == "teamMap")
                            teamUnit = unit;
                        else if (name == "teamPatternMap")
                            patternUnit = unit;
                        else if (name == "actMap")
                            actMap = true;
                    }
                    if (!teamUnit || !g_ogre.hasFragmentProgram(pass))
                        continue;
                    sawTeamUnit = true;
                    Held parameters;
                    g_ogre.fragmentParameters(pass, &parameters.ptr);
                    if (!parameters.ptr.rep || !g_ogre.findConstant(parameters.ptr.rep, kTeamPaint, false))
                        continue;
                    // A CR program (it binds actMap) reads the weight from
                    // alpha: only CR's own mask fits it.
                    const std::string& texture = actMap ? CrMask(key) : mask;
                    if (texture.empty())
                    {
                        crPassWithoutMask = true;
                        continue;
                    }
                    if (variant.pattern)
                    {
                        if (!patternUnit ||
                            !g_ogre.findConstant(parameters.ptr.rep, kTeamPal[0], false) ||
                            !g_ogre.findConstant(parameters.ptr.rep, kTeamPal[1], false) ||
                            !g_ogre.findConstant(parameters.ptr.rep, kTeamPal[2], false) ||
                            !g_ogre.findConstant(parameters.ptr.rep, kTeamPal[3], false))
                        {
                            continue;
                        }
                        g_ogre.setUnitTexture(patternUnit, std::string(variant.pattern), kTexType2D);
                        for (int k = 0; k < 4; ++k)
                            g_ogre.setVector4(parameters.ptr.rep, kTeamPal[k], variant.pal[k]);
                    }
                    else if (patternUnit && g_ogre.unitTextureName(patternUnit)->compare(
                                 0, std::strlen(kPatternPrefix), kPatternPrefix) == 0)
                    {
                        // A copy of a pattern paint: the unit goes back to
                        // the texture the import gives it.
                        g_ogre.setUnitTexture(patternUnit, kPatternOff, kTexType2D);
                    }
                    g_ogre.setUnitTexture(teamUnit, texture, kTexType2D);
                    g_ogre.setVector4(parameters.ptr.rep, kTeamPaint, variant.rgba);
                    ++painted;
                }
            }
            if (!painted)
            {
                why = !sawScheme ? "no en-high technique"
                    : crPassWithoutMask ? "Campaign Reimagined program but no CR team mask (<material>_tm)"
                    : sawTeamUnit ? "en-high pass does not declare teamPaint"
                    : "no en-high pass with a teamMap unit";
            }
            return painted;
        }

        // ---- Lights layer ----------------------------------------------------
        // The emissive map unit of an en-* or glow pass, or null.
        void* EmissiveUnitOf(void* pass)
        {
            const uint16_t units = g_ogre.unitCount(pass);
            for (uint16_t u = 0; u < units && u < kMaxUnits; ++u)
            {
                void* const unit = g_ogre.unitAt(pass, u);
                if (unit && *g_ogre.unitName(unit) == kEmissiveUnit)
                    return unit;
            }
            return nullptr;
        }

        // Lights off: black on the emissive map of every en-* and glow pass
        // of `material`. With `reference`, lights back on instead: each unit
        // takes the texture the same pass of `reference` has. Returns the
        // number of units written.
        int WriteLights(void* material, void* reference)
        {
            int written = 0;
            const uint16_t techniques = g_ogre.techniqueCount(material);
            const uint16_t referenceTechniques = reference ? g_ogre.techniqueCount(reference) : 0;
            for (uint16_t t = 0; t < techniques && t < kMaxTechniques; ++t)
            {
                void* const technique = g_ogre.techniqueAt(material, t);
                if (!technique || !CraftLightsPolicy::IsLightsScheme(*g_ogre.schemeName(technique)))
                    continue;
                void* const referenceTechnique =
                    reference && t < referenceTechniques ? g_ogre.techniqueAt(reference, t) : nullptr;
                const uint16_t referencePasses = referenceTechnique ? g_ogre.passCount(referenceTechnique) : 0;
                const uint16_t passes = g_ogre.passCount(technique);
                for (uint16_t p = 0; p < passes && p < kMaxPasses; ++p)
                {
                    void* const pass = g_ogre.passAt(technique, p);
                    void* const unit = pass ? EmissiveUnitOf(pass) : nullptr;
                    if (!unit)
                        continue;
                    if (!reference)
                    {
                        g_ogre.setUnitTexture(unit, kNoEmission, kTexType2D);
                        ++written;
                        continue;
                    }
                    void* const referencePass = p < referencePasses ? g_ogre.passAt(referenceTechnique, p) : nullptr;
                    void* const referenceUnit = referencePass ? EmissiveUnitOf(referencePass) : nullptr;
                    if (!referenceUnit)
                        continue;
                    const std::string texture = *g_ogre.unitTextureName(referenceUnit);
                    if (texture.empty())
                        continue;
                    g_ogre.setUnitTexture(unit, texture, kTexType2D);
                    ++written;
                }
            }
            return written;
        }

        // True when an en-* or glow pass of `material` binds an emissive map
        // other than black: the material has lights to turn off.
        bool HasLights(void* material)
        {
            const uint16_t techniques = g_ogre.techniqueCount(material);
            for (uint16_t t = 0; t < techniques && t < kMaxTechniques; ++t)
            {
                void* const technique = g_ogre.techniqueAt(material, t);
                if (!technique || !CraftLightsPolicy::IsLightsScheme(*g_ogre.schemeName(technique)))
                    continue;
                const uint16_t passes = g_ogre.passCount(technique);
                for (uint16_t p = 0; p < passes && p < kMaxPasses; ++p)
                {
                    void* const pass = g_ogre.passAt(technique, p);
                    void* const unit = pass ? EmissiveUnitOf(pass) : nullptr;
                    if (unit && *g_ogre.unitTextureName(unit) != kNoEmission)
                        return true;
                }
            }
            return false;
        }

        // What an owner-made material has to show, and what it stands on.
        struct Build
        {
            std::string name;
            // To copy from; when it is gone, the material on the part.
            std::string source;
            void* fallbackSource = nullptr;
            // The material under the look, and the stock material's key and
            // paint mask ("" = the part takes no paint).
            std::string root;
            std::string key;
            std::string mask;
            const Paint::Variant* paint = nullptr;
            bool lightsOff = false;
        };
        enum class Layer
        {
            None,
            Copy,
            Paint,
            Lights,
        };

        // Writes every layer of the look on a fresh copy of `from`: the ones
        // set, and off for the ones a copy of an owner material may carry.
        // Returns the layer that could not be written; `why` says why.
        Layer WriteLook(void* material, const std::string& from, const Build& build, const char*& why)
        {
            const bool carries = Made(from);
            g_stage = "paint-material";
            if (build.paint)
            {
                if (!PaintMaterial(material, build.key, build.mask, *build.paint, why))
                    return Layer::Paint;
            }
            else if (carries && !build.mask.empty())
            {
                const char* ignored = "";
                PaintMaterial(material, build.key, build.mask, Paint::kPaintOff, ignored);
            }
            g_stage = "lights-material";
            if (build.lightsOff)
            {
                if (!WriteLights(material, nullptr))
                {
                    why = "no emissive map on an en-* or glow pass";
                    return Layer::Lights;
                }
            }
            else if (carries && KeyHasLights(KeyOf(from)))
            {
                // Lights back on: the textures of the root, or of the stock
                // material when the root is gone too.
                Held reference;
                LookupMaterial(build.root, reference);
                if (!reference.ptr.rep)
                    LookupMaterial(build.key, reference);
                if (reference.ptr.rep)
                    WriteLights(material, reference.ptr.rep);
            }
            return Layer::None;
        }

        // The owner's material `build.name`: reused, taken over from a
        // leftover of the same name, or made now as a copy with the look
        // written on it. Null when it cannot be made; `failed` then names the
        // layer and `why` the reason.
        const SharedPtr* EnsureBuilt(std::unordered_map<std::string, SharedPtr>& pool, const Build& build,
                                     Layer& failed, const char*& why)
        {
            failed = Layer::None;
            auto found = pool.find(build.name);
            if (found != pool.end())
                return &found->second;
            SharedPtr made;
            {
                Held leftover;
                LookupMaterial(build.name, leftover);
                if (leftover.ptr.rep)
                    std::swap(made, leftover.ptr);
            }
            if (!made.rep)
            {
                g_stage = "clone";
                Held source;
                if (!build.source.empty())
                    LookupMaterial(build.source, source);
                void* const from = source.ptr.rep ? source.ptr.rep : build.fallbackSource;
                // Copied before the clone: cloning may move the manager's names.
                const std::string fromName = from ? NameOf(from) : std::string();
                if (from)
                    g_ogre.cloneMaterial(from, &made, build.name, false, std::string());
                if (!made.rep)
                {
                    failed = Layer::Copy;
                    why = "material clone failed";
                    return nullptr;
                }
                failed = WriteLook(made.rep, fromName, build, why);
                if (failed != Layer::None)
                {
                    Release(made);
                    g_ogre.removeResource(g_ogre.materialManager(), build.name);
                    return nullptr;
                }
                if (build.lightsOff)
                    LogShimA(LogLevel::Info, kComponent, "[LIGHTS] %s -> %s", build.root.c_str(), build.name.c_str());
            }
            return &pool.emplace(build.name, made).first->second;
        }

        void ReleasePool(std::unordered_map<std::string, SharedPtr>& pool)
        {
            void* const manager = g_ogre.materialManager ? g_ogre.materialManager() : nullptr;
            for (auto& entry : pool)
            {
                Release(entry.second);
                if (manager)
                    g_ogre.removeResource(manager, entry.first);
            }
            pool.clear();
        }

        // ---- Crafts ----------------------------------------------------------
        bool EntityLive(void* entity)
        {
            void* const sceneManager = Hooks::GetOgreSceneManagerRuntime();
            return entity && sceneManager && OgreEntityLiveness::IsOgreEntityObject(entity) &&
                   OgreEntityLiveness::EntityProvenLive(sceneManager, entity);
        }

        // `known` is the entity the owner already has for this craft, if any.
        void* ResolveCraftEntity(uint32_t handle, const void* known)
        {
            void* const object = handle ? GameObjectFromHandleGog(static_cast<int>(handle)) : nullptr;
            void* obj76 = nullptr;
            if (!object || !Hooks::TryGetGameObjectObj76(object, obj76) || !obj76)
                return nullptr;
            void* const sceneManager = Hooks::GetOgreSceneManagerRuntime();
            if (!sceneManager)
                return nullptr;
            const bool provePass = (g_frame % kProveIntervalFrames) == 0;
            void* directRoot = nullptr;
            void* ownerRoot = nullptr;
            OgreEntityLiveness::ReadBridgeRoots(static_cast<const uint8_t*>(obj76), directRoot, ownerRoot);
            void* const candidates[] = {
                g_rootProbes.Resolve(directRoot, g_frame, provePass),
                g_rootProbes.Resolve(ownerRoot, g_frame, provePass),
            };
            for (void* entity : candidates)
            {
                if (!entity || !OgreEntityLiveness::IsOgreEntityObject(entity))
                    continue;
                if ((entity == known && !provePass) ||
                    OgreEntityLiveness::EntityProvenLive(sceneManager, entity))
                    return entity;
            }
            return nullptr;
        }

        void LogScheme()
        {
            if (!g_ogre.activeScheme)
                return;
            const std::string& scheme = *g_ogre.activeScheme(g_ogre.materialManager());
            if (g_schemeLogged && scheme == g_loggedScheme)
                return;
            g_loggedScheme = scheme;
            g_schemeLogged = true;
            if (Paint::IsPaintScheme(scheme))
                LogShimA(LogLevel::Info, kComponent, "[PAINT] active scheme %s: paint visible", scheme.c_str());
            else
                LogShimA(LogLevel::Info, kComponent, "[PAINT] active scheme %s is not en-high: ship keeps stock look",
                    scheme.empty() ? "(none)" : scheme.c_str());
        }

        // Makes every part of `entity` show `paint` (null: none) and, with
        // `lightsOff`, its lights off. Returns the number of parts given
        // their own material back.
        unsigned SettleEntity(Craft& craft, void* entity, const Paint::Variant* paint, bool lightsOff)
        {
            unsigned restored = 0;
            const uint32_t count = g_ogre.subEntityCount(entity);
            const uint32_t parts = count < kMaxSubEntities ? count : kMaxSubEntities;
            if (craft.parts.size() != parts)
            {
                craft.parts.assign(parts, PartRecord{});
                for (PartRecord& record : craft.parts)
                    record.part.id = ++g_nextPartId;
            }
            for (uint32_t i = 0; i < parts; ++i)
            {
                g_stage = "sub-entity";
                void* const sub = g_ogre.subEntityAt(entity, i);
                const SharedPtr* const material = sub ? g_ogre.subEntityMaterial(sub) : nullptr;
                if (!material || !material->rep)
                    continue;
                const std::string current = NameOf(material->rep);
                PartRecord& record = craft.parts[i];
                // Nothing moved since the part was last settled for this look.
                if (record.settled && record.settledFor == paint && record.settledLights == lightsOff &&
                    current == record.part.applied)
                    continue;
                if (record.paintedFor != paint || record.lightsFor != lightsOff)
                {
                    record.paintedFor = paint;
                    record.lightsFor = lightsOff;
                    record.shown = false;
                    record.gaveUp = false;
                    record.reverts = 0;
                }
                // Reverted too often under this look: the part is left as it
                // is until the look changes or is taken off.
                if (record.gaveUp)
                    continue;

                // What is under the look decides which layers apply.
                Observe(record.part, current);
                Build build;
                build.root = record.part.root;
                build.fallbackSource = material->rep;
                build.key = StockKey(build.root);
                const Paint::Variant* variant = paint;
                const std::string wanted = variant ? build.root + std::string(kTag) + variant->key : std::string();
                if (variant)
                {
                    if (g_refused.count(wanted))
                    {
                        variant = nullptr;
                    }
                    else
                    {
                        build.mask = MaskFor(build.key);
                        if (build.mask.empty())
                        {
                            Refuse(wanted, "no paint mask for this material");
                            variant = nullptr;
                        }
                    }
                }
                const std::string lightsName =
                    build.root + std::string(kTag) + "li." + CraftLightsPolicy::kLightsEmpty;
                bool lights = lightsOff && !g_refused.count(lightsName);
                // A material with no lights of its own (most hull parts bind
                // black already) gets no copy. Not asked of a lights copy,
                // which binds black because the owner wrote it.
                if (lights && !KeyHasLights(KeyOf(current)) && !HasLights(material->rep))
                {
                    g_refused.insert(lightsName);
                    lights = false;
                }
                Look look;
                if (variant)
                    look.paint = variant->key;
                if (lights)
                    look.lights = CraftLightsPolicy::kLightsEmpty;

                const std::string before = record.part.applied;
                const Step step = Reconcile(record.part, current, look, MaterialExists);
                // Settled only once the part shows what it should. A copy
                // that cannot be made leaves the part open: the next frame
                // finds the layer refused and settles without it.
                record.settled = false;
                record.settledFor = paint;
                record.settledLights = lightsOff;
                if (!step.assign)
                {
                    record.settled = true;
                    continue;
                }

                // Something (GPU skinning refusing a queued copy) keeps
                // replacing the same look on this part: stop instead of
                // flickering every frame. For this craft only.
                const bool again =
                    step.build && (variant || lights) && record.shown && KeyOf(before) == KeyOf(step.material);
                if (again && record.reverts >= kMaxRepaints)
                {
                    record.gaveUp = true;
                    LogShimA(LogLevel::Info, kComponent, variant
                            ? "[PAINT] %s: paint kept being reverted; left as is on this craft"
                            : "[LIGHTS] %s: lights-off copy kept being replaced; left as is on this craft",
                        current.c_str());
                    continue;
                }

                Held lookedUp;
                const SharedPtr* target = nullptr;
                if (step.build)
                {
                    // The neutral copy (no layer set) writes the paint off
                    // where the part can take paint at all.
                    if (!variant && build.mask.empty())
                        build.mask = MaskFor(build.key);
                    build.name = step.material;
                    build.source = step.source;
                    build.paint = variant;
                    build.lightsOff = lights;
                    Layer failed = Layer::None;
                    const char* why = "";
                    target = EnsureBuilt(g_built, build, failed, why);
                    if (!target)
                    {
                        // The layer that failed is left out from the next
                        // frame on; a failed copy refuses the whole name.
                        if (failed == Layer::Lights)
                        {
                            g_refused.insert(lightsName);
                        }
                        else if (failed == Layer::Paint && variant)
                        {
                            Refuse(wanted, why);
                        }
                        else
                        {
                            if (variant)
                                Refuse(step.material, why);
                            g_refused.insert(step.material);
                            if (variant)
                                g_refused.insert(wanted);
                            if (lights)
                                g_refused.insert(lightsName);
                        }
                    }
                }
                else
                {
                    LookupMaterial(step.material, lookedUp);
                    if (lookedUp.ptr.rep)
                        target = &lookedUp.ptr;
                }
                if (!target)
                    continue;

                g_stage = "assign";
                if (GpuSkinningHoldsPart(entity, i, current.c_str()))
                {
                    // GPU skinning rejects a part on a material it did not
                    // make unless the change is queued for adoption.
                    Held keep;
                    LookupMaterial(current, keep);
                    g_ogre.setSubEntityMaterial(sub, *target);
                    if (!OpenShimAdoptSurfaceVariant(entity, i, current.c_str(), step.material.c_str()) &&
                        step.build && (variant || lights))
                    {
                        // A look GPU skinning will not take: the part keeps
                        // what it had. Taking a look off is never undone.
                        if (keep.ptr.rep)
                            g_ogre.setSubEntityMaterial(sub, keep.ptr);
                        if (variant)
                            Refuse(step.material, "GPU skinning did not accept the painted clone");
                        else
                            g_refused.insert(step.material);
                        if (lights)
                            g_refused.insert(lightsName);
                        continue;
                    }
                }
                else
                {
                    g_ogre.setSubEntityMaterial(sub, *target);
                }
                Applied(record.part, step.material);
                record.settled = true;

                if (!step.build || (!variant && !lights))
                {
                    // Counted for the "[PAINT] restored" line: paint taken off.
                    if (!step.build && KeyHasPaint(KeyOf(before)))
                        ++restored;
                    continue;
                }
                // Log the first paint and the first repaint per part only, so
                // a repeated revert cannot spam the log every frame.
                if (!record.shown)
                {
                    record.shown = true;
                    if (variant)
                        LogShimA(LogLevel::Info, kComponent, "[PAINT] %s -> %s", record.part.root.c_str(),
                            step.material.c_str());
                }
                else if (again && record.reverts++ == 0 && variant)
                {
                    LogShimA(LogLevel::Info, kComponent,
                        "[PAINT] %s -> %s (repainted after a revert; further repaints not logged)",
                        record.part.root.c_str(), step.material.c_str());
                }
            }
            if (paint)
                LogScheme();
            return restored;
        }

        // The craft's parts get their own materials back. False when its
        // entity could not be proven live this frame: nothing was touched.
        bool TryGiveBack(Craft& craft)
        {
            if (craft.entity && !craft.parts.empty())
            {
                if (!EntityLive(craft.entity))
                    return false;
                g_stage = "restore";
                const unsigned restored = SettleEntity(craft, craft.entity, nullptr, false);
                if (restored)
                    LogShimA(LogLevel::Info, kComponent, "[PAINT] restored %u material(s) on the previous ship",
                        restored);
            }
            craft.entity = nullptr;
            craft.parts.clear();
            return true;
        }

        // As TryGiveBack; an entity that is not in the scene is forgotten.
        void GiveBack(Craft& craft)
        {
            if (!TryGiveBack(craft))
            {
                craft.entity = nullptr;
                craft.parts.clear();
            }
        }

        void ReleaseBuilt()
        {
            g_stage = "release";
            const size_t count = g_built.size();
            ReleasePool(g_built);
            g_crMasks.clear();
            g_refused.clear();
            g_rootProbes.Clear();
            g_seenThisFrame.clear();
            if (count)
                LogShimA(LogLevel::Info, kComponent, "[PAINT] removed %u clone material(s)", static_cast<unsigned>(count));
        }
    }

    bool Available()
    {
        return ResolveApi();
    }

    void BeginFrame()
    {
        ++g_frame;
        g_seenThisFrame.clear();
        if ((g_frame % kPruneIntervalFrames) == 0)
            g_rootProbes.PruneUnseen(g_frame - 1);
    }

    void* CraftEntity(uint32_t handle)
    {
        if (!handle || !ResolveApi())
            return nullptr;
        for (const auto& seen : g_seenThisFrame)
        {
            if (seen.first == handle)
                return seen.second;
        }
        g_stage = "resolve";
        const auto craft = g_crafts.find(handle);
        void* const entity = ResolveCraftEntity(handle, craft != g_crafts.end() ? craft->second.entity : nullptr);
        g_seenThisFrame.emplace_back(handle, entity);
        return entity;
    }

    std::string HullKey(void* entity)
    {
        if (!entity || !ResolveApi())
            return {};
        const uint32_t count = g_ogre.subEntityCount(entity);
        for (uint32_t i = 0; i < count && i < kMaxSubEntities; ++i)
        {
            void* const sub = g_ogre.subEntityAt(entity, i);
            const SharedPtr* const material = sub ? g_ogre.subEntityMaterial(sub) : nullptr;
            if (!material || !material->rep)
                continue;
            const std::string_view hull = Paint::HullKeyForMaterial(NameOf(material->rep));
            if (!hull.empty())
                return std::string(hull);
        }
        return {};
    }

    void SetPaint(uint32_t handle, const SpPlayerPaint::Variant* variant)
    {
        if (!handle)
            return;
        const auto found = g_crafts.find(handle);
        if (found != g_crafts.end())
        {
            found->second.dirty = found->second.dirty || found->second.paint != variant;
            found->second.paint = variant;
        }
        else if (variant)
        {
            g_crafts[handle].paint = variant;
        }
    }

    void SetLightsOff(uint32_t handle, bool off)
    {
        if (!handle)
            return;
        const auto found = g_crafts.find(handle);
        if (found != g_crafts.end())
        {
            found->second.dirty = found->second.dirty || found->second.lightsOff != off;
            found->second.lightsOff = off;
        }
        else if (off)
        {
            g_crafts[handle].lightsOff = true;
        }
    }

    void Settle()
    {
        if (!ResolveApi())
            return;
        for (auto it = g_crafts.begin(); it != g_crafts.end();)
        {
            Craft& craft = it->second;
            g_stage = "craft";
            if (!craft.paint && !craft.lightsOff)
            {
                // No state left: its own materials, and the craft is forgotten.
                // One failed liveness proof must not leave its parts on the
                // owner's copies: while the game object is still there, try
                // again for a few frames.
                if (!TryGiveBack(craft))
                {
                    if (craft.giveBackTries++ < kGiveBackTries &&
                        GameObjectFromHandleGog(static_cast<int>(it->first)))
                    {
                        ++it;
                        continue;
                    }
                    GiveBack(craft);
                }
                it = g_crafts.erase(it);
                continue;
            }
            craft.giveBackTries = 0;
            // A painted craft is looked at every frame, as before. One that
            // only has its lights off is looked at when its state changed and
            // every fourth frame, spread over the frames by handle.
            if (!craft.paint && !craft.dirty && ((g_frame + (it->first >> 20)) & 3u) != 0)
            {
                ++it;
                continue;
            }
            craft.dirty = false;
            void* const entity =
                craft.paint ? CraftEntity(it->first) : ResolveCraftEntity(it->first, craft.entity);
            // Another body for this handle, or the body left the scene.
            if (craft.entity && craft.entity != entity)
                GiveBack(craft);
            if (entity)
            {
                craft.entity = entity;
                SettleEntity(craft, entity, craft.paint, craft.lightsOff);
            }
            ++it;
        }
        g_stage = "idle";
    }

    void RestoreAll()
    {
        if (ResolveApi())
        {
            for (auto& entry : g_crafts)
                GiveBack(entry.second);
        }
        Forget();
    }

    void Forget()
    {
        g_crafts.clear();
        ReleaseBuilt();
        g_stage = "idle";
    }

    void RetryRefused()
    {
        g_refused.clear();
        for (auto& entry : g_crafts)
        {
            for (PartRecord& record : entry.second.parts)
                record.settled = false;
        }
    }

    const char* Stage()
    {
        return g_stage;
    }

    bool PaintPreviewEntity(void* entity, const SpPlayerPaint::Variant* variant)
    {
        if (!entity || !ResolveApi())
            return false;
        bool anyChanged = false;
        const uint32_t count = g_ogre.subEntityCount(entity);
        for (uint32_t i = 0; i < count && i < kMaxSubEntities; ++i)
        {
            void* const sub = g_ogre.subEntityAt(entity, i);
            const SharedPtr* const material = sub ? g_ogre.subEntityMaterial(sub) : nullptr;
            if (!material || !material->rep)
                continue;
            const std::string current = NameOf(material->rep);
            const std::string root(RootOf(current));
            if (!variant)
            {
                if (!Made(current))
                    continue;
                Held own;
                LookupMaterial(root, own);
                if (own.ptr.rep)
                {
                    g_ogre.setSubEntityMaterial(sub, own.ptr);
                    anyChanged = true;
                }
                continue;
            }
            if (KeyOf(current) == variant->key)
            {
                anyChanged = true;
                continue;
            }
            const std::string key = StockKey(root);
            const std::string mask = MaskFor(key);
            if (mask.empty())
                continue;
            Held own;
            if (Made(current))
                LookupMaterial(root, own);
            Build build;
            build.name = root + std::string(kTag) + variant->key;
            build.source = root;
            build.fallbackSource = material->rep;
            build.root = root;
            build.key = key;
            build.mask = mask;
            build.paint = variant;
            const std::string& name = build.name;
            Layer failed = Layer::None;
            const char* why = "";
            const SharedPtr* const built = EnsureBuilt(g_previewBuilt, build, failed, why);
            if (!built)
            {
                // Show the model's own material, not the paint picked before this one.
                if (own.ptr.rep)
                    g_ogre.setSubEntityMaterial(sub, own.ptr);
                continue;
            }
            g_ogre.setSubEntityMaterial(sub, *built);
            LogShimA(LogLevel::Info, kComponent, "[PAINT] preview %s -> %s", root.c_str(), name.c_str());
            anyChanged = true;
        }
        return anyChanged;
    }

    void ReleasePreviewMaterials()
    {
        const size_t count = g_previewBuilt.size();
        ReleasePool(g_previewBuilt);
        if (count)
            LogShimA(LogLevel::Info, kComponent, "[PAINT] removed %u preview clone material(s)",
                     static_cast<unsigned>(count));
    }
}
