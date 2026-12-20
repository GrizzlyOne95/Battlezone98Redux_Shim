#pragma once
// Pure policy of the craft material owner (issue #1592,
// Docs/CRAFT_MATERIAL_OWNER.md). No Ogre or engine access; host tested
// (tests/craft_material_owner_policy_tests.cpp).
//
// One owner per craft part. The owner holds a small state (the Look) and the
// name of the material under it (the root). The material the part shows is a
// function of those two only:
//
//   empty look      -> the root itself
//   any other look  -> <root>@ospaint_<state key>, a copy of a material with
//                      the part's vertex stage on which every layer of the
//                      look is written, set or not
//
// Changing a look means changing the state and asking again. Nothing puts a
// remembered material back, so the order in which looks come and go cannot
// leave an old one behind.
#include <array>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>

namespace BZROpenShim::CraftMaterials
{
    // Marks every material the owner makes: <root>@ospaint_<state key>. The
    // tag is the one player paint has used since 1.0.0.96, and a look that is
    // only a paint keeps the 1.0.0.96 name (<root>@ospaint_<paint key>), so a
    // Campaign Reimagined that knows that name keeps working.
    inline constexpr std::string_view kTag = "@ospaint_";

    // State key of a copy with every layer written off. Used when the look is
    // empty and the root is no longer in the MaterialManager.
    inline constexpr std::string_view kNeutralKey = "off";

    using Value = std::array<float, 4>;

    // What a craft part should look like on top of its own material.
    struct Look
    {
        // The pilot's own paint (a SpPlayerPaint variant key). Wins over team.
        std::string paint;
        // Team colour, shown when the pilot has no paint of their own.
        std::string team;
        // Craft lights profile (empty, occupied, a team glow).
        std::string lights;
        // Values of this part alone (damage, dust, snow), by shader constant.
        // Which values are set decides nothing about the material's name:
        // the numbers are written on the part's own copy in place.
        std::map<std::string, Value> values;

        bool Empty() const
        {
            return paint.empty() && team.empty() && lights.empty() && values.empty();
        }

        // Parts with the same look share one material unless a value of the
        // part's own is set.
        bool PerPart() const { return !values.empty(); }
    };

    // A layer key from a script or the ini: 1 to 32 of [a-z0-9_-], and not
    // the neutral key. Keeps '.' and '~' free for the state key's own use.
    inline bool IsLayerKey(std::string_view key)
    {
        if (key.empty() || key.size() > 32 || key == kNeutralKey)
            return false;
        for (const char c : key)
        {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
            if (!ok)
                return false;
        }
        return true;
    }

    // The owner made this material, or it is someone's copy of one the owner
    // made (GPU skinning's skinned twin keeps the name it copied).
    inline bool Made(std::string_view name)
    {
        return name.find(kTag) != std::string_view::npos;
    }

    // The name without the owner's tag and state key.
    inline std::string_view RootOf(std::string_view name)
    {
        const size_t at = name.find(kTag);
        return at == std::string_view::npos ? name : name.substr(0, at);
    }

    // The state key of an owner-made name, "" for any other name.
    inline std::string_view KeyOf(std::string_view name)
    {
        const size_t at = name.find(kTag);
        return at == std::string_view::npos ? std::string_view{} : name.substr(at + kTag.size());
    }

    // The look's name part. Segments in a fixed order, joined by '~':
    //   <paint>          the pilot's own paint (the 1.0.0.96 name)
    //   tm.<team>        team colour, only when no own paint hides it
    //   li.<lights>      craft lights
    //   pp.<part id>     the part has values of its own
    // "" for an empty look. Two looks that draw the same give the same key.
    inline std::string StateKey(const Look& look, uint32_t partId)
    {
        std::string key;
        const auto add = [&key](std::string_view prefix, std::string_view text) {
            if (!key.empty())
                key += '~';
            key += prefix;
            key += text;
        };
        if (!look.paint.empty())
            add("", look.paint);
        else if (!look.team.empty())
            add("tm.", look.team);
        if (!look.lights.empty())
            add("li.", look.lights);
        if (look.PerPart())
        {
            char id[16];
            std::snprintf(id, sizeof(id), "%x", static_cast<unsigned>(partId));
            add("pp.", id);
        }
        return key;
    }

