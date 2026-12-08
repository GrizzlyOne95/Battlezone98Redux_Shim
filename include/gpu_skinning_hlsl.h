// Pure source transform for the experimental GPU skinning path. No Win32, no
// Ogre: turns an installed HLSL vertex entry point into a hardware-skinned
// twin so the runtime can build skinned clones of the stock craft programs
// without shipping copies of them. Kept C++14 for the Ogre-header TU.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace BZROpenShim
{
    namespace GpuSkinning
    {
        // Name of the bone palette uniform the transform adds. It is a float4
        // array, three rows per bone, so Ogre's world_matrix_array_3x4 auto
        // constant fills it directly and matrix packing does not matter.
        constexpr const char* kBonePaletteUniform = "osGpuSkinBones";

        constexpr int kMinWeightsPerVertex = 1;
        constexpr int kMaxWeightsPerVertex = 4;

        struct SkinnedSourceResult
        {
            bool ok = false;
            std::string source;
            // Why the transform refused; empty on success.
            std::string error;
            // Parameter names the transform skinned, for logging.
            std::string positionParam;
            std::string normalParam;
            // True when the source's #if structure was evaluated with the
            // program's defines (so conditional parameters were decided).
            bool conditionalsResolved = false;
        };

        // Rewrites `void <entryPoint>(...)` so that, before the original body
        // runs, its POSITION input (and NORMAL input, when present) is replaced
        // by the weighted sum of the bone-transformed input. The blend mirrors
        // Ogre's software path: sum_i(w_i * (M_i * p)) for positions, the 3x3
        // part for normals, then the normal is renormalised.
        //
        // `defines` is the program's preprocessor_defines ("A,B=2;C"). The
        // file's #if/#ifdef/#ifndef/#elif/#else structure, with its own
        // #define/#undef lines, is evaluated against them, so the entry point
        // and its signature are read as the compiler will see them. The output
        // keeps every directive: the twin is compiled with the same defines.
        //
        // Refuses (ok == false) rather than guess when the entry point is not
        // found exactly once, does not return void, takes a struct input, or
        // already uses BLENDINDICES/BLENDWEIGHT. A POSITION/NORMAL declared
        // under a conditional is refused only when the conditionals cannot be
        // evaluated: an active #include or #error, a function-like macro or a
        // compiler/Ogre-defined name (__*, OGRE_*, SHADER_MODEL*) in a test.
        // TANGENT/BINORMAL inputs pass through unskinned, because Ogre's
        // software blend leaves them in bind pose too.
        SkinnedSourceResult MakeSkinnedVertexSource(
            const std::string& source,
            const std::string& entryPoint,
            int weightsPerVertex,
            int maxBones,
            const std::string& defines = std::string());

        // Per-instance input the instanced transform adds. Ogre's D3D11 input
        // layout must name every shader input in the vertex declaration, so
        // the instance index arrives as a declared stream, not SV_InstanceID.
        constexpr const char* kInstanceBaseInput = "osGpuInstBase";
        constexpr const char* kInstanceBaseSemantic = "TEXCOORD15";

        // Turns a MakeSkinnedVertexSource result into its instanced twin, for
        // draws that concatenate several objects' palettes: widens the palette
        // to maxBones, adds a per-instance `float osGpuInstBase : TEXCOORD15`
        // holding the instance's first palette bone, and offsets every blend
        // index by it. Refuses (ok == false) when the text is not exactly one
        // skinned entry, or already uses TEXCOORD15.
        SkinnedSourceResult MakeInstancedSkinnedVertexSource(
            const std::string& skinnedSource,
            int maxBones,
            bool emitWorldToLocal = false);

        // With emitWorldToLocal, the instanced twin also writes the inverse of
        // the instance's bone-0 world matrix (the matrix Ogre's per-object
        // world auto constants use under hardware skinning) as three affine
        // rows, first among the entry's outputs, for a pixel shader built with
        // kInstancedViewToLocalDefine. Refuses when the source already names
        // one of these TEXCOORDs.
        constexpr const char* kWorldToLocalOutput = "osGpuInstWorldToLocal";
        // Define the Enhanced base pixel shader keys its per-instance
        // surfaceViewToLocal on (openshim_enhanced_base-sm4.hlsl).
        constexpr const char* kInstancedViewToLocalDefine = "OSE_INSTANCED_VIEW_TO_LOCAL";
        // Its uniform there: inverse_view_matrix, composed with the rows above.
        constexpr const char* kInstancedInverseViewUniform = "osSurfaceInverseView";

        // FNV-1a over the text, for program names: Ogre's microcode cache is
        // keyed by program name, so a name must change when its source does.
        unsigned long long HashText(const std::string& text);

        // Ogre decides hardware skinning per material scheme, for the whole
        // Entity: one sub-entity without a skinned technique in a scheme
        // (e.g. no glow technique, so the glow listener answers unskinned)
        // puts every sub-entity on CPU-blended vertex data there, and a
        // sibling's skinned technique in that scheme then draws without
        // BLENDINDICES/BLENDWEIGHT and throws per draw. Only `scheme` is
        // compared: the caller passes the glow scheme, the one whose miss
        // handler (the game's glow listener -> Glow/Null) is unskinned;
        // OpenShim's own en-* fallbacks keep a miss skinned. Each entry is
        // one sub-entity's scheme indices with a supported technique; found
        // is set when `having` has `scheme` and `missing` lacks it.
        struct SchemeSetMismatch
        {
            bool found = false;
            uint16_t scheme = 0;
            size_t having = 0;
            size_t missing = 0;
        };
        SchemeSetMismatch FindSchemeSetMismatch(
            const std::vector<std::vector<uint16_t>>& schemesPerSubEntity, uint16_t scheme);
    }
}
