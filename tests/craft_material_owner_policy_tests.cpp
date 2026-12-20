// craft_material_owner_policy_tests.cpp
//
// Pins the state logic of the craft material owner
// (include/craft_material_owner_policy.h, issue #1592): the material a part
// shows depends on the state and on what is under it, never on the order in
// which paint, team colour, lights, damage and dust came and went, also when
// GPU skinning re-skins the part or an older system puts back a material it
// remembered.

#include "craft_material_owner_policy.h"
#include "sp_player_paint_policy.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "test_check.h"

using OpenShimTest::Check;
using namespace BZROpenShim::CraftMaterials;
namespace Paint = BZROpenShim::SpPlayerPaint;

namespace
{
    // ---- Names ----------------------------------------------------------
    void Names()
    {
        Look look;
        Check(look.Empty() && StateKey(look, 7).empty(), "empty look: no key");
        look.paint = "t2";
        Check(StateKey(look, 7) == "t2", "own paint alone keeps the 1.0.0.96 key");
        look.team = "t3";
        Check(StateKey(look, 7) == "t2", "own paint hides the team colour: same key, same material");
        look.paint.clear();
        Check(StateKey(look, 7) == "tm.t3", "team colour has its own key space");
        look.lights = "occupied";
        Check(StateKey(look, 7) == "tm.t3~li.occupied", "segments in a fixed order");
        look.values["surfaceDust"] = { 0.3f, 0.0f, 0.0f, 0.0f };
        Check(StateKey(look, 0x2a) == "tm.t3~li.occupied~pp.2a", "a value of the part's own names the part");
        const std::string one = StateKey(look, 0x2a);
        look.values["surfaceDust"] = { 0.9f, 0.0f, 0.0f, 0.0f };
        look.values["surfaceDamage"] = { 0.5f, 0.0f, 0.0f, 0.0f };
        Check(StateKey(look, 0x2a) == one, "numbers and which values are set do not rename the part's copy");

        Check(Made("avtank00@ospaint_t2") && !Made("avtank00") && !Made("exu_surface_cr_1_0"), "the tag marks owner names");
        Check(Made("OpenShim/GpuSkin/3/w4/avtank00@ospaint_t2"), "a copy that keeps the name still counts");
        Check(RootOf("avtank00@ospaint_t2~li.empty") == "avtank00" && RootOf("avtank00") == "avtank00", "root");
        Check(KeyOf("avtank00@ospaint_t2~li.empty") == "t2~li.empty" && KeyOf("avtank00").empty(), "key");

        Check(KeyHasLights("li.empty") && KeyHasLights("t2~li.empty") && KeyHasLights("tm.t3~li.empty~pp.2a"),
              "keys with a lights segment");
        Check(!KeyHasLights("") && !KeyHasLights("t2") && !KeyHasLights("off") && !KeyHasLights("tm.li") &&
              !KeyHasLights("pp.1"), "keys without one");

        Check(KeyHasPaint("t2") && KeyHasPaint("t2~li.empty") && KeyHasPaint("tm.t3~pp.1"), "keys with a paint");
        Check(!KeyHasPaint("") && !KeyHasPaint("off") && !KeyHasPaint("li.empty") && !KeyHasPaint("pp.1") &&
              !KeyHasPaint("li.empty~pp.1"), "keys without one");

        Check(IsLayerKey("t2") && IsLayerKey("camo_green") && IsLayerKey("team-2"), "plain keys");
        Check(!IsLayerKey("") && !IsLayerKey("off") && !IsLayerKey("a.b") && !IsLayerKey("a~b") &&
              !IsLayerKey("A") && !IsLayerKey("a b") && !IsLayerKey("a@b") && !IsLayerKey("a/b"), "refused keys");
        Check(!IsLayerKey(std::string(33, 'a')) && IsLayerKey(std::string(32, 'a')), "length limit");
    }