    // True when a state key has a lights segment: a copy made from a
    // material with that key carries the lights and has to have them written
    // back when the new look has none.
    inline bool KeyHasLights(std::string_view key)
    {
        while (!key.empty())
        {
            const size_t end = key.find('~');
            const std::string_view segment = key.substr(0, end);
            if (segment.substr(0, 3) == "li.")
                return true;
            if (end == std::string_view::npos)
                break;
            key.remove_prefix(end + 1);
        }
        return false;
    }

    // True when a state key has a paint or team colour segment.
    inline bool KeyHasPaint(std::string_view key)
    {
        const std::string_view first = key.substr(0, key.find('~'));
        if (first.empty() || first == kNeutralKey)
            return false;
        return first.find('.') == std::string_view::npos || first.substr(0, 3) == "tm.";
    }

    // What the owner knows about one part (one SubEntity of one craft).
    struct Part
    {
        // Unique per part for the mission; names the part's own copy.
        uint32_t id = 0;
        // The material under the look: the last name seen on the part that is
        // not one of the owner's.
        std::string root;
        // A material that exists and has the part's vertex stage, to copy
        // from: the root, or a copy someone made of one of the owner's.
        std::string source;
        // What the owner last put on the part ("" = nothing yet).
        std::string applied;
    };

    // The part shows `current` now. Decides what is under the look.
    inline void Observe(Part& part, std::string_view current)
    {
        if (current.empty() || current == part.applied)
            return;
        if (!Made(current))
        {
            // The game, GPU skinning or a mod gave the part a material: the
            // look now goes on top of that one.
            part.root = current;
            part.source = current;
            return;
        }
        const std::string_view root = RootOf(current);
        if (root != part.root)
        {
            // A copy of one of the owner's under another name (GPU skinning's
            // twin). It has the vertex stage the part needs now: copy from it.
            part.root = root;
            part.source = current;
        }
        // Else an older material of the owner's on the same root: something
        // that remembered it put it back. The root and the source stand, and
        // the state decides again.
    }

    struct Target
    {
        std::string material;
        // Owner-made: copy it from Part::source and write the look when the
        // MaterialManager does not have it yet.
        bool build = false;
    };

    // The material the part must show for `look`. With an empty look that is
    // the root; when the root is gone, `rootExists` false gives the neutral
    // copy instead.
    inline Target TargetFor(const Part& part, const Look& look, bool rootExists)
    {
        if (look.Empty())
        {
            if (rootExists)
                return { part.root, false };
            return { part.root + std::string(kTag) + std::string(kNeutralKey), true };
        }
        return { part.root + std::string(kTag) + StateKey(look, part.id), true };
    }

    struct Step
    {
        // False: the part already shows the right material.
        bool assign = false;
        std::string material;
        bool build = false;
        // To copy from when `material` has to be made.
        std::string source;
    };

    // One part, one frame: what to do so that the part shows `look`.
    // `exists(name)` asks the MaterialManager. Call Applied() once the
    // material is on the part; on a failure leave the part as it is.
    template <class Exists>
    Step Reconcile(Part& part, std::string_view current, const Look& look, Exists&& exists)
    {
        Observe(part, current);
        Step step;
        if (part.root.empty())
            return step;
        // A root that is on the part exists; the MaterialManager is asked
        // only when the part would be given the root back.
        const bool rootExists = !look.Empty() || current == part.root || exists(part.root);
        const Target target = TargetFor(part, look, rootExists);
        step.material = target.material;
        step.build = target.build;
        step.source = part.source;
        step.assign = current != target.material;
        if (!step.assign)
            part.applied = target.material;
        return step;
    }

    inline void Applied(Part& part, std::string_view material)
    {
        part.applied = material;
    }
}
