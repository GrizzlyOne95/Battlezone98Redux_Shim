// dx11_ssao_tests.cpp
//
// Pins the pure parts of the last-frame SSAO (include/dx11_ssao_policy.h):
// the ScreenSpaceAOStrength/ScreenSpaceAODirect/debug parsing, the reprojection matrix and the
// clip-w history test the Enhanced shaders apply, the depth -> clip w formula
// of the AO compute pass, and the shader-side define gate and slot/magic
// contract (both OSE_SSAO blocks, read from the shipped SM4 shaders).

#include "dx11_ssao_policy.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include "test_check.h"

using OpenShimTest::Check;
using OpenShimTest::Require;
using namespace BZROpenShim::Ssao;

namespace
{
    bool Near(float a, float b, float tolerance = 1e-4f)
    {
        return std::fabs(a - b) <= tolerance;
    }

    // D3D-depth perspective as Ogre's getProjectionMatrixWithRSDepth builds
    // it for a camera looking down -Z: near 0.08, far 1125 (the PlayerCam
    // values the frame bridge observed), 64.37 degree vertical FOV, 16:9.
    void Perspective(float m[16])
    {
        const float n = 0.08f, f = 1125.0f;
        const float yScale = 1.0f / std::tan(0.5f * 64.3664372f * 3.14159265f / 180.0f);
        for (int i = 0; i < 16; ++i)
            m[i] = 0.0f;
        m[0] = yScale / (16.0f / 9.0f);
        m[5] = yScale;
        m[10] = f / (n - f);
        m[11] = f * n / (n - f);
        m[14] = -1.0f;
    }

    // View matrix of a camera at `eye` turned `yaw` radians about +Y
    // (inverse of the camera's world transform).
    void View(float m[16], const float eye[3], float yaw)
    {
        const float c = std::cos(yaw), s = std::sin(yaw);
        // Camera world rotation R = RotY(yaw); view = R^T * T(-eye).
        const float r[9] = { c, 0, -s, 0, 1, 0, s, 0, c }; // R^T rows
        for (int row = 0; row < 3; ++row)
        {
            m[row * 4 + 0] = r[row * 3 + 0];
            m[row * 4 + 1] = r[row * 3 + 1];
            m[row * 4 + 2] = r[row * 3 + 2];
            m[row * 4 + 3] = -(r[row * 3 + 0] * eye[0] + r[row * 3 + 1] * eye[1] + r[row * 3 + 2] * eye[2]);
        }
        m[12] = m[13] = m[14] = 0.0f;
        m[15] = 1.0f;
    }

    void Transform(const float m[16], const float p[3], float out[4])
    {
        for (int row = 0; row < 4; ++row)
            out[row] = m[row * 4 + 0] * p[0] + m[row * 4 + 1] * p[1] + m[row * 4 + 2] * p[2] + m[row * 4 + 3];
    }

    void TestParsing()
    {
        CHECK(ParseStrength(nullptr) == kDefaultStrength);
        CHECK(ParseStrength("") == kDefaultStrength);
        CHECK(ParseStrength("   ") == kDefaultStrength);
        CHECK(ParseStrength("abc") == kDefaultStrength);
        CHECK(ParseStrength("0.5x") == kDefaultStrength);
        CHECK(Near(ParseStrength("0.5"), 0.5f));
        CHECK(Near(ParseStrength(" 1.25 "), 1.25f));
        CHECK(ParseStrength("0") == 0.0f);
        CHECK(ParseStrength("-3") == 0.0f);
        CHECK(ParseStrength("7") == kMaxStrength);

        // ScreenSpaceAODirect: absent/invalid -> 0.3, clamped to [0, 1].
        CHECK(ParseDirect(nullptr) == kDefaultDirect);
        CHECK(ParseDirect("") == kDefaultDirect);
        CHECK(ParseDirect("x") == kDefaultDirect);
        CHECK(Near(ParseDirect(" 0.6 "), 0.6f));
        CHECK(ParseDirect("0") == 0.0f);
        CHECK(ParseDirect("-1") == 0.0f);
        CHECK(ParseDirect("4") == 1.0f);
        CHECK(ParseStrength("nan") == kDefaultStrength);
        CHECK(ParseDebugMode("1") == 1);
        CHECK(ParseDebugMode("0") == 0);
        CHECK(ParseDebugMode("yes") == 0);
        CHECK(ParseDebugMode(nullptr) == 0);
    }