    // The owner's names for a paint-only look are player paint's 1.0.0.96
    // names, so Campaign Reimagined as released still recognises them.
    void PaintNamesUnchanged()
    {
        Check(kTag == Paint::kCloneTag, "one tag");
        Check(kNeutralKey == Paint::kPaintOff.key, "the neutral key is paint's off key");
        for (const Paint::Variant& variant : Paint::kVariants)
        {
            Check(IsLayerKey(variant.key), "every paint key is a layer key");
            Part part;
            part.root = "avtank00";
            Look look;
            look.paint = variant.key;
            Check(TargetFor(part, look, true).material == Paint::CloneName("avtank00", variant),
                  "paint-only look: same name as player paint made");
            part.root = "OpenShim/GpuSkin/3/w4/avtank00";
            Check(TargetFor(part, look, true).material == Paint::CloneName(part.root, variant),
                  "the same on a GPU-skinned root");
        }
    }

    void Targets()
    {
        Part part;
        part.id = 5;
        part.root = "avtank00";
        Look none;
        Check(TargetFor(part, none, true).material == "avtank00" && !TargetFor(part, none, true).build,
              "empty look: the root itself");
        Check(TargetFor(part, none, false).material == "avtank00@ospaint_off" && TargetFor(part, none, false).build,
              "empty look, root gone: the neutral copy");
        Look red;
        red.paint = "t2";
        Part other = part;
        other.id = 6;
        Check(TargetFor(part, red, true).material == TargetFor(other, red, true).material,
              "two parts, same root and look: one material");
        Look dusty = red;
        dusty.values["surfaceDust"] = { 0.2f, 0.0f, 0.0f, 0.0f };
        Check(TargetFor(part, dusty, true).material != TargetFor(other, dusty, true).material,
              "a value of the part's own: each part its own copy");
        dusty.values.clear();
        Check(TargetFor(part, dusty, true).material == TargetFor(other, dusty, true).material,
              "value cleared: back on the shared material");
    }

    void Observing()
    {
        Part part;
        Observe(part, "avtank00");
        Check(part.root == "avtank00" && part.source == "avtank00", "first sight: the root");
        Applied(part, "avtank00@ospaint_t2");
        Observe(part, "avtank00@ospaint_t2");
        Check(part.root == "avtank00", "the owner's own material changes nothing");
        Observe(part, "OpenShim/GpuSkin/3/w4/avtank00@ospaint_t2");
        Check(part.root == "OpenShim/GpuSkin/3/w4/avtank00" &&
              part.source == "OpenShim/GpuSkin/3/w4/avtank00@ospaint_t2",
              "GPU skinning's twin of ours: its root, and the twin to copy from");
        Observe(part, "OpenShim/GpuSkin/3/w4/avtank00@ospaint_t3");
        Check(part.source == "OpenShim/GpuSkin/3/w4/avtank00@ospaint_t2",
              "an older material of ours on the same root: nothing moves");
        Observe(part, "campaignReimagined_rt_avtank00_neutral_empty");
        Check(part.root == "campaignReimagined_rt_avtank00_neutral_empty" && part.source == part.root,
              "a material from anyone else: the new root");
        Observe(part, "");
        Check(!part.root.empty(), "an unreadable name is ignored");
    }

    // ---- A small world --------------------------------------------------
    // Materials by name. `shown` is what a material draws: the layers the
    // owner writes, and "under", the art it was copied from.
    struct Material
    {
        std::string vertex;  // "cpu" or "gpu"
        std::map<std::string, std::string> shown;
    };

    struct World
    {
        std::map<std::string, Material> materials;
        std::string onPart;      // the material the part shows
        Part part;
        Look look;
        std::string remembered;  // an older system's memory of the part
        bool ok = true;

        World()
        {
            for (const char* name : { "avtank00", "rt_occupied", "rt_empty" })
                materials[name] = Material{ "cpu", { { "under", name } } };
            part.id = 1;
            onPart = "avtank00";
        }

        bool Exists(const std::string& name) const { return materials.count(name) != 0; }

        static std::map<std::string, std::string> Layers(const Look& look)
        {
            std::map<std::string, std::string> out;
            if (!look.paint.empty())
                out["paint"] = look.paint;
            else if (!look.team.empty())
                out["paint"] = "team " + look.team;
            if (!look.lights.empty())
                out["lights"] = look.lights;
            for (const auto& value : look.values)
                out[value.first] = std::to_string(value.second[0]);
            return out;
        }

