#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace BZROpenShim::NativeChunks
{
// Ogre's serialized assets, not live Mesh/SubMesh layouts. Invalid, unsupported
// or incomplete geometry fails closed. Output retains original vertex streams
// (normals, tangents, UV sets and colours) and material names, without
// skinning.
//
// The engine's physical fragment carries the source node's full world matrix
// (ChunkEffect::CreateChunk copies obj_rel_parent_matrix), so vertices are
// stored in the bone's own frame: translation AND bind rotation removed.
// They are then centred on the piece's bounds; `center` is that centre in
// the bone frame (Ogre render axes), which the fragment origin must move to
// so the piece spins about its own geometry rather than the bone pivot.
struct Piece
{
    std::string name;
    std::vector<uint8_t> mesh;
    uint32_t triangles = 0;
    float center[3] = {0, 0, 0};
};
// Extract also closes each piece's open boundary loops (the parts of a
// multi-part model are open shells) with an extra submesh using
// openshim_fracture_interior; flat sheets, noise-sized, non-planar and huge
// loops stay open. Cap triangles count in Piece::triangles.
struct ChunkCapStats
{
    uint32_t capLoops = 0;  // loops closed
    uint32_t openLoops = 0; // loops left open (skipped)
};
bool Extract(const std::vector<uint8_t> &mesh, const std::vector<uint8_t> &skeleton, std::vector<Piece> &pieces,
             std::string &error, ChunkCapStats *capStats = nullptr);
std::string SkeletonName(const std::vector<uint8_t> &mesh);
// World-space (sim axes) displacement that moves a fragment's origin from its
// bone pivot onto the piece centre. right/up/front are the fragment's legacy
// basis columns; sim space is Ogre's with Z mirrored. Fails on a degenerate
// basis or non-finite input.
bool FragmentOriginShift(const float right[3], const float up[3], const float front[3], const float center[3],
                         double out[3]);
// Skinned gibs (OpenShim SkinnedGibs): the runtime twin of
// scripts/export_gib_payloads.py. Every face goes to its dominant bone
// (summed weights over its three corners; unweighted faces are skipped);
// bones owning fewer than minFaceFraction of all faces, or matching
// dropPattern, roll up into their parent deepest first unless they match
// keepPattern or are a root; submeshes whose material matches
// weaponMaterialPattern become one uncapped "weapon" piece driven by their
// dominant bone; and each cut (an edge shared by two body pieces in the
// position-welded topology) is closed by a torn-flesh cap: concentric rings
// that follow the rim's shape (a thin skin edge, a pale fat band, muscle to a
// slightly bulged centre; limb cuts end the muscle in a bone ring around a
// marrow core), with smooth normals and planar UVs, one extra submesh per
// zone. Everything is deterministic: the small ragged offsets hash the welded
// positions. No vertex colours (see CapVertex in native_chunk_mesh.cpp). Patterns are ECMAScript, case-insensitive, searched; empty
// matches nothing. Pieces are written like Extract's: in the driving bone's
// bind frame, centred on their bounds, with `piece.center` that centre in the
// bone frame, so world = entityNode * boneDerived * translate(center).
struct GibOptions
{
    float minFaceFraction = 0.025f;
    std::string keepPattern = "head$";
    std::string dropPattern = "nub|footsteps|finger|toe|clavicle";
    std::string weaponMaterialPattern = "gun|laser|weapon|rifle";
    // Cap zones are separate submeshes so each carries its own material
    // colour: capMaterial is the muscle (and the plain fan); the others are
    // the thin skin edge, the fat band, and the bone and marrow of limb cuts.
    std::string capMaterial = "openshim_gib_flesh";
    std::string capSkinMaterial = "openshim_gib_flesh_skin";
    std::string capFatMaterial = "openshim_gib_flesh_fat";
    std::string capBoneMaterial = "openshim_gib_flesh_bone";
    std::string capClotMaterial = "openshim_gib_flesh_clot";
    std::string capMarrowMaterial = "openshim_gib_flesh_marrow";
    // Cuts of a driving bone matching this pattern (limbs, neck) also get a
    // bone/marrow ring in the middle of the cap.
    std::string limbPattern = "arm|forearm|leg|thigh|calf|shin|knee|elbow|neck";
    float capUvScale = 4.0f;
    bool caps = true;
    // Torn-flesh rings (rim, inset ragged ring, bulged centre) instead of the
    // plain fan; loops that are degenerate, huge or far from planar fall back.
    bool capRings = true;
    // Loops that rings cannot follow are ear-clipped; with this on, a thin skin
    // and fat band is inset along the rim where it does not self-intersect.
    bool capBands = true;
    // Small torn tissue flaps along the rim of ringed caps (skin/blood-film material).
    bool capFlaps = true;
};
struct GibPiece
{
    Piece piece;           // name gib_<bone> (lower case) or gib_weapon
    uint16_t bone = 0;     // driving bone handle (== Ogre bone index)
    std::string boneName;  // driving bone name
    float radius = 0;      // bound radius about the piece centre
    uint32_t capTriangles = 0;
    // How the cut loops were closed: rings, ear-clipped polygon, centroid fan (last resort).
    uint32_t capRingLoops = 0, capEarLoops = 0, capFanLoops = 0;
    bool weapon = false;
};
bool ExtractGibs(const std::vector<uint8_t> &mesh, const std::vector<uint8_t> &skeleton, const GibOptions &options,
                 std::vector<GibPiece> &pieces, std::string &error);
// Runtime fracture (OpenShim FractureOnePiece): a whole model (the caller skips
// models with a turret part) is cut into capped pieces by recursive bisection,
// so a craft or building can be thrown apart like debris.
// Everything is deterministic: the cut planes hash the mesh bytes. Every cut is
// closed immediately (ear-clipped on the plane, fan as a last resort) in an
// extra submesh using `interiorMaterial`; open chains of a non-manifold source
// stay uncapped. Pieces are written like ExtractGibs output: in the single root
// bone's bind frame (the heaviest-weighted bone when there are several roots;
// mesh space with no skeleton, bone 0), centred, `center` filled, `radius` set,
// named frac_<n>. Returns false (with `error`) for a model too small or too sparse to cut.
struct FractureOptions
{
    float minRadius = 1.0f;       // bound radius below which a model is left alone
    float lowRadius = 4.0f;       // radius at or below which minPieces is used
    float highRadius = 12.0f;     // radius at or above which maxPieces is used
    uint32_t minPieces = 4;
    uint32_t maxPieces = 8;
    float minFaceFraction = 0.04f; // a cut leaving a side with fewer source faces is retried
    uint32_t cutAttempts = 4;
    float tiltDegrees = 30.0f;
    // Texture repeats per mesh unit (metre) on cut faces. The cap texture is a
    // 512 px photo-like image, so a 1 m tile reads as fine speckle on a
    // building; 0.25 is one tile per 4 m.
    float capUvScale = 0.25f;
    uint32_t minFaces = 16;       // sources with fewer triangles are not cut
    std::string interiorMaterial = "openshim_fracture_interior";
    // Skeleton bones (geom names) whose triangles are dropped before the cut,
    // with all their descendants: parts the stock partial fragment already
    // threw. Exact name first, else case-insensitive. A triangle goes with its
    // dominant-weight bone. Any name that matches no bone gives no pieces (fail closed).
    std::vector<std::string> excludeBones;
    // When non-empty, only triangles whose dominant-weight bone is one of
    // these (or a descendant) are cut: one part on its own (FracturePerPart).
    // Same name matching as excludeBones, which still applies on top. A name
    // that matches no bone fails closed (no pieces).
    std::vector<std::string> includeBones;
};
struct FractureStats
{
    uint32_t cuts = 0;
    uint32_t capLoops = 0;  // closed loops capped (ear-clipped or fan)
    uint32_t fanLoops = 0;  // of those, the fan fallback
    uint32_t openLoops = 0; // cut loops left uncapped (inward-facing or zero area)
    uint32_t islandSplits = 0; // extra pieces made by splitting disconnected islands
    std::vector<uint32_t> rawComponents; // welded components of every piece, before the contact union
    bool transient = false; // failed for a reason other than the mesh itself (out of memory)
};
// Cache identity of an exclude (or include) list: lower-cased, sorted, deduped
// names joined by newlines; empty for an empty list (or one of empty names only).
std::string FractureExcludeKey(const std::vector<std::string> &names);
bool ExtractFracture(const std::vector<uint8_t> &mesh, const std::vector<uint8_t> &skeleton,
                     const FractureOptions &options, std::vector<GibPiece> &pieces, std::string &error,
                     FractureStats *stats = nullptr);
// The stock chunklet shapes already embedded for batching, emitted on demand
// with the game's scrap material. No skeleton, texture or payload pack needed.
Piece StockFallbackMesh(unsigned kind);
unsigned StockFallbackKind(std::string_view seed);
// Exact generated resource names only; vehicle pieces and similarly named
// custom assets must never become generic debris.
unsigned StockFallbackBatchKind(std::string_view resource);
// ShellCasings: a unit-length cartridge case along local +Z (centred, rim and
// base at -Z, open mouth at +Z) with `sides` facets (6..32), position/normal/
// uv0 (brushed finish atlas), in two submeshes using openshim_casing_brass
// and openshim_casing_rim; recessed primer and a real hollow mouth.
// Deterministic; an out-of-range side count returns an empty piece.
Piece CasingMesh(unsigned sides);
// Producer rally beacon (~5.9 m, origin at the base centre, Y up): hex plinth,
// mast and braces in openshim_rally_beacon_frame; an octahedron lamp and four
// ground chevrons in openshim_rally_beacon_lamp. position/normal/uv0, closed
// flat-shaded solids, deterministic. amberLamp = true is the Factory variant:
// same geometry, the lamp submesh uses openshim_rally_beacon_lamp_fac and the
// piece is named openshim_rally_beacon_fac.
Piece RallyBeaconMesh(bool amberLamp = false);
// LaserSight: an open tapered tube along local +Z from z = 0 (radius 1) to
// z = 1 (radius 0.5) with `sides` facets (3..32), position/normal/uv0 (u
// around, v along), one submesh using openshim_lasersight_beam. The node
// scales it to the beam. Deterministic; an out-of-range side count returns an
// empty piece.
Piece LaserBeamMesh(unsigned sides);
// LaserSight ballistic arc: piece `section` of `sections` (1..64) of the
// LaserBeamMesh taper and texture, still spanning z 0..1, so pieces laid end
// to end along a curve read as one beam. Section 0 of 1 is byte-identical to
// LaserBeamMesh(sides). Out-of-range arguments return an empty piece.
// `span` (0..1] is how much of the beam's taper and texture fade the whole
// set of sections covers: 1 = the straight beam's full fade, less keeps the
// far end brighter and thicker (the ballistic arc's ground contact).
Piece LaserBeamSectionMesh(unsigned sides, unsigned section, unsigned sections, float span = 1.0f);
} // namespace BZROpenShim::NativeChunks