    void TestAffineInverse()
    {
        const float eye[3] = { 12.0f, 3.5f, -40.0f };
        float view[16], inverse[16], product[16];
        View(view, eye, 0.7f);
        Require(InvertAffine(view, inverse), "affine inverse of a view matrix");
        Multiply(view, inverse, product);
        for (int i = 0; i < 16; ++i)
            CHECK(Near(product[i], (i % 5 == 0) ? 1.0f : 0.0f, 1e-5f));
        float projection[16];
        Perspective(projection);
        CHECK(!InvertAffine(projection, inverse)); // not affine
        float singular[16] = {};
        singular[15] = 1.0f;
        CHECK(!InvertAffine(singular, inverse));
    }

    // A static world point seen from two camera poses: the reprojection of
    // its current view-space position must land where the previous camera
    // projected it, with the previous clip w.
    void TestReprojection()
    {
        float projection[16];
        Perspective(projection);
        const float prevEye[3] = { 100.0f, 20.0f, 50.0f };
        const float curEye[3] = { 101.5f, 20.2f, 48.0f };
        float prevView[16], curView[16], m[16];
        View(prevView, prevEye, 0.30f);
        View(curView, curEye, 0.34f);
        Require(BuildReprojection(prevView, projection, curView, m), "reprojection builds");

        const float world[3] = { 90.0f, 18.0f, 20.0f };
        float prevViewPos[4], prevClip[4], curViewPos[4];
        Transform(prevView, world, prevViewPos);
        Transform(projection, prevViewPos, prevClip);
        Transform(curView, world, curViewPos);
        float u = 0, v = 0, w = 0;
        Require(Reproject(m, curViewPos, u, v, w), "visible point reprojects");
        CHECK(Near(w, prevClip[3], 1e-3f));
        CHECK(Near(u, prevClip[0] / prevClip[3] * 0.5f + 0.5f, 1e-4f));
        CHECK(Near(v, 0.5f - prevClip[1] / prevClip[3] * 0.5f, 1e-4f));
        CHECK(w > 0.0f && Near(w, -prevViewPos[2], 1e-3f));

        // Same camera both frames: identity in screen space.
        Require(BuildReprojection(curView, projection, curView, m), "static reprojection builds");
        float curClip[4];
        Transform(projection, curViewPos, curClip);
        CHECK(Reproject(m, curViewPos, u, v, w));
        CHECK(Near(u, curClip[0] / curClip[3] * 0.5f + 0.5f, 1e-5f));
        CHECK(Near(v, 0.5f - curClip[1] / curClip[3] * 0.5f, 1e-5f));

        // Behind the previous camera and off its screen are rejected.
        const float behind[3] = { 0.0f, 0.0f, 5.0f };
        CHECK(!Reproject(m, behind, u, v, w));
        const float offscreen[3] = { 500.0f, 0.0f, -10.0f };
        CHECK(!Reproject(m, offscreen, u, v, w));

        // A non-affine "view" is refused instead of producing garbage.
        CHECK(!BuildReprojection(prevView, projection, projection, m));
    }

    void TestHistoryAndDepth()
    {
        CHECK(AcceptHistory(100.0f, 100.0f));
        CHECK(AcceptHistory(100.0f, 101.9f));
        CHECK(!AcceptHistory(100.0f, 102.5f)); // disocclusion: a nearer/farther surface
        CHECK(!AcceptHistory(100.0f, 0.0f));   // sky or cleared depth stores 0
        CHECK(!AcceptHistory(0.0f, 1.0f));

        // The compute pass's depth -> clip w must invert the projection.
        // Float depth near 1 limits it to about 1e-3 relative at 1 km with a
        // 0.08 near plane (D24 is no better), well inside kDepthTolerance.
        float projection[16];
        Perspective(projection);
        const float distances[] = { 0.5f, 3.0f, 40.0f, 300.0f, 1000.0f };
        for (float distance : distances)
        {
            const float viewPos[3] = { 1.0f, -2.0f, -distance };
            float clip[4];
            Transform(projection, viewPos, clip);
            const float depth = clip[2] / clip[3];
            float w = 0.0f;
            Check(ClipWFromDepth(projection, depth, w) && Near(w, clip[3], distance * 2e-3f),
                  "clip w recovered from depth at " + std::to_string(distance));
        }
    }

