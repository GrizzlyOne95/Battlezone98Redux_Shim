#pragma once

#include "weapon_presentation.h"

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace BZROpenShim::WeaponPresentation::NativePolicy
{
    // Native ParameterDB lowercases ASCII and uses FNV-1a/32 separately for
    // section and key (two stack DWORDs), rather than a packed string token.
    constexpr uint32_t Hash(std::string_view value) noexcept
    {
        uint32_t result = 0x811c9dc5u;
        for (unsigned char c : value)
        {
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            result = (result ^ c) * 0x01000193u;
        }
        return result;
    }
    static_assert(Hash("WeaponClass") == 0xacda90abu);
    static_assert(Hash("GameObjectClass") == 0xd3dd9cecu);
    static_assert(Hash("BuildingClass") == 0x91e9360fu);

    // A native value is read by looking up to maxBytes ahead for its
    // terminator. This is how much of that look-ahead stays on the page the
    // value starts on; only the rest can run into memory that is not there
    // (#1603), so a value clear of its page end needs no further check.
    constexpr size_t ValueBytesOnOwnPage(uintptr_t address, size_t maxBytes) noexcept
    {
        constexpr uintptr_t kPage = 0x1000;
        const uintptr_t toPageEnd = kPage - (address & (kPage - 1));
        return toPageEnd < maxBytes ? static_cast<size_t>(toPageEnd) : maxBytes;
    }
    static_assert(ValueBytesOnOwnPage(0x1000, 128) == 128);
    static_assert(ValueBytesOnOwnPage(0x1F80, 128) == 128);
    static_assert(ValueBytesOnOwnPage(0x1F81, 128) == 127);
    static_assert(ValueBytesOnOwnPage(0x1FFF, 128) == 1);

    inline std::string_view Trim(std::string_view value) noexcept
    {
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
            value.remove_prefix(1);
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
            value.remove_suffix(1);
        return value;
    }

    // Preserve case, accept native quoted ODF strings, reject malformed quotes.
    inline std::optional<std::string_view> Name(std::string_view value) noexcept
    {
        value = Trim(value);
        if (!value.empty() && value.front() == '"')
        {
            if (value.size() < 2 || value.back() != '"') return std::nullopt;
            value.remove_prefix(1);
            value.remove_suffix(1);
        }
        for (unsigned char c : value)
            if (c < 0x20 || c > 0x7e || c == '"') return std::nullopt;
        return value;
    }

    // A malformed present duration must disable, never silently inherit.
    inline float Duration(std::string_view value) noexcept
    {
        value = Trim(value);
        if (!value.empty() && value.front() == '+') value.remove_prefix(1);
        if (value.empty()) return std::numeric_limits<float>::quiet_NaN();
        float parsed = 0;
        const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
        if (result.ec != std::errc{} || result.ptr != value.data() + value.size() ||
            !std::isfinite(parsed) || parsed <= 0)
            return std::numeric_limits<float>::quiet_NaN();
        return parsed;
    }

    struct MeshFlashFields
    {
        std::optional<std::string_view> mesh, material, duration, scale, endScale, offset, roll;
    };

    inline float Scalar(std::string_view text) noexcept
    {
        text = Trim(text);
        if (!text.empty() && text.front() == '+') text.remove_prefix(1);
        float value = 0;
        if (text.empty()) return std::numeric_limits<float>::quiet_NaN();
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && std::isfinite(value)
            ? value : std::numeric_limits<float>::quiet_NaN();
    }

    inline std::optional<WeaponConvergence::Vec3> Offset(std::string_view text) noexcept
    {
        const auto name = Name(text);
        if (!name) return std::nullopt;
        auto remaining = Trim(*name);
        float values[3]{};
        for (float& value : values)
        {
            remaining = Trim(remaining);
            if (!remaining.empty() && remaining.front() == '+') remaining.remove_prefix(1);
            if (remaining.empty()) return std::nullopt;
            const auto parsed = std::from_chars(remaining.data(), remaining.data() + remaining.size(), value);
            if (parsed.ec != std::errc{} || !std::isfinite(value) || std::fabs(value) > 20) return std::nullopt;
            if (parsed.ptr != remaining.data() + remaining.size() && *parsed.ptr != ' ' && *parsed.ptr != '\t') return std::nullopt;
            remaining.remove_prefix(static_cast<size_t>(parsed.ptr - remaining.data()));
        }
        if (!Trim(remaining).empty()) return std::nullopt;
        return WeaponConvergence::Vec3{values[0], values[1], values[2]};
    }

    struct MuzzleRenderFields
    {
        std::optional<std::string_view> effect, duration, offset;
    };

    inline MuzzleRenderConfig ResolveMuzzleRenderConfig(const MuzzleRenderConfig& parent,
        const MuzzleRenderFields& fields, const WeaponConvergence::Vec3& defaultOffset)
    {
        MuzzleRenderConfig result = parent.Valid() ? parent : MuzzleRenderConfig{};
        if (!parent.Valid()) result.offset = defaultOffset;
        if (fields.effect)
        {
            const auto name = Name(*fields.effect);
            if (!name || name->empty()) return {};
            result.effect = *name;
        }
        if (fields.duration) result.duration = Scalar(*fields.duration);
        if (fields.offset)
        {
            const auto offset = Offset(*fields.offset);
            if (!offset) return {};
            result.offset = *offset;
        }
        return result.Valid() ? result : MuzzleRenderConfig{};
    }

    // Per-craft, per-slot override of the weapon's flash placement. Replaces the
    // mesh offset; replaces the render offset only when it was defaulted from the
    // mesh offset (an explicit muzzleRenderOffset wins).
    inline void ApplyCraftFlashOffset(FlashConfig& flash, bool renderOffsetDefaulted,
        const WeaponConvergence::Vec3& offset) noexcept
    {
        if (flash.IsMesh()) flash.offset = offset;
        if (renderOffsetDefaulted && flash.muzzleRender.Valid()) flash.muzzleRender.offset = offset;
    }

    // Weapon presentation opt-in. Recoil needs a kick (weapon recoilKick, or the
    // craft's recoilKick<N> which overrides it); a vehicle's mesh flash and
    // muzzleRender layer need a craft flashOffset<N>. Persons have no fitted
    // craft section and keep the weapon's flashOffset.
    constexpr float kMaxRecoilKick = 4.0f;

    // Absent is the caller's job (nullopt). A present value outside 0..4 or
    // malformed is nullopt here and must be treated as absent after a WARN.
    inline std::optional<float> Kick(std::string_view text) noexcept
    {
        const float value = Scalar(text);
        if (!std::isfinite(value) || value < 0 || value > kMaxRecoilKick) return std::nullopt;
        return value;
    }

    inline float EffectiveKick(std::optional<float> craftOverride, float weaponKick) noexcept
    {
        const float kick = craftOverride ? *craftOverride : weaponKick;
        return std::isfinite(kick) && kick > 0 ? kick : 0.0f;
    }

    inline float ScaledRecoilDistance(float craftDistance, float kick) noexcept
    {
        return craftDistance * kick;
    }

    inline bool FlashAllowed(bool isPerson, bool hasCraftOffset) noexcept
    {
        return isPerson || hasCraftOffset;
    }

    // cockpitFlashOffset<N>: the player's cockpit model draws its gun away
    // from the hull hardpoint, so in cockpit view the flash uses this offset
    // instead of flashOffset<N>. View mode 1 is the cockpit view (the
    // CurrentViewMode global; EXU GetCameraView reads the same int). A missing
    // or unreadable view mode keeps the normal offset. It never enables a
    // flash on its own: FlashAllowed still gates on flashOffset<N>.
    constexpr int kCockpitViewMode = 1;

    inline bool UseCockpitFlashOffset(bool localPlayer, std::optional<int> viewMode,
        bool hasCockpitOffset) noexcept
    {
        return localPlayer && viewMode && *viewMode == kCockpitViewMode && hasCockpitOffset;
    }

    // Cockpit placement for a weapon flash, applied the way flashOffset<N> is:
    // replaces the mesh offset, and the render offset only when it defaulted
    // from the mesh offset (an explicit muzzleRenderOffset wins in both views).
    inline FlashOffsets CockpitFlashOffsets(const FlashConfig& weaponFlash, bool renderOffsetDefaulted,
        const WeaponConvergence::Vec3& offset) noexcept
    {
        FlashOffsets result{ weaponFlash.offset, weaponFlash.muzzleRender.offset };
        if (weaponFlash.IsMesh()) result.mesh = offset;
        if (renderOffsetDefaulted && weaponFlash.muzzleRender.Valid()) result.render = offset;
        return result;
    }

    // recoilCockpit<N>: "1"/"true" or "0"/"false"; anything else is nullopt
    // and the caller fails closed (no cockpit kick).
    inline std::optional<bool> CockpitFlag(std::string_view text) noexcept
    {
        const auto flag = Trim(text);
        if (flag == "1" || flag == "true") return true;
        if (flag == "0" || flag == "false") return false;
        return std::nullopt;
    }

    // Cockpit counterpart of a world recoil node. The native binder hides
    // every VDF band-1 bone (name[3] == '1') in the cockpit entity and shows
    // band 2. A cockpit that reuses the world mesh (CR avtank) draws its gun
    // through the band-2 twin of the same slot: AGR11BGA -> AGR21bga,
    // SCZ11BGB -> SCZ21BGB. Only name[3] changes; case is not preserved
    // between bands, so the match ignores ASCII case. Names that are not
    // band 1 have no twin.
    inline bool CockpitTwinMatches(std::string_view bone, const MeshId& worldNode) noexcept
    {
        size_t length = 0;
        while (length < worldNode.size() && worldNode[length]) ++length;
        if (length < 4 || worldNode[3] != '1' || bone.size() != length) return false;
        auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; };
        for (size_t i = 0; i < length; ++i)
        {
            const char expected = i == 3 ? '2' : worldNode[i];
            if (lower(bone[i]) != lower(expected)) return false;
        }
        return true;
    }

    // Signed slide along the node's own front axis; Visual() is
    // rest + front * displacement, so this recovers displacement.
    inline float RecoilDisplacement(const Matrix& rest, const Matrix& visual) noexcept
    {
        const double dx = visual.positionX - rest.positionX;
        const double dy = visual.positionY - rest.positionY;
        const double dz = visual.positionZ - rest.positionZ;
        const double length = double(visual.frontX) * visual.frontX + double(visual.frontY) * visual.frontY +
            double(visual.frontZ) * visual.frontZ;
        if (!(length > 1e-6)) return 0.0f;
        const double value = (dx * visual.frontX + dy * visual.frontY + dz * visual.frontZ) / length;
        return std::isfinite(value) ? static_cast<float>(value) : 0.0f;
    }

    struct BoneQuat { float w = 1, x = 0, y = 0, z = 0; }; // Ogre::Quaternion order
    struct BoneVec { float x = 0, y = 0, z = 0; };

    // Ogre bone local +Z expressed in the parent's space. BZ->Ogre mirrors X
    // only, so a node's BZ front axis stays the bone's +Z.
    inline BoneVec BoneForward(const BoneQuat& q) noexcept
    {
        return { 2 * (q.x * q.z + q.w * q.y), 2 * (q.y * q.z - q.w * q.x), 1 - 2 * (q.x * q.x + q.y * q.y) };
    }

    inline BoneVec CockpitRecoilPosition(const BoneVec& rest, const BoneQuat& orientation, float displacement) noexcept
    {
        const auto f = BoneForward(orientation);
        return { rest.x + f.x * displacement, rest.y + f.y * displacement, rest.z + f.z * displacement };
    }

    // baseName inheritance: stock ODFs such as player.odf name a model ODF
    // (avtank) via [GameObjectClass] baseName and carry no presentation keys.
    // Flat "section/key" (lower case) -> raw value; first occurrence wins.
    using OdfValues = std::unordered_map<std::string, std::string>;

    inline std::string LowerAscii(std::string_view text)
    {
        std::string result(text);
        for (char& c : result) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        return result;
    }

    // Strips // and ; comments outside double quotes, trims, ignores bad lines.
    inline OdfValues ParseOdfText(std::string_view text)
    {
        OdfValues values;
        std::string section;
        if (text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3); // UTF-8 BOM
        while (!text.empty())
        {
            const size_t eol = text.find('\n');
            std::string_view line = text.substr(0, eol);
            text = eol == std::string_view::npos ? std::string_view{} : text.substr(eol + 1);
            bool quoted = false;
            for (size_t i = 0; i < line.size(); ++i)
            {
                if (line[i] == '"') quoted = !quoted;
                else if (!quoted && (line[i] == ';' || (line[i] == '/' && i + 1 < line.size() && line[i + 1] == '/')))
                {
                    line = line.substr(0, i);
                    break;
                }
            }
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.remove_suffix(1);
            line = Trim(line);
            if (line.empty()) continue;
            if (line.front() == '[')
            {
                const size_t close = line.find(']');
                if (close != std::string_view::npos) section = LowerAscii(Trim(line.substr(1, close - 1)));
                continue;
            }
            const size_t equals = line.find('=');
            if (equals == std::string_view::npos || section.empty()) continue;
            const auto key = Trim(line.substr(0, equals));
            if (key.empty()) continue;
            values.try_emplace(section + "/" + LowerAscii(key), Trim(line.substr(equals + 1)));
        }
        return values;
    }

    inline const std::string* OdfValue(const OdfValues& values, std::string_view section, std::string_view key)
    {
        const auto found = values.find(LowerAscii(section) + "/" + LowerAscii(key));
        return found == values.end() ? nullptr : &found->second;
    }

    // Craft presentation keys live in [CraftClass] on vehicles and [PersonClass]
    // on pilots; prefer [CraftClass] when both sections exist.
    inline const std::string* OdfCraftOrPersonValue(const OdfValues& values, std::string_view key)
    {
        if (const auto* craft = OdfValue(values, "CraftClass", key)) return craft;
        return OdfValue(values, "PersonClass", key);
    }

    struct StockPersonAnimationProfile
    {
        float playbackRate;
        float completionLimit;
        bool holdAtEnd;
    };

    inline std::optional<StockPersonAnimationProfile> HardcodedPersonAnimationProfile(std::string_view clip) noexcept
    {
        constexpr std::string_view sniper = "fireRecoilSniper";
        if (clip.size() != sniper.size()) return std::nullopt;
        for (size_t i = 0; i < clip.size(); ++i)
        {
            char c = clip[i];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
            char expected = sniper[i];
            if (expected >= 'A' && expected <= 'Z') expected = static_cast<char>(expected + ('a' - 'A'));
            if (c != expected) return std::nullopt;
        }
        // Pilot animation ID 3 uses a 0.5 channel scale and a compiled 0.967
        // animation-time completion limit, independent of Ogre resource length.
        return StockPersonAnimationProfile{ 0.5f, 0.967f, true };
    }

    // Activation succeeds when either the world entity or the requested
    // cockpit/first-person entity accepts the clip (supports FP-only pilot
    // clips). Restoration must succeed on every target that could have been
    // driven so a failed restore is retried.
    inline bool AnimationApplySucceeded(bool active, bool hasCockpit, bool worldOk, bool cockpitOk) noexcept
    {
        if (active) return worldOk || (hasCockpit && cockpitOk);
        return worldOk && (!hasCockpit || cockpitOk);
    }

    constexpr size_t kCraftSlots = 5;
    constexpr std::array<std::string_view, 26> kCraftSlotKeys = {"kickMotion", "kickSpeed", "recoilDistance", "recoilReturn",
        "recoilPlaybackRate", "recoilName", "flashOffset", "recoilKick", "recoilAnimation", "recoilCockpit",
        "recoilSpin", "recoilHold", "casingOffset", "casingDirection", "cockpitFlashOffset",
        "emptyAnimation", "reloadAnimation", "drawAnimation",
        "recoilSound", "reloadSound", "drawSound",
        "weaponMaxAmmo", "weaponAmmoCost", "weaponReloadTime", "weaponAmmoRegen", "weaponReloadMode"};

    // Slots that inherit the base ODF's keys: the loading ODF has no
    // presentation key for the slot and both name the same weaponHardN.
    // ownHard[N-1] is the loading ODF's weaponHardN ("" when absent).
    inline unsigned InheritedCraftSlots(unsigned ownMask, const std::array<std::string, kCraftSlots>& ownHard,
        const OdfValues& base)
    {
        unsigned mask = 0;
        for (size_t slot = 1; slot <= kCraftSlots; ++slot)
        {
            if (ownMask & (1u << (slot - 1))) continue;
            const auto* baseHard = OdfValue(base, "GameObjectClass", "weaponHard" + std::to_string(slot));
            const auto own = Name(ownHard[slot - 1]);
            const auto theirs = baseHard ? Name(*baseHard) : std::nullopt;
            if (own && theirs && !own->empty() && LowerAscii(*own) == LowerAscii(*theirs)) mask |= 1u << (slot - 1);
        }
        return mask;
    }

    // Base ODF to follow, or empty when absent, malformed or the ODF itself
    // (name is the 8-byte packed class name, so longer bases never match it).
    inline std::string BaseOdfName(std::string_view baseName, std::string_view ownName)
    {
        const auto base = Name(baseName);
        if (!base || base->empty()) return {};
        if (base->size() <= 8 && LowerAscii(*base) == LowerAscii(ownName)) return {};
        return std::string(*base);
    }

    // Removes the mesh flash and muzzleRender layer; legacy flashName is untouched.
    inline void StripMeshAndRenderFlash(FlashConfig& flash) noexcept
    {
        flash.mesh.clear();
        flash.material.clear();
        flash.muzzleRender = {};
    }

    // No filesystem lookups: names are engine resource names, preserving case.
    // Explicitly empty/invalid mesh disables the flash, including inheritance.
    inline FlashConfig ResolveMeshFlashConfig(const FlashConfig& parent, const MeshFlashFields& fields)
    {
        FlashConfig result = parent.IsMesh() ? parent : FlashConfig{};
        result.effect.clear();
        if (!parent.IsMesh()) result.duration = 0.08f;
        if (fields.mesh)
        {
            auto name = Name(*fields.mesh);
            if (!name || name->empty()) return {};
            result.mesh = *name;
        }
        if (fields.material)
        {
            auto name = Name(*fields.material);
            if (!name) return {};
            result.material = *name;
        }
        if (fields.duration) result.duration = Scalar(*fields.duration);
        if (fields.scale) result.startScale = result.finishScale = Scalar(*fields.scale);
        if (fields.endScale) result.finishScale = Scalar(*fields.endScale);
        if (fields.roll) result.rollDegrees = Scalar(*fields.roll);
        if (fields.offset)
        {
            const auto offset = Offset(*fields.offset);
            if (!offset) return {};
            result.offset = *offset;
        }
        return result.IsMesh() && result.Valid() ? result : FlashConfig{};
    }
}
