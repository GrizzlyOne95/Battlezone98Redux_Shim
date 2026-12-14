#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace BZROpenShim::NativeChunks
{
// The default SkinnedGibs flesh: a procedural, tileable muscle texture and the
// materials for each zone of the cut caps (muscle, thin skin edge, fat band,
// bone, marrow). Pure and deterministic (no clock, no RNG state), shared by the
// runtime writer, the benchmark's preview dump and the tests.
//
// The materials inherit the stock BZBase (`material X : BZBase`, textures through
// `set_texture_alias DiffuseMap ...`), exactly like the stock pilots, so the
// stock vertex/fragment programs run on both renderers: DX9 SM3 HLSL and the DX11
// SM4 base programs (base-sm4.hlsl reads POSITION, TEXCOORD0 and NORMAL only;
// no program defines VERTEX_TANGENTS, so no tangent stream is needed). A plain
// fixed-function pass is not an option on DX11 without the compatibility layer,
// which the shipped config leaves off. Zone colours are tiny solid textures
// because the base programs are texture driven; vertex colours are not used
// (every DX11 path reads a packed colour as raw RGBA while the stock programs
// swizzle it).
//
// Bump kGibFleshVersion whenever a texture or material text changes: it is part
// of each generated file's first line / TGA id, which is how the runtime
// recognises (and replaces) a stale generated copy, while a file without the
// marker is the user's and is left alone.
inline constexpr const char *kGibFleshVersion = "v11";
inline constexpr const char *kGibFleshMaterialName = "openshim_gib_flesh";
inline constexpr const char *kGibFleshMaterialFile = "openshim_gib_flesh.material";
// Skin, fat, bone and marrow live in their own file so a mod can restyle the
// muscle (openshim_gib_flesh.material) without losing the other zones.
inline constexpr const char *kGibFleshZoneMaterialFile = "openshim_gib_flesh_zones.material";
inline constexpr const char *kGibFleshTextureFile = "openshim_gib_flesh.tga";
// Plain white SpecularMaps, one per material file so overriding one file never
// removes the other's. BZBase's default SpecularMap is white.png, which stock
// Redux does not ship (only CR does), so without these the gibs logged a
// missing-texture error and drew a blank layer whenever CR was not loaded.
inline constexpr const char *kGibFleshSpecularFile = "openshim_gib_flesh_spec.tga";
inline constexpr const char *kGibFleshZoneSpecularFile = "openshim_gib_flesh_zones_spec.tga";
// Ownership prefixes of the generated files' first lines (any version).
inline constexpr const char *kGibFleshMaterialMarker = "// OpenShim SkinnedGibs default flesh material";
inline constexpr const char *kGibFleshZoneMaterialMarker = "// OpenShim SkinnedGibs default flesh zone materials";
inline constexpr unsigned kGibFleshTextureSize = 256;

// Every generated texture: the muscle image, one tiny solid image per zone and
// a white SpecularMap per material file
// (the base programs do not take a colour from the material).
struct GibFleshTexture
{
    const char *file;
    bool zone; // belongs to openshim_gib_flesh_zones.material, else to the muscle material
    std::vector<uint8_t> tga;
};
std::vector<GibFleshTexture> GibFleshTextures();

// FractureOnePiece's cut faces: a dark scorched-metal material with a tiny
// generated texture, made the same way (BZBase-derived, versioned header, yields
// to a payload pack's own file of the same name).
inline constexpr const char *kFractureInteriorMaterialName = "openshim_fracture_interior";
inline constexpr const char *kFractureInteriorMaterialFile = "openshim_fracture_interior.material";
// The cap texture set is embedded in the plugin (fracture_interior_textures.rc)
// and written beside the material; the .tga is the earlier generated texture,
// removed when found.
inline constexpr const char *kFractureInteriorTextureFile = "openshim_fracture_interior.dds";
inline constexpr const char *kFractureInteriorNormalFile = "openshim_fracture_interior_n.dds";
inline constexpr const char *kFractureInteriorSpecularFile = "openshim_fracture_interior_s.dds";
inline constexpr const char *kFractureInteriorEmissiveFile = "openshim_fracture_interior_e.dds";
inline constexpr const char *kFractureInteriorLegacyTextureFile = "openshim_fracture_interior.tga";
inline constexpr const char *kFractureInteriorMaterialMarker = "// OpenShim FractureOnePiece default interior material";
std::string FractureInteriorMaterialHeader();
std::string FractureInteriorMaterialScript();

// The dust a sinking fracture piece kicks up: camera-facing puffs (an Ogre
// BillboardSet) with a generated soft, clumpy alpha blob. The material mirrors
// the stock BZSprite/AlphaBlend sprites (Effect_vertex/Effect_fragment, alpha
// blend, no depth write, black in the glow scheme), so it runs on DX9 and DX11
// alike. The dust tone is the pass diffuse; the billboard colour is kept grey
// (R = G = B) because DX11's Effect program swizzles a packed colour .bgra, and
// its alpha drives the fade. Same override rules as the interior material. The
// stock smoke.png is a 4x4 frame atlas, and the shipped OgreMain exports no
// per-billboard texcoord setter, hence the generated single-frame texture.
inline constexpr const char *kFractureDustMaterialName = "openshim_fracture_dust";
inline constexpr const char *kFractureDustMaterialFile = "openshim_fracture_dust.material";
inline constexpr const char *kFractureDustTextureFile = "openshim_fracture_dust.tga";
inline constexpr const char *kFractureDustMaterialMarker = "// OpenShim FractureOnePiece default sink dust material";
inline constexpr unsigned kFractureDustTextureSize = 64;
std::string FractureDustMaterialHeader();
std::string FractureDustMaterialScript();
// Uncompressed 32-bit TGA: near-white RGB, alpha a soft clumpy blob that is 0
// at the border (the material clamps). Deterministic.
std::vector<uint8_t> FractureDustTextureTga();

// Person gib gore effects (arterial mist puffs, flying blood droplets/trails,
// and terrain-conforming blood splats/pools). Same shader pattern as
// FractureDust (Effect_vertex/Effect_fragment, alpha blend, no depth write,
// black in glow, grey vertex colour so DX11's .bgra swizzle never turns blood
// blue; the red tone lives in the pass diffuse). Same mod-override rules.
inline constexpr const char *kGibBloodMistMaterialName = "openshim_gib_blood_mist";
inline constexpr const char *kGibBloodMistMaterialFile = "openshim_gib_blood_mist.material";
inline constexpr const char *kGibBloodMistTextureFile = "openshim_gib_blood_mist.tga";
inline constexpr const char *kGibBloodMistMaterialMarker = "// OpenShim SkinnedGibs default blood mist material";
inline constexpr unsigned kGibBloodMistTextureSize = 64;
std::string GibBloodMistMaterialHeader();
std::string GibBloodMistMaterialScript();
std::vector<uint8_t> GibBloodMistTextureTga();

inline constexpr const char *kGibBloodDropMaterialName = "openshim_gib_blood_drop";
inline constexpr const char *kGibBloodDropMaterialFile = "openshim_gib_blood_drop.material";
inline constexpr const char *kGibBloodDropTextureFile = "openshim_gib_blood_drop.tga";
inline constexpr const char *kGibBloodDropMaterialMarker = "// OpenShim SkinnedGibs default blood drop material";
inline constexpr unsigned kGibBloodDropTextureSize = 64;
std::string GibBloodDropMaterialHeader();
std::string GibBloodDropMaterialScript();
std::vector<uint8_t> GibBloodDropTextureTga();

inline constexpr const char *kGibBloodPoolMaterialName = "openshim_gib_blood_pool";
inline constexpr const char *kGibBloodPoolMaterialFile = "openshim_gib_blood_pool.material";
inline constexpr const char *kGibBloodPoolTextureFile = "openshim_gib_blood_pool.tga";
inline constexpr const char *kGibBloodPoolMaterialMarker = "// OpenShim SkinnedGibs default blood pool material";
// 2x2 atlas (four 128x128 variants: two radial impact splatters, two organic
// spreading pools), each padded to alpha=0 along its cell borders.
inline constexpr unsigned kGibBloodPoolTextureSize = 256;
std::string GibBloodPoolMaterialHeader();
std::string GibBloodPoolMaterialScript();
std::vector<uint8_t> GibBloodPoolTextureTga();

// Full first lines of the current generated files, without the newline.
std::string GibFleshMaterialHeader();
std::string GibFleshZoneMaterialHeader();
// The whole scripts (header line included).
std::string GibFleshMaterialScript();
std::string GibFleshZoneMaterialScript();
// kGibFleshTextureSize^2 RGB triples, top row first.
std::vector<uint8_t> GibFleshTextureRgb();
// The same image as an uncompressed 24-bit TGA; its ID field carries the
// version tag so a stale generated texture can be told from a mod's file.
std::vector<uint8_t> GibFleshTextureTga();
// Is `bytes` (the start of a file is enough) a TGA written by this module, of
// any version? Used to remove our own texture when a mod overrides the material.
bool IsGeneratedGibFleshTga(const std::vector<uint8_t> &bytes);
// Is it the current version's?
bool IsCurrentGibFleshTga(const std::vector<uint8_t> &bytes);
} // namespace BZROpenShim::NativeChunks