    std::string ReadFile(const char* path)
    {
        std::ifstream file(path, std::ios::binary);
        std::ostringstream text;
        text << file.rdbuf();
        std::string s = text.str();
        std::string out;
        out.reserve(s.size());
        for (char c : s)
            if (c != '\r')
                out.push_back(c);
        return out;
    }

    std::string Block(const std::string& source)
    {
        const size_t begin = source.find("// OSE_SSAO_BLOCK_BEGIN");
        const size_t end = source.find("// OSE_SSAO_BLOCK_END");
        if (begin == std::string::npos || end == std::string::npos || end < begin)
            return {};
        return source.substr(begin, end - begin);
    }

    // The define gate: the AO is only declared for Enhanced per-pixel
    // permutations, and its registers/magic match the native constants.
    void TestShaderContract()
    {
        const std::string base = ReadFile(OPENSHIM_ENHANCED_BASE_SM4);
        const std::string terrain = ReadFile(OPENSHIM_ENHANCED_TERRAIN_SM4);
        Require(!base.empty() && !terrain.empty(), "Enhanced SM4 shaders readable");
        const std::string baseBlock = Block(base);
        const std::string terrainBlock = Block(terrain);
        Require(!baseBlock.empty() && !terrainBlock.empty(), "both shaders carry an OSE_SSAO block");
        CHECK(baseBlock == terrainBlock);

        const std::string gate = "#if defined(ENHANCED_MODE) && !defined(VERTEX_LIGHTING)\n#define OSE_SSAO_DECLARED 1\n";
        CHECK(baseBlock.find(gate) != std::string::npos);
        char magic[64];
        std::snprintf(magic, sizeof(magic), "#define OSE_SSAO_MAGIC %.1f\n", static_cast<double>(kParamsMagic));
        CHECK(baseBlock.find(magic) != std::string::npos);
        char slot[96];
        std::snprintf(slot, sizeof(slot), "Texture2D<float4> oseSsaoTexture : register(t%u);", kAoSlot);
        CHECK(baseBlock.find(slot) != std::string::npos);
        std::snprintf(slot, sizeof(slot), "Texture2D<float4> oseSsaoParams : register(t%u);", kParamsSlot);
        CHECK(baseBlock.find(slot) != std::string::npos);
        std::snprintf(slot, sizeof(slot), "Texture2D<float> oseContactShadowTexture : register(t%u);", kParamsSlot + 1);
        CHECK(baseBlock.find(slot) != std::string::npos);
        char texel[64];
        std::snprintf(texel, sizeof(texel), "oseSsaoParams.Load(int3(%u, 0, 0))", kParamsTexels - 1);
        CHECK(baseBlock.find(texel) != std::string::npos);

        // Every use outside the block is either guarded or the constant 1.
        for (const std::string* source : { &base, &terrain })
        {
            CHECK(source->find("    float3 oseBentNormal;\n    float oseContactShadow;\n    float4 oseSsao = ose_ssao(viewPos, oseBentNormal, oseContactShadow);\n    float oseSsaoDirect = ose_ssao_direct(oseSsao);\n"
                               "#else\n    float3 oseBentNormal = float3(0.0, 0.0, 0.0);\n    float oseContactShadow = 1.0;\n    float4 oseSsao = float4(1.0, 0.0, 1.0, 0.0);\n    float oseSsaoDirect = 1.0;\n") !=
                  std::string::npos);
            // ScreenSpaceAODirect reaches the sun's diffuse in both Enhanced
            // loop branches (PBR and no-specular), and nothing else.
            std::size_t uses = 0;
            for (std::size_t at = source->find("(i == 0 && lightPosition[i].w == 0.0 ? oseSsaoDirect : 1.0)"); at != std::string::npos;
                 at = source->find("(i == 0 && lightPosition[i].w == 0.0 ? oseSsaoDirect : 1.0)", at + 1))
                ++uses;
            CHECK(uses == 2);
            CHECK(source->find("#if defined(OSE_SSAO_DECLARED)\n    if (oseSsao.y > 0.5)\n        oColor.xyz = ose_ssao_debug(oseSsao);\n#endif\n") !=
                  std::string::npos);
        }
    }
}

int main()
{
    TestParsing();
    TestAffineInverse();
    TestReprojection();
    TestHistoryAndDepth();
    TestShaderContract();
    if (OpenShimTest::ExitCode() == 0)
        std::printf("dx11_ssao_tests: all checks passed\n");
    return OpenShimTest::ExitCode();
}