        // Every layer written, set or not: what the native builder does.
        static void WriteLook(Material& material, const Look& look)
        {
            const std::string under = material.shown["under"];
            material.shown = Layers(look);
            material.shown["under"] = under;
        }

        // The owner's frame for this part.
        void Settle()
        {
            const std::string before = onPart;
            const Step step = Reconcile(part, onPart, look,
                                        [this](const std::string& name) { return Exists(name); });
            if (step.assign)
            {
                if (step.build && !Exists(step.material))
                {
                    Material made = Exists(step.source) ? materials[step.source] : materials[onPart];
                    WriteLook(made, look);
                    materials[step.material] = made;
                }
                if (!Exists(step.material))
                {
                    ok = Check(false, "the owner asked for a material that does not exist: " + step.material) && ok;
                    return;
                }
                onPart = step.material;
                Applied(part, step.material);
            }
            // Numbers of the part's own are written in place.
            if (look.PerPart())
                WriteLook(materials[onPart], look);
            if (materials[onPart].vertex != materials[before].vertex)
                ok = Check(false, "the owner changed the vertex stage: " + before + " -> " + onPart) && ok;
        }

        // What the part must draw now: the look, on the art and vertex stage
        // of the last material anyone else put there.
        bool Right(const std::string& under, const std::string& vertex) const
        {
            std::map<std::string, std::string> want = Layers(look);
            want["under"] = under;
            const Material& shown = materials.at(onPart);
            return shown.shown == want && shown.vertex == vertex;
        }
    };

    enum Op
    {
        kPaint, kTeam, kDamage, kDust, kLeave,          // the issue's five
        kBoard, kRepair, kClean, kNoTeam, kRepaint,     // and their opposites
        kGameOccupied, kGameEmpty, kGameStock,          // someone else re-skins the part
        kGpuSkin,                                       // GPU skinning takes the part
        kRemember, kPutBack,                            // an older system's memory
        kOpCount
    };

    // Applies one event. Tracks in `under`/`vertex` what anyone but the owner
    // last put under the look.
    void Apply(World& w, Op op, std::string& under, std::string& vertex)
    {
        const auto foreign = [&](const std::string& name) {
            w.onPart = name;
            under = w.materials[name].shown["under"];
            vertex = w.materials[name].vertex;
        };
        switch (op)
        {
        case kPaint: w.look.paint = "t2"; break;
        case kRepaint: w.look.paint = "camo_green"; break;
        case kTeam: w.look.team = "t3"; break;
        case kNoTeam: w.look.team.clear(); break;
        case kDamage: w.look.values["surfaceDamage"] = { 0.5f, 0.0f, 0.0f, 0.0f }; break;
        case kRepair: w.look.values.erase("surfaceDamage"); break;
        case kDust: w.look.values["surfaceDust"] = { 0.3f, 0.0f, 0.0f, 0.0f }; break;
        case kClean: w.look.values.erase("surfaceDust"); break;
        case kLeave: w.look.paint.clear(); w.look.lights = "empty"; break;
        case kBoard: w.look.lights = "occupied"; break;
        case kGameOccupied: foreign("rt_occupied"); break;
        case kGameEmpty: foreign("rt_empty"); break;
        case kGameStock: foreign("avtank00"); break;
        case kGpuSkin:
            if (w.materials[w.onPart].vertex == "cpu")
            {
                // GPU skinning copies whatever is on the part, name included.
                const std::string twin = "OpenShim/GpuSkin/1/w4/" + w.onPart;
                Material copy = w.materials[w.onPart];
                copy.vertex = "gpu";
                w.materials[twin] = copy;
                foreign(twin);
            }
            break;
        case kRemember: w.remembered = w.onPart; break;
        case kPutBack:
            if (!w.remembered.empty() && w.Exists(w.remembered))
                foreign(w.remembered);
            break;
        default: break;
        }
    }

    std::string Describe(const std::vector<Op>& ops, size_t upTo)
    {
        static const char* const names[kOpCount] = {
            "paint", "team", "damage", "dust", "leave", "board", "repair", "clean", "no-team", "repaint",
            "game-occupied", "game-empty", "game-stock", "gpu-skin", "remember", "put-back" };
        std::string text;
        for (size_t i = 0; i <= upTo && i < ops.size(); ++i)
        {
            text += i ? ", " : "";
            text += names[ops[i]];
        }
        return text;
    }

    // Runs the events, settling after each. True when the part drew the
    // right look after every one.
    bool Run(const std::vector<Op>& ops, World& w)
    {
        std::string under = "avtank00";
        std::string vertex = "cpu";
        w.Settle();
        for (size_t i = 0; i < ops.size(); ++i)
        {
            Apply(w, ops[i], under, vertex);
            w.Settle();
            if (!w.ok || !w.Right(under, vertex))
            {
                Check(false, "wrong look after: " + Describe(ops, i) + " (shows " + w.onPart + ")");
                return false;
            }
        }
        return true;
    }

    // The issue's sentence: any order of paint, team change, damage, dust and
    // leaving the craft ends in the right look. Every order, with GPU
    // skinning arriving and an older system remembering and putting back at
    // every possible moment.
    void AnyOrder()
    {
        std::vector<Op> five = { kPaint, kTeam, kDamage, kDust, kLeave };
        std::sort(five.begin(), five.end());
        // Final look -> the material that showed it, across all plain orders.
        std::map<std::string, std::string> finals;
        int runs = 0;
        bool good = true;
        do
        {
            {
                World w;
                good = Run(five, w) && good;
                ++runs;
                const std::string state = StateKey(w.look, w.part.id);
                const auto seen = finals.emplace(state, w.onPart);
                if (seen.first->second != w.onPart)
                    good = Check(false, "same final state, different material: " + w.onPart) && good;
            }
            for (size_t skin = 0; skin <= five.size() && good; ++skin)
            {
                for (size_t keep = 0; keep <= five.size() && good; ++keep)
                {
                    for (size_t back = keep; back <= five.size() && good; ++back)
                    {
                        std::vector<Op> ops;
                        for (size_t i = 0; i <= five.size(); ++i)
                        {
                            if (i == skin)
                                ops.push_back(kGpuSkin);
                            if (i == keep)
                                ops.push_back(kRemember);
                            if (i == back)
                                ops.push_back(kPutBack);
                            if (i < five.size())
                                ops.push_back(five[i]);
                        }
                        World w;
                        good = Run(ops, w) && good;
                        ++runs;
                    }
                }
            }
        } while (good && std::next_permutation(five.begin(), five.end()));
        Check(good, "every order of the five, with GPU skinning and a put-back anywhere");
        Check(runs > 15000, "all orders ran");
    }

    // A long walk over every event, opposites and re-skins included.
    void LongWalk()
    {
        uint32_t seed = 0x1592u;
        const auto next = [&seed]() {
            seed = seed * 1664525u + 1013904223u;
            return seed >> 8;
        };
        bool good = true;
        for (int round = 0; round < 200 && good; ++round)
        {
            std::vector<Op> ops;
            for (int i = 0; i < 120; ++i)
                ops.push_back(static_cast<Op>(next() % kOpCount));
            World w;
            good = Run(ops, w) && good;
        }
        Check(good, "200 walks of 120 random events");
    }

    // The issue's first example, step by step.
    void DamageRemembersPaint()
    {
        World w;
        std::string under = "avtank00";
        std::string vertex = "cpu";
        const auto step = [&](Op op) {
            Apply(w, op, under, vertex);
            w.Settle();
        };
        step(kPaint);
        Check(w.onPart == "avtank00@ospaint_t2", "painted");
        step(kRemember);   // the damage system remembers the painted material
        step(kLeave);      // the player leaves: paint off, lights for an empty craft
        Check(w.onPart == "avtank00@ospaint_li.empty", "paint gone with the pilot");
        step(kPutBack);    // the damage system puts back what it remembered
        Check(w.onPart == "avtank00@ospaint_li.empty" && w.Right(under, vertex),
              "the old paint does not come back");
    }
}

int main()
{
    Names();
    PaintNamesUnchanged();
    Targets();
    Observing();
    AnyOrder();
    LongWalk();
    DamageRemembersPaint();
    return OpenShimTest::ExitCode();
}
