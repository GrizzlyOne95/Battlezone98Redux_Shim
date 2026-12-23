#pragma once
// rts_commands_policy.h
// Pure rules for the RTS command extras ([Gameplay] RtsRemoteTarget,
// RtsSmartCommandMenu, RtsSmartRepairReload, RtsAreaSelect, RtsHold,
// RtsIdleUnitAlert, RtsAmmoAlert, RtsScrapFullAlert, RtsFollowCamera, RtsQuickCommands): the mixed-selection command-menu merge, which selected
// units an order is sent to, unit families, target cycles, the area-select
// radius filter, idle units (definition, cycling, alert policy), the
// ammo-out and scrap-full alert policies and the
// rebindable keys. No Windows or engine calls, so
// tests/rts_commands_policy_tests.cpp runs them directly. The engine side is
// src/patches/rts_commands.cpp; behaviour and evidence: Docs/RTS_COMMANDS.md.

#include "lcbench_safety_policy.h"
#include "quicksave_key_policy.h"
#include "rts_placement_policy.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace BZROpenShim
{
    namespace RtsCommandsPolicy
    {
        // ---- the ModeList (GameObject +0x1A4, FUN_0049f430) ------------------

        // 11 mode ids, then the enabled mask (bit = slot, FUN_0049f230) and
        // the active slot (FUN_0049f270 lines 9-20; ControlPanel::Render
        // copies 0xD dwords, FUN_004a08e0 lines 796-801).
        constexpr int kModeSlots = 11;
        struct ModeList
        {
            int32_t modes[kModeSlots] = {};
            uint32_t enabled = 0;
            int32_t active = -1;
        };
        static_assert(sizeof(ModeList) == 0x34, "ModeList is 0xD dwords");

        // Mode ids (the names table at 0x008E7B00, stride 8).
        constexpr int kModeNone = 0;
        constexpr int kModeGoTo = 1;
        constexpr int kModeFollowMe = 2;
        constexpr int kModeGetRepair = 5;
        constexpr int kModeGetReload = 6;
        constexpr int kModeHunt = 13;
        constexpr int kModeAttack = 14;
        constexpr int kModeFollowClose = 16;
        constexpr int kModeDefend = 17;
        // Command ids (the names table at 0x008E7A18): CMD_DEFEND.
        constexpr int kCmdDefend = 0xF;

        // ControlPanel selectList: 91 handles (+0x1C up to selectNum at +0x188).
        constexpr int kSelectCapacity = 0x16C / 4;

        inline bool SlotEnabled(const ModeList& list, int slot)
        {
            return slot >= 0 && slot < kModeSlots && ((list.enabled >> slot) & 1u) != 0;
        }

        // ModeList::GetMode (FUN_0046faf0): the mode in `slot`, 0 off the end.
        inline int ModeAt(const ModeList& list, int slot)
        {
            return slot >= 0 && slot < kModeSlots ? list.modes[slot] : kModeNone;
        }

        // The menu entries the merge keeps for a mixed selection, each sent
        // only to the units that hold it (Follow Close is the Formation
        // order). Mode ids, not slots: the walker/APC/howitzer lists hold 0 or
        // another mode where a wingman holds Hunt, Follow Close and Defend.
        enum SmartSet : unsigned
        {
            kSmartCommandMenu = 1u << 0, // Hunt, Follow Close, Defend
            kSmartRepairReload = 1u << 1, // Get Repair, Get Reload
        };

        inline bool IsSmartMode(int mode, unsigned smart)
        {
            switch (mode)
            {
            case kModeHunt:
            case kModeFollowClose:
            case kModeDefend:
                return (smart & kSmartCommandMenu) != 0;
            case kModeGetRepair:
            case kModeGetReload:
                return (smart & kSmartRepairReload) != 0;
            default:
                return false;
            }
        }

        // The stock rule, ModeList::Intersect (FUN_0049f270): a slot keeps its
        // mode only when both lists hold the same id, the enabled masks are
        // ANDed, and the active slot survives only when both agree and it
        // still names a mode.
        inline void StockIntersect(ModeList& merged, const ModeList& other)
        {
            for (int i = 0; i < kModeSlots; ++i)
            {
                if (merged.modes[i] != other.modes[i])
                    merged.modes[i] = kModeNone;
            }
            merged.enabled &= other.enabled;
            if (!(merged.active == other.active && ModeAt(merged, merged.active) != kModeNone))
                merged.active = -1;
        }

        // The smart rule. For a smart mode (see IsSmartMode):
        //   * both lists hold it in the slot: it stays, enabled when either
        //     unit has it enabled (Get Repair shows when any unit needs it);
        //   * only one list holds it there and the other holds a non-smart
        //     mode or nothing: the smart mode wins, with its own enabled bit.
        // Every other slot follows the stock rule, as does the active slot.
        // With `smart` 0 this is StockIntersect.
        inline void SmartIntersect(ModeList& merged, const ModeList& other, unsigned smart)
        {
            const ModeList before = merged;
            StockIntersect(merged, other);
            if (smart == 0)
                return;
            for (int i = 0; i < kModeSlots; ++i)
            {
                const int a = before.modes[i];
                const int b = other.modes[i];
                const bool sa = IsSmartMode(a, smart);
                const bool sb = IsSmartMode(b, smart);
                const uint32_t bit = 1u << i;
                const bool ea = (before.enabled & bit) != 0;
                const bool eb = (other.enabled & bit) != 0;
                bool keep = false;
                int mode = kModeNone;
                bool on = false;
                if (a == b && sa)
                {
                    keep = true;
                    mode = a;
                    on = ea || eb;
                }
                else if (sa && !sb)
                {
                    keep = true;
                    mode = a;
                    on = ea;
                }
                else if (sb && !sa)
                {
                    keep = true;
                    mode = b;
                    on = eb;
                }
                if (!keep)
                    continue;
                merged.modes[i] = mode;
                merged.enabled = on ? (merged.enabled | bit) : (merged.enabled & ~bit);
            }
            merged.active = (before.active == other.active && ModeAt(merged, before.active) != kModeNone)
                                ? before.active
                                : -1;
        }

        // Folds every selected unit's list the way ControlPanel::Render does
        // (copy the first, intersect the rest; FUN_004a08e0 lines 796-809).
        inline ModeList MergeSelection(const ModeList* lists, int count, unsigned smart)
        {
            ModeList merged;
            if (!lists || count <= 0)
                return merged;
            merged = lists[0];
            for (int i = 1; i < count; ++i)
                SmartIntersect(merged, lists[i], smart);
            return merged;
        }

        // True when the unit's own menu holds `mode` in an enabled slot.
        inline bool UnitTakesMode(const ModeList& unit, int mode)
        {
            if (mode == kModeNone)
                return false;
            for (int i = 0; i < kModeSlots; ++i)
            {
                if (unit.modes[i] == mode && SlotEnabled(unit, i))
                    return true;
            }
            return false;
        }

        // The menu sends `mode` to this unit. Stock sends every mode to every
        // commandable selected unit (FUN_004a7140); a smart mode goes only to
        // units whose own menu offers it, so the others keep their orders.
        inline bool SendModeToUnit(int mode, const ModeList& unit, unsigned smart)
        {
            return !IsSmartMode(mode, smart) || UnitTakesMode(unit, mode);
        }

        // ---- unit families (area select) -------------------------------------

        enum class Family
        {
            None,
            Combat, // Wingman, APC, Walker
            TurretTank,
            Howitzer,
            Minelayer,
            Scavenger,
            Tug,
            ConstructionRig,
            Person, // soldiers and pilots on foot; only while RtsPersonOrders is active
        };

        // From the object's most-derived MSVC RTTI type name (".?AVWingman@@").
        // Howitzer derives from TurretTank and every other class here from
        // HoverCraft (Walker from Craft), so only the exact name is used.
        inline Family ClassifyFamily(const char* rttiName)
        {
            if (!rttiName)
                return Family::None;
            struct Entry
            {
                const char* name;
                Family family;
            };
            static const Entry kEntries[] = {
                { ".?AVWingman@@", Family::Combat },     { ".?AVAPC@@", Family::Combat },
                { ".?AVWalker@@", Family::Combat },      { ".?AVTurretTank@@", Family::TurretTank },
                { ".?AVHowitzer@@", Family::Howitzer },  { ".?AVMinelayer@@", Family::Minelayer },
                { ".?AVScavenger@@", Family::Scavenger }, { ".?AVTug@@", Family::Tug },
                { ".?AVConstructionRig@@", Family::ConstructionRig },
            };
            for (const Entry& entry : kEntries)
            {
                if (std::strcmp(rttiName, entry.name) == 0)
                    return entry.family;
            }
            return Family::None;
        }

        // Combat units take Hold (they have a Defend entry; Wingman
        // UpdateModeList 0x00613630 slot 9). Turret tanks and howitzers hold
        // too when their menu offers Defend; the engine side checks the menu.
        inline const char* FamilyName(Family family)
        {
            switch (family)
            {
            case Family::Combat: return "combat";
            case Family::TurretTank: return "turret tank";
            case Family::Howitzer: return "howitzer";
            case Family::Minelayer: return "minelayer";
            case Family::Scavenger: return "scavenger";
            case Family::Tug: return "tug";
            case Family::ConstructionRig: return "construction rig";
            case Family::Person: return "person";
            default: return "none";
            }
        }

        // A base structure for the building cycle: anything that derives from
        // Building, plus the deployed producers (Recycler, Factory, Armory
        // derive from Producer/HoverCraft, not Building). The Construction
        // Rig is a vehicle and is left out.
        inline bool IsBaseStructure(bool derivesFromBuilding, const char* rttiName)
        {
            if (derivesFromBuilding)
                return true;
            if (!rttiName)
                return false;
            return std::strcmp(rttiName, ".?AVRecycler@@") == 0 || std::strcmp(rttiName, ".?AVFactory@@") == 0 ||
                   std::strcmp(rttiName, ".?AVArmory@@") == 0;
        }

        // ---- target cycles ----------------------------------------------------

        // The handle's sequence number (GameObject::GetHandle 0x00462380:
        // ([+0x160] << 20) | ([+0x15C] & 0xFFFFF)). Larger is newer
        // (UNVERIFIED that the counter only grows; see the doc).
        inline uint32_t HandleSequence(uint32_t handle)
        {
            return handle & 0xFFFFFu;
        }

        // Sorts handles newest first (insertion sort; n is small).
        inline void SortNewestFirst(uint32_t* handles, int count)
        {
            for (int i = 1; i < count; ++i)
            {
                const uint32_t h = handles[i];
                int j = i - 1;
                while (j >= 0 && HandleSequence(handles[j]) < HandleSequence(h))
                {
                    handles[j + 1] = handles[j];
                    --j;
                }
                handles[j + 1] = h;
            }
        }

        // The next entry after `current` in `list` (wrapping), or the first
        // when `current` is not in it. 0 for an empty list.
        inline uint32_t NextInCycle(const uint32_t* list, int count, uint32_t current)
        {
            if (!list || count <= 0)
                return 0;
            for (int i = 0; i < count; ++i)
            {
                if (list[i] == current && current != 0)
                    return list[(i + 1) % count];
            }
            return list[0];
        }

        // ---- Follow camera (satellite view) ---------------------------------

        // [Gameplay] RtsFollowCamera (default OFF): Shift+C (RtsFollowCameraKey)
        // in the satellite view keeps the view centred on one of the player's
        // units. What a press does, by handle (0 = none):
        //   * a first own selected unit other than the one followed: follow it;
        //   * else, while following: stop (a second press on the same unit);
        //   * else: follow the player's own vehicle (`user`, may be 0).
        inline uint32_t FollowKeyTarget(uint32_t firstOwnSelected, uint32_t user, uint32_t following)
        {
            if (firstOwnSelected != 0 && firstOwnSelected != following)
                return firstOwnSelected;
            if (following != 0)
                return 0;
            return user;
        }

        // Per tick while a unit is followed. Stop ends the follow for good (the
        // option went off, the player left the satellite view, or the unit is
        // gone); Hold keeps it but moves nothing this tick (pause menu, a
        // shell screen, the editor); Recenter keeps following.
        enum class FollowTick
        {
            Recenter,
            Hold,
            StopDisabled,
            StopLeftSatellite,
            StopTargetGone,
        };

        inline FollowTick ClassifyFollowTick(bool active, bool satelliteView, bool worldInteractive, bool targetLive)
        {
            if (!active)
                return FollowTick::StopDisabled;
            if (!satelliteView)
                return FollowTick::StopLeftSatellite;
            if (!targetLive)
                return FollowTick::StopTargetGone;
            if (!worldInteractive)
                return FollowTick::Hold;
            return FollowTick::Recenter;
        }

        inline const char* FollowTickName(FollowTick tick)
        {
            switch (tick)
            {
            case FollowTick::Recenter: return "recenter";
            case FollowTick::Hold: return "hold";
            case FollowTick::StopDisabled: return "option off";
            case FollowTick::StopLeftSatellite: return "left satellite";
            case FollowTick::StopTargetGone: return "unit gone";
            default: return "?";
            }
        }

        // ---- area select ------------------------------------------------------

        constexpr float kAreaRadius = 100.0f;
        constexpr float kAreaRadiusWide = 200.0f;

        // Horizontal distance (x, z; y is up), squared.
        inline float HorizontalDistanceSq(const float a[3], const float b[3])
        {
            const float dx = a[0] - b[0];
            const float dz = a[2] - b[2];
            return dx * dx + dz * dz;
        }

        inline bool WithinRadius(const float centre[3], const float pos[3], float radius)
        {
            return radius > 0.0f && HorizontalDistanceSq(centre, pos) <= radius * radius;
        }

        struct AreaCandidate
        {
            uint32_t handle = 0;
            Family family = Family::None;
            float pos[3] = {};
            bool ownCommandable = false; // the player's team and CanCommand
        };

        // Handles to add to the selection: own commandable units of `family`
        // within `radius` of `centre`, not already selected, nearest first,
        // never past kSelectCapacity (SelectAdd 0x004A6C70 checks neither
        // duplicates nor room). Returns how many were written to `out`.
        inline int PlanAreaAdd(const uint32_t* selected, int selectedCount, const AreaCandidate* candidates,
                               int candidateCount, Family family, const float centre[3], float radius,
                               uint32_t* out, int outCapacity)
        {
            if (family == Family::None || !candidates || !out || outCapacity <= 0 || selectedCount < 0)
                return 0;
            int room = kSelectCapacity - selectedCount;
            if (room > outCapacity)
                room = outCapacity;
            if (room <= 0)
                return 0;
            int n = 0;
            float dist[kSelectCapacity] = {};
            for (int c = 0; c < candidateCount; ++c)
            {
                const AreaCandidate& cand = candidates[c];
                if (!cand.ownCommandable || cand.family != family || cand.handle == 0 ||
                    !WithinRadius(centre, cand.pos, radius))
                    continue;
                bool already = false;
                for (int s = 0; s < selectedCount && !already; ++s)
                    already = selected && selected[s] == cand.handle;
                for (int s = 0; s < n && !already; ++s)
                    already = out[s] == cand.handle;
                if (already)
                    continue;
                const float d = HorizontalDistanceSq(centre, cand.pos);
                // Keep the `room` nearest: insert sorted, drop the farthest.
                int at = n;
                while (at > 0 && dist[at - 1] > d)
                    --at;
                if (at >= room)
                    continue;
                const int last = n < room ? n : room - 1;
                for (int k = last; k > at; --k)
                {
                    out[k] = out[k - 1];
                    dist[k] = dist[k - 1];
                }
                out[at] = cand.handle;
                dist[at] = d;
                if (n < room)
                    ++n;
            }
            return n;
        }

        // ---- idle units ---------------------------------------------------------

        // A unit is idle when neither its current command record (+0xA8) nor
        // its pending one (+0xC8) holds an order: `what` (record +0x04) is 0
        // (none) or 2 (CMD_STOP, RtsPlacement::kCmdStop). The offsets are the
        // waypoint-line ones (RtsPlacement::kCurrentRecordOffset,
        // kPendingRecordOffset, kRecordWhatOffset).
        constexpr int kCmdNone = 0;
        // CMD_SELECT (1) counts as idle: selecting a unit writes it to the
        // pending record until the next AI tick clears it (1.5 decomp,
        // 00495538_GameObject_GetWhat.c lines 19-21).
        inline bool IsIdleWhat(int what)
        {
            return what == kCmdNone || what == 1 || what == RtsPlacement::kCmdStop;
        }

        inline bool IsIdle(int currentWhat, int pendingWhat)
        {
            return IsIdleWhat(currentWhat) && IsIdleWhat(pendingWhat);
        }

        // Families the idle key and alert track: every known unit family, so
        // never a building.
        inline bool IdleTracksFamily(Family family)
        {
            return family != Family::None;
        }

        // The idle alert skips persons: a soldier or pilot on foot stands
        // idle most of the time, so it would ping on every stop.
        inline bool IdleAlertTracksFamily(Family family)
        {
            return IdleTracksFamily(family) && family != Family::Person;
        }

        // A scavenger gathers scrap on its own while both command records read
        // 0 (live, 2026-11-17), so its AI process decides. ScavengerProcess
        // (ScavengerFriend / ScavengerEnemy) curState 4 is RECYCLE. Its
        // RecycleTask states 0 (new) and 1 (searching) last one tick, and a
        // working scavenger passes through 1 after every pickup, so they count
        // as busy with 2 (to scrap), 3 (to drop-off) and 4 (repair). 5 (wait),
        // 6 (done), 7 (stuck) and every other process state (WAIT 1 when no
        // scrap is left) are idle.
        // (Battlezone_Source\BZ1\research\SCAVENGER_RETARGET_RE_20261117.md
        // sections 1 and 5; ScavengerProcess_DoState.c, RecycleTask_GetState.c.)
        constexpr int kScavProcessRecycle = 4;
        inline bool ScavengerGathering(int processState, bool recycleTask, int recycleState)
        {
            return processState == kScavProcessRecycle && recycleTask && recycleState >= 0 && recycleState <= 4;
        }

        // Ascending handle order: stable whatever order the object list has.
        inline void SortHandlesAscending(uint32_t* handles, int count)
        {
            for (int i = 1; i < count; ++i)
            {
                const uint32_t h = handles[i];
                int j = i - 1;
                while (j >= 0 && handles[j] > h)
                {
                    handles[j + 1] = handles[j];
                    --j;
                }
                handles[j + 1] = h;
            }
        }

        // The index to pick after `last` in an ascending list: the next one,
        // wrapping; 0 when `last` is 0 or no longer in the list; -1 when the
        // list is empty.
        inline int NextIdleIndex(const uint32_t* sorted, int count, uint32_t last)
        {
            if (!sorted || count <= 0)
                return -1;
            if (last == 0)
                return 0;
            for (int i = 0; i < count; ++i)
            {
                if (sorted[i] == last)
                    return (i + 1) % count;
            }
            return 0;
        }

        // What one key press selects: the one handle after `last` (cycling),
        // or with Shift every idle unit, never past `capacity` (and never
        // past kSelectCapacity). Returns how many were written to `out`.
        inline int PlanIdleSelect(const uint32_t* sorted, int count, uint32_t last, bool all, uint32_t* out,
                                  int capacity)
        {
            if (!sorted || !out || count <= 0 || capacity <= 0)
                return 0;
            if (all)
            {
                int limit = capacity < kSelectCapacity ? capacity : kSelectCapacity;
                if (limit > count)
                    limit = count;
                for (int i = 0; i < limit; ++i)
                    out[i] = sorted[i];
                return limit;
            }
            out[0] = sorted[NextIdleIndex(sorted, count, last)];
            return 1;
        }

        // [Gameplay] RtsIdleUnitAlert: one short sound when an own unit goes
        // from busy to idle. At most one alert per kIdleAlertIntervalMs
        // overall, and none for a unit's first observed state (it spawned or
        // was built idle, or the option was just turned on).
        constexpr int kIdleTrackCapacity = 512;
        constexpr unsigned long long kIdleAlertIntervalMs = 5000;

        struct IdleObservation
        {
            bool first = false;   // the unit was seen for the first time
            bool changed = false; // an existing unit's idle state flipped
            bool idle = false;    // the state now
            bool alert = false;   // a busy->idle flip that is not rate-limited
        };

        class IdleTracker
        {
        public:
            void Clear()
            {
                count_ = 0;
                alerted_ = false;
                lastAlertMs_ = 0;
            }

            // Each scan: BeginPass, Observe every eligible unit, EndPass.
            // EndPass drops the units that were not observed (gone, dead,
            // or no longer eligible).
            void BeginPass()
            {
                for (int i = 0; i < count_; ++i)
                    entries_[i].seen = false;
            }

            IdleObservation Observe(uint32_t handle, bool idle, unsigned long long nowMs)
            {
                IdleObservation result;
                result.idle = idle;
                for (int i = 0; i < count_; ++i)
                {
                    Entry& e = entries_[i];
                    if (e.handle != handle)
                        continue;
                    e.seen = true;
                    if (e.idle != idle)
                    {
                        result.changed = true;
                        if (idle && (!alerted_ || nowMs - lastAlertMs_ >= kIdleAlertIntervalMs))
                        {
                            result.alert = true;
                            alerted_ = true;
                            lastAlertMs_ = nowMs;
                        }
                        e.idle = idle;
                    }
                    return result;
                }
                if (count_ < kIdleTrackCapacity)
                {
                    entries_[count_].handle = handle;
                    entries_[count_].idle = idle;
                    entries_[count_].seen = true;
                    ++count_;
                    result.first = true;
                }
                return result;
            }

            void EndPass()
            {
                int kept = 0;
                for (int i = 0; i < count_; ++i)
                {
                    if (entries_[i].seen)
                        entries_[kept++] = entries_[i];
                }
                count_ = kept;
            }

            int Count() const { return count_; }

        private:
            struct Entry
            {
                uint32_t handle = 0;
                bool idle = false;
                bool seen = false;
            };
            Entry entries_[kIdleTrackCapacity];
            int count_ = 0;
            bool alerted_ = false;
            unsigned long long lastAlertMs_ = 0;
        };

        // ---- ammo-out and scrap-full alerts ----------------------------------

        // [Gameplay] RtsAmmoAlert: one stock voice line when an own armed unit
        // runs out of ammo. Low = current ammo under 5% of its maximum; units
        // with no ammo maximum are skipped. Alerts only on an observed
        // not-low->low flip, never a unit's first observed state; a unit
        // re-arms once it is seen at or above 5% again. A flip that the 30 s
        // global limit suppresses stays low (no late alert), like the idle
        // alert.
        constexpr int kAmmoTrackCapacity = 512;
        constexpr unsigned long long kAmmoAlertIntervalMs = 30000;
        constexpr int kAmmoLowPercent = 5;

        // The families with weapons.
        inline bool AmmoTracksFamily(Family family)
        {
            return family == Family::Combat || family == Family::TurretTank || family == Family::Howitzer ||
                   family == Family::Minelayer;
        }

        inline bool AmmoLow(int ammo, int maxAmmo)
        {
            return maxAmmo > 0 &&
                   static_cast<long long>(ammo) * 100 < static_cast<long long>(maxAmmo) * kAmmoLowPercent;
        }

        // ---- auto resupply ([Gameplay] RtsAutoResupply) ----------------------

        // Levels 0..3. A depleted idle unit gets the stock Get Repair / Get
        // Reload order (modes 5 and 6): the unit's own process then asks the
        // team's Armory (team slot 3) to launch a pod - apammo (500 ammo) or
        // aprepa (1000 hull), 1 scrap each - and the pod is catapulted to the
        // unit. No stock unit self-issues the order; only a player menu pick
        // does. Level 1 fires reload only when ammo is empty.
        constexpr int kAutoResupplyLevels = 4;

        inline int ClampAutoResupplyLevel(int value)
        {
            return value < 0 ? 0 : (value >= kAutoResupplyLevels ? kAutoResupplyLevels - 1 : value);
        }

        inline int AutoReloadPercent(int level)
        {
            static const int kPct[kAutoResupplyLevels] = { 0, 0, 25, 50 };
            return kPct[ClampAutoResupplyLevel(level)];
        }

        inline int AutoRepairPercent(int level)
        {
            static const int kPct[kAutoResupplyLevels] = { 0, 25, 50, 75 };
            return kPct[ClampAutoResupplyLevel(level)];
        }

        enum class ResupplyAction
        {
            None,
            Repair, // mode 5, CMD_GET_REPAIR
            Reload, // mode 6, CMD_GET_RELOAD
        };

        // Repair wins when both apply; the pass re-runs after the service.
        // A unit with no ammo capacity (maxAmmo 0, e.g. a stock APC whose
        // "ammo" is its passengers) can never be reloaded: skipped.
        inline ResupplyAction DecideAutoResupply(int level, bool idle, bool armed, int ammo, int maxAmmo,
                                                 float health, float maxHealth)
        {
            if (level <= 0 || !idle)
                return ResupplyAction::None;
            const int repairPercent = AutoRepairPercent(level);
            if (repairPercent > 0 && maxHealth > 0.0f &&
                static_cast<double>(health) * 100.0 < static_cast<double>(maxHealth) * repairPercent)
                return ResupplyAction::Repair;
            if (!armed || maxAmmo <= 0)
                return ResupplyAction::None;
            const int reloadPercent = AutoReloadPercent(level);
            if (ammo <= 0 ||
                (reloadPercent > 0 && static_cast<long long>(ammo) * 100 < static_cast<long long>(maxAmmo) * reloadPercent))
                return ResupplyAction::Reload;
            return ResupplyAction::None;
        }

        inline int ResupplyMode(ResupplyAction action)
        {
            return action == ResupplyAction::Repair ? kModeGetRepair
                                                    : (action == ResupplyAction::Reload ? kModeGetReload : kModeNone);
        }

        // ---- resupply v2: retreat / still gate / twin pods (2026-12-12) -------
        //
        // From the user's live play feedback: depleted units called for pods
        // while under fire mid-battle (they should disengage to a hangar or
        // supply depot instead); the armory should only launch pods for units
        // that have been stationary for about a minute; each pod event should
        // send two requests and keep re-sending while the unit is below its
        // thresholds.
        constexpr unsigned long long kResupplyStillMs = 60ull * 1000ull; // "like 1 minute" (user)
        constexpr unsigned long long kUnderFireDamageWindowMs = 8ull * 1000ull; // estimate: a hit within this window = under fire
        constexpr float kResupplyMoveEpsilonSq = 1.0f; // metres^2; smaller moves count as not moving

        enum class ResupplyRoute
        {
            None,
            Pod,           // calm and still, armory present: stock Get Repair / Get Reload (armory pods)
            RetreatRepair, // under fire, hull deficit, repair depot present: walk there
            RetreatSupply, // under fire, ammo deficit, supply depot present: walk there
        };

        inline bool ResupplyHullDeficit(int level, float health, float maxHealth)
        {
            const int pct = AutoRepairPercent(level);
            return pct > 0 && maxHealth > 0.0f &&
                   static_cast<double>(health) * 100.0 < static_cast<double>(maxHealth) * pct;
        }

        inline bool ResupplyAmmoDeficit(int level, bool armed, int ammo, int maxAmmo)
        {
            if (!armed || maxAmmo <= 0)
                return false;
            if (ammo <= 0)
                return true;
            const int pct = AutoReloadPercent(level);
            return pct > 0 && static_cast<long long>(ammo) * 100 < static_cast<long long>(maxAmmo) * pct;
        }

        // Battle thresholds for the under-fire walks, from Campaign
        // Reimagined's WingmanManager (aiCore.lua: 0.05 health, 0.025 ammo in
        // battle): a unit holding its ground only walks off when it is nearly
        // spent, so auto resupply does not pull defenders out of a fight.
        constexpr int kBattleHullPerMille = 50;
        constexpr int kBattleAmmoPerMille = 25;

        inline bool ResupplyBattleHullCritical(float health, float maxHealth)
        {
            return maxHealth > 0.0f &&
                   static_cast<double>(health) * 1000.0 < static_cast<double>(maxHealth) * kBattleHullPerMille;
        }

        inline bool ResupplyBattleAmmoCritical(bool armed, int ammo, int maxAmmo)
        {
            return armed && maxAmmo > 0 &&
                   (ammo <= 0 ||
                    static_cast<long long>(ammo) * 1000 < static_cast<long long>(maxAmmo) * kBattleAmmoPerMille);
        }

        // Units already on a Get Repair / Get Reload order (a player menu
        // pick, or a mission script) are left to the stock service.
        constexpr int kCmdGetRepair = 10;
        constexpr int kCmdGetReload = 11;
        constexpr int kCmdLayMines = 26; // CMD_LAY_MINES (CR aiCore AiCommand table)
        inline bool OnStockServiceOrder(int currentWhat, int pendingWhat)
        {
            return currentWhat == kCmdGetRepair || currentWhat == kCmdGetReload ||
                   pendingWhat == kCmdGetRepair || pendingWhat == kCmdGetReload;
        }

        // Distances are SQUARED metres; negative = no such building for the
        // team. The nearest option wins: the user's play (2026-12-12) showed a
        // unit walking across the map to a supply depot while an armory next
        // to it could have catapulted a pod.
        // A walk replaces the unit's order, so walks are for idle units only
        // and, mid-battle, only at the battle thresholds above. Pods are
        // requested from the armory directly and leave the unit's order
        // alone, so calm units with standing orders (Follow, Defend, Attack)
        // get them too. Nothing here ever replaces a player's order.
        inline ResupplyRoute DecideResupplyRoute(int level, bool idle, bool still, bool underFire, bool armed,
                                                 int ammo, int maxAmmo, float health, float maxHealth,
                                                 double armoryDistSq, double repairDepotDistSq,
                                                 double supplyDepotDistSq)
        {
            if (level <= 0)
                return ResupplyRoute::None;
            const bool hull = ResupplyHullDeficit(level, health, maxHealth);
            const bool ammoNeed = ResupplyAmmoDeficit(level, armed, ammo, maxAmmo);
            if (!hull && !ammoNeed)
                return ResupplyRoute::None;
            const bool armory = armoryDistSq >= 0.0;
            const bool repairDepot = repairDepotDistSq >= 0.0;
            const bool supplyDepot = supplyDepotDistSq >= 0.0;
            if (underFire)
            {
                if (!idle)
                    return ResupplyRoute::None;
                // Mid-battle: take whichever service is closest - walk to the
                // depot when it is nearer (only when nearly spent), call the
                // armory pod when that is.
                if (hull && (repairDepot || armory))
                {
                    if (repairDepot && (!armory || repairDepotDistSq <= armoryDistSq))
                        return ResupplyBattleHullCritical(health, maxHealth) ? ResupplyRoute::RetreatRepair
                                                                             : ResupplyRoute::None;
                    return ResupplyRoute::Pod;
                }
                if (ammoNeed && (supplyDepot || armory))
                {
                    if (supplyDepot && (!armory || supplyDepotDistSq <= armoryDistSq))
                        return ResupplyBattleAmmoCritical(armed, ammo, maxAmmo) ? ResupplyRoute::RetreatSupply
                                                                                : ResupplyRoute::None;
                    return ResupplyRoute::Pod;
                }
                return ResupplyRoute::None;
            }
            // Calm pods at any order state: the request goes to the armory,
            // not the unit, so a Follow/Defend order is kept.
            if (still && armory)
                return ResupplyRoute::Pod;
            return ResupplyRoute::None;
        }

        // Single player only: the order changes the simulation, so
        // multiplayer stays stock (like Hold and Quick Commands).
        inline bool AutoResupplyAvailable(bool enabled, bool hooksReady, bool singlePlayer)
        {
            return enabled && hooksReady && singlePlayer;
        }

        inline const char* AutoResupplyLevelName(int level)
        {
            static const char* const kNames[kAutoResupplyLevels] = { "off", "ammo 0 / hull 25%", "ammo 25% / hull 50%",
                                                                 "ammo 50% / hull 75%" };
            return kNames[ClampAutoResupplyLevel(level)];
        }

        struct AmmoObservation
        {
            bool skipped = false; // no ammo maximum: not tracked
            bool first = false;   // the unit was seen for the first time
            bool changed = false; // an existing unit's low state flipped
            bool low = false;     // the state now
            bool alert = false;   // a not-low->low flip that is not rate-limited
        };

        class AmmoTracker
        {
        public:
            void Clear()
            {
                count_ = 0;
                alerted_ = false;
                lastAlertMs_ = 0;
            }

            // Each scan: BeginPass, Observe every eligible unit, EndPass.
            // EndPass drops the units that were not observed (gone, dead,
            // no longer eligible, or skipped).
            void BeginPass()
            {
                for (int i = 0; i < count_; ++i)
                    entries_[i].seen = false;
            }

            AmmoObservation Observe(uint32_t handle, int ammo, int maxAmmo, unsigned long long nowMs)
            {
                AmmoObservation result;
                if (maxAmmo <= 0)
                {
                    result.skipped = true;
                    return result;
                }
                const bool low = AmmoLow(ammo, maxAmmo);
                result.low = low;
                for (int i = 0; i < count_; ++i)
                {
                    Entry& e = entries_[i];
                    if (e.handle != handle)
                        continue;
                    e.seen = true;
                    if (e.low != low)
                    {
                        result.changed = true;
                        if (low && (!alerted_ || nowMs - lastAlertMs_ >= kAmmoAlertIntervalMs))
                        {
                            result.alert = true;
                            alerted_ = true;
                            lastAlertMs_ = nowMs;
                        }
                        e.low = low;
                    }
                    return result;
                }
                if (count_ < kAmmoTrackCapacity)
                {
                    entries_[count_].handle = handle;
                    entries_[count_].low = low;
                    entries_[count_].seen = true;
                    ++count_;
                    result.first = true;
                }
                return result;
            }

            void EndPass()
            {
                int kept = 0;
                for (int i = 0; i < count_; ++i)
                {
                    if (entries_[i].seen)
                        entries_[kept++] = entries_[i];
                }
                count_ = kept;
            }

            int Count() const { return count_; }

        private:
            struct Entry
            {
                uint32_t handle = 0;
                bool low = false;
                bool seen = false;
            };
            Entry entries_[kAmmoTrackCapacity];
            int count_ = 0;
            bool alerted_ = false;
            unsigned long long lastAlertMs_ = 0;
        };

        // [Gameplay] RtsScrapFullAlert: one stock voice line when the local
        // team's scrap reaches its maximum. Full = maximum at least 30 and
        // scrap at or above it. Alerts on a not-full->full flip, never on the
        // first observation (cleared per mission, so a mission that starts
        // full is silent); re-arms once scrap is seen below the maximum. At
        // most one alert per 60 s; a suppressed flip stays full.
        constexpr int kScrapFullMinimumMax = 30;
        constexpr unsigned long long kScrapAlertIntervalMs = 60000;

        inline bool ScrapFull(int scrap, int maxScrap)
        {
            return maxScrap >= kScrapFullMinimumMax && scrap >= maxScrap;
        }

        class ScrapFullDetector
        {
        public:
            void Clear()
            {
                observed_ = false;
                full_ = false;
                alerted_ = false;
                lastAlertMs_ = 0;
            }

            // True when this observation is an allowed not-full->full flip.
            bool Observe(int scrap, int maxScrap, unsigned long long nowMs)
            {
                const bool full = ScrapFull(scrap, maxScrap);
                if (!observed_)
                {
                    observed_ = true;
                    full_ = full;
                    return false;
                }
                const bool flip = full && !full_;
                full_ = full;
                if (!flip || (alerted_ && nowMs - lastAlertMs_ < kScrapAlertIntervalMs))
                    return false;
                alerted_ = true;
                lastAlertMs_ = nowMs;
                return true;
            }

            bool Full() const { return full_; }

        private:
            bool observed_ = false;
            bool full_ = false;
            bool alerted_ = false;
            unsigned long long lastAlertMs_ = 0;
        };

        // The voice line by the player's nation: the first letter of the
        // player's current object's ODF name (BZP GetNation). 'a' (NSDF) and
        // 'b' (Black Dog) take the American clip, 's' (CCA) and 'c' (CRA) the
        // Soviet one (there is no CRA clip); anything else the American one.
        inline bool SovietVoice(char nation)
        {
            return nation == 's' || nation == 'S' || nation == 'c' || nation == 'C';
        }

        inline const char* AmmoAlertSound(char nation)
        {
            return SovietVoice(nation) ? "sbetty5.wav" : "abetty5.wav";
        }

        inline const char* ScrapFullAlertSound(char nation)
        {
            return SovietVoice(nation) ? "svrecyvn.wav" : "avrecyvn.wav";
        }

        // ---- the Shift alternate on the Defend entry --------------------------

        // While Shift is held the Defend entry reads "Hold" and choosing it
        // issues Hold. Only the Defend mode, only when the alternate is on.
        inline bool ShowHoldLabel(bool alternateActive, bool shiftHeld, int mode)
        {
            return alternateActive && shiftHeld && mode == kModeDefend;
        }

        // ---- keys -------------------------------------------------------------

        enum class KeyId
        {
            RemoteTarget = 0, // Shift+key: cycle the target through the selection
            BuildingCycle,    // key: cycle the target through own buildings
            AreaSelect,       // key: 100 m, Shift+key: 200 m
            Hold,             // key: Hold the selection
            QuickFollowMe,    // key: Follow the player's vehicle
            QuickDefendMe,    // key: Defend the player's vehicle
            QuickAttackTarget, // key: Attack the player's current target
            QuickStop,        // key: Stop
            IdleUnit,         // key: select the next idle unit, Shift+key: all of them
            FollowCamera,     // Shift+key in the satellite view: follow a unit
            Count,
        };
        constexpr int kKeyCount = static_cast<int>(KeyId::Count);

        struct KeyDef
        {
            const char* iniKey;      // [Gameplay]
            const char* rowCommand;  // Options > Input > RTS Actions row id
            const char* displayText; // row label
            const char* defaultText;
            bool needsShift;         // only Shift+key is ours (plain key stays stock)
            bool shiftVariant;       // Shift+key is ours too (a variant of the action)
        };

        // Stock input.map/gamekey.map: T is frontal_target (no Shift
        // exclusion), Ctrl+B eject, X, Z and plain B unbound; F is pitch_down.
        // Idle unit: J. Every other letter is taken: input.map binds A-I, K-L,
        // N, P-T, V-W and gamekey.map M, O, R, U, Y (J appears in neither;
        // checked against the GOG 2.2.301 install files, read-only), and X
        // and Z are the area-select and hold keys.
        // Follow camera: Shift+C only. Plain C is center_player in the
        // satellite view (input.map `+ program ControlMode`) and pitch_up
        // elsewhere, with no Shift exclusion; the gate (satellite view and
        // RtsFollowCamera on) leaves Shift+C stock everywhere else.
        inline const KeyDef& GetKeyDef(KeyId id)
        {
            static const KeyDef kDefs[kKeyCount] = {
                { "RtsRemoteTargetKey", "OpenShim:RtsRemoteTargetKey", "Target Selected Unit", "T", true, false },
                { "RtsBuildingCycleKey", "OpenShim:RtsBuildingCycleKey", "Target Next Building", "B", false, false },
                { "RtsAreaSelectKey", "OpenShim:RtsAreaSelectKey", "Select Same Type Nearby", "X", false, true },
                { "RtsHoldKey", "OpenShim:RtsHoldKey", "Hold Position", "Z", false, false },
                { "RtsQuickFollowKey", "OpenShim:RtsQuickFollowKey", "Quick: Follow Me", "Numpad1", false, false },
                { "RtsQuickDefendKey", "OpenShim:RtsQuickDefendKey", "Quick: Defend Me", "Numpad2", false, false },
                { "RtsQuickAttackKey", "OpenShim:RtsQuickAttackKey", "Quick: Attack My Target", "Numpad3", false, false },
                { "RtsQuickStopKey", "OpenShim:RtsQuickStopKey", "Quick: Stop", "Numpad5", false, false },
                { "RtsIdleUnitKey", "OpenShim:RtsIdleUnitKey", "Select Next Idle Unit", "J", false, true },
                { "RtsFollowCameraKey", "OpenShim:RtsFollowCameraKey", "Satellite Follow Unit", "C", true, false },
            };
            const int index = static_cast<int>(id);
            return kDefs[index >= 0 && index < kKeyCount ? index : 0];
        }

        struct Key
        {
            unsigned vk = 0;
            bool extended = false;
            bool operator==(const Key& other) const { return vk == other.vk && extended == other.extended; }
        };

        // nullptr when `vk` may be an RTS key, else why not (the rally key's
        // reserved list: digits, F1-F10, Space, Tab, Alt, Enter, Esc).
        inline const char* ReservedKeyReason(unsigned vk)
        {
            if (vk >= 0x30 && vk <= 0x39)
                return "digits are the game's command-menu keys";
            if (vk >= 0x70 && vk <= 0x79)
                return "F1-F10 are the game's group keys";
            switch (vk)
            {
            case 0x20: return "Space is a game key";
            case 0x09: return "Tab is a game key";
            case 0x10: return "Shift is a modifier";
            case 0x11: return "Ctrl is a modifier";
            case 0x12: return "Alt is a modifier";
            case 0x0D: return "Enter is a game key";
            case 0x1B: return "Esc is a game key";
            // Stock input.map binds Numpad0 (weapon_fire: plain Insert),
            // Numpad4 and Numpad6 (LeftArrow/RightArrow steering), and
            // KeypadEnter (Enter, above). DirectInput fires them whatever
            // the window filter swallows.
            case 0x60: return "Numpad0 is the game's fire key";
            case 0x64: return "Numpad4 is the game's steering key";
            case 0x66: return "Numpad6 is the game's steering key";
            default: return nullptr;
            }
        }

        // Parses and checks one RTS key against the keys already taken: the
        // other RTS keys (`others`, kKeyCount entries, the slot for `id` and
        // vk 0 ignored), the rally key and the two QuickSave chords. nullptr
        // and `out` filled on success, else the reason.
        inline const char* CheckKeyText(KeyId id, const char* text, const Key* others, const Key& rally,
                                        const QuickSaveKeyPolicy::Chord& quickSave,
                                        const QuickSaveKeyPolicy::Chord& quickLoad, Key& out)
        {
            QuickSaveKeyPolicy::Chord chord;
            if (!QuickSaveKeyPolicy::ParseChord(text, chord))
                return "not a recognised key (use e.g. X, Insert, PageUp)";
            if (chord.ctrl || chord.shift || chord.alt)
                return "must be a single key without Ctrl, Shift or Alt";
            if (const char* reason = ReservedKeyReason(chord.vk))
                return reason;
            const Key key{ chord.vk, chord.extended };
            if (key == rally)
                return "it is the Rally Point key";
            for (int i = 0; others && i < kKeyCount; ++i)
            {
                if (i != static_cast<int>(id) && others[i].vk != 0 && others[i] == key)
                    return "another RTS action uses it";
            }
            // The filter ignores Ctrl/Alt chords; a Shift-only QuickSave
            // chord on this key would be eaten when Shift+key is ours.
            const KeyDef& def = GetKeyDef(id);
            if (def.needsShift || def.shiftVariant)
            {
                const QuickSaveKeyPolicy::Chord* const quick[2] = { &quickSave, &quickLoad };
                for (const QuickSaveKeyPolicy::Chord* q : quick)
                {
                    if (q->vk == key.vk && q->extended == key.extended && q->shift && !q->ctrl && !q->alt)
                        return "Shift plus this key is a QuickSave chord";
                }
            }
            out = key;
            return nullptr;
        }

        // The RTS action whose key filter takes this chord in a mission, or
        // KeyId::Count. Mirrors ClassifyKey: Ctrl and Alt chords are never
        // ours; a needsShift action takes only Shift+key, a shiftVariant
        // action both, the others only the plain key. Used by the rally,
        // QuickSave and gamekey rebinding paths to refuse or warn.
        inline KeyId ActionTakingChord(const Key* keys, unsigned vk, bool extended, bool shift, bool ctrl, bool alt)
        {
            if (!keys || vk == 0 || ctrl || alt)
                return KeyId::Count;
            for (int i = 0; i < kKeyCount; ++i)
            {
                if (keys[i].vk != vk || keys[i].extended != extended)
                    continue;
                const KeyDef& def = GetKeyDef(static_cast<KeyId>(i));
                const bool taken = def.needsShift ? shift : (def.shiftVariant || !shift);
                if (taken)
                    return static_cast<KeyId>(i);
            }
            return KeyId::Count;
        }

        // The RTS action using this key at all (any Shift state), or
        // KeyId::Count: the rally key is one plain key whose Shift variant
        // clears, so it may share no RTS key.
        inline KeyId ActionUsingKey(const Key* keys, unsigned vk, bool extended)
        {
            for (int i = 0; keys && vk != 0 && i < kKeyCount; ++i)
            {
                if (keys[i].vk == vk && keys[i].extended == extended)
                    return static_cast<KeyId>(i);
            }
            return KeyId::Count;
        }

        // ---- key messages -----------------------------------------------------

        constexpr unsigned kWmKeyDown = 0x0100;
        constexpr unsigned kWmKeyUp = 0x0101;
        constexpr unsigned long long kLParamPreviousStateBit = 1ull << 30;

        struct KeyEvent
        {
            unsigned msg = 0;
            unsigned vk = 0;
            unsigned long long lParam = 0;
            bool extended = false;
            bool shift = false;
            bool ctrl = false;
            bool alt = false;
        };

        struct KeyDecision
        {
            bool swallow = false;
            bool act = false;
            bool shift = false; // the action's Shift variant
        };

        // Per key: was the last fresh keydown swallowed? Only then are its
        // autorepeats and keyup swallowed too.
        struct KeyLatch
        {
            bool downSwallowed = false;
        };

        // `gateOpen`: the action is on, the world is interactive, the editor
        // is off (and, for the remote target, an own unit is selected).
        // Ctrl+key and Alt+key are never ours.
        inline KeyDecision ClassifyKey(const KeyEvent& key, KeyId id, const Key& bound, bool gateOpen, KeyLatch& latch)
        {
            KeyDecision decision;
            if (bound.vk == 0 || key.vk != bound.vk || key.extended != bound.extended)
                return decision;
            if (key.msg == kWmKeyUp)
            {
                decision.swallow = latch.downSwallowed;
                latch.downSwallowed = false;
                return decision;
            }
            if (key.msg != kWmKeyDown)
                return decision;
            if ((key.lParam & kLParamPreviousStateBit) != 0)
            {
                decision.swallow = latch.downSwallowed;
                return decision;
            }
            const KeyDef& def = GetKeyDef(id);
            bool ours = gateOpen && !key.ctrl && !key.alt;
            if (def.needsShift)
                ours = ours && key.shift;
            else if (!def.shiftVariant)
                ours = ours && !key.shift;
            latch.downSwallowed = ours;
            if (!ours)
                return decision;
            decision.swallow = true;
            decision.act = true;
            decision.shift = key.shift;
            return decision;
        }

        // ---- Quick commands ----------------------------------------------------

        // [Gameplay] RtsQuickCommands: four plain numpad keys that order the
        // selection against the player. The game reads input.map through
        // DirectInput, which swallowing window messages cannot block, so a
        // key with a stock bind would fire both. The GOG input.map binds
        // Numpad0 (weapon_fire, plain Insert), Numpad4 and Numpad6 (steering,
        // LeftArrow/RightArrow) and KeypadEnter; the other numpad digits are
        // free, so the defaults are Numpad1, 2, 3 and 5, and ReservedKeyReason
        // refuses the bound ones. The quick keys stay reserved for the clash
        // checks even with the option off. Single player only, like Hold.
        constexpr int kCmdAttack = 4;
        constexpr int kCmdFollow = 5;

        inline bool QuickCommandsAvailable(bool enabled, bool hooksInstalled, bool singlePlayer)
        {
            return enabled && hooksInstalled && singlePlayer;
        }

        // Attack My Target: the player's target must not be on the player's
        // team and must pass the same explicit-attack rule as the stock
        // ControlPanel attack list (Team::EnemyP, plus team 0 only under
        // [Gameplay] AllowNeutralAttackOrders): an ally is refused.
        inline bool QuickAttackTargetAllowed(bool sameTeamAsPlayer, bool stockEnemy, int targetTeam,
                                             bool allowNeutralAttackOrders)
        {
            return !sameTeamAsPlayer &&
                   LcbenchSafetyPolicy::AllowExplicitAttackTarget(stockEnemy, targetTeam, allowNeutralAttackOrders);
        }

        struct QuickOrder
        {
            int what = 0;           // command id; 0 = not a quick key
            int mode = kModeNone;   // ModeList entry a unit must hold; kModeNone = no filter
            bool needsTarget = false; // an object order (the player or the player's target)
            bool onPlayer = false;  // the target is the player's own vehicle
        };

        // Follow Me: CMD_FOLLOW (5) on the player, ModeList kModeFollowMe (2).
        // Defend Me: CMD_DEFEND (15) on the player, kModeDefend (17).
        // Attack My Target: CMD_ATTACK (4) on the player's target, kModeAttack
        // (14). Stop: CMD_STOP (2), no target and no mode filter (Stop has no
        // mode constant here; every commandable unit takes it).
        inline QuickOrder QuickOrderFor(KeyId id)
        {
            switch (id)
            {
            case KeyId::QuickFollowMe: return { kCmdFollow, kModeFollowMe, true, true };
            case KeyId::QuickDefendMe: return { kCmdDefend, kModeDefend, true, true };
            case KeyId::QuickAttackTarget: return { kCmdAttack, kModeAttack, true, false };
            case KeyId::QuickStop: return { RtsPlacement::kCmdStop, kModeNone, false, false };
            default: return {};
            }
        }

        // ---- Hold -------------------------------------------------------------

        // The rebindable Hold key and the Shift alternate apply the native
        // hold (SetAiHold), which is single player only: its table is not
        // saved and peers never learn of it (Docs/NATIVE_HOLD_DEFEND_FOLLOW.md).
        inline bool HoldAvailable(bool enabled, bool hooksInstalled, bool singlePlayer)
        {
            return enabled && hooksInstalled && singlePlayer;
        }

        // [Gameplay] RtsHold: 0 off, 1 the Hold key only, 2 the key and the
        // Shift alternate on the Defend entry (default).
        constexpr int kHoldOff = 0;
        constexpr int kHoldKeyOnly = 1;
        constexpr int kHoldKeyAndShiftMenu = 2;
        inline int ClampHoldMode(int value)
        {
            return value < kHoldOff ? kHoldOff : (value > kHoldKeyAndShiftMenu ? kHoldKeyAndShiftMenu : value);
        }

        // ---- Build at Nav ------------------------------------------------------

        // Mode 10 is Go To Nav (names table 0x008E7B00). Its submenu's nav
        // pick sends CMD_GO (3) to the selection (0x004A4A6D `push 3`).
        constexpr int kModeGoToNav = 10;
        constexpr int kCmdGo = 3;
        // ConstructionRig::GetCommand(VECTOR) 0x0049D230 returns CMD_DROPOFF
        // (8) for a spot it accepts and CMD_NO_DROPOFF (9) otherwise
        // (0x0049D4E2 / 0x0049D50B / 0x0049D533).
        constexpr int kCmdDropoff = 8;
        // CMD_BUILD: ConstructionRig::SetActiveMode FUN_0049d0e0 line 12.
        constexpr int kCmdBuild = 0x15;
        // Mode ids up to 0x1A are fixed entries; a larger one is the
        // GameObjectClass* of a building (FUN_0049d0e0 lines 12-13).
        constexpr uint32_t kLastFixedMode = 0x1A;
        // DistributedObject +0x68 == 2: a remote replica (FUN_004b9830).
        constexpr uint8_t kReplicaOwnership = 2;

        // What the engine side reads from one selected object.
        struct RigPick
        {
            bool isRig = false;   // vtable is ConstructionRig's
            bool ownTeam = false; // the player's team
            bool replica = true;  // GameObject +0x80 (DistributedObject +0x68) == kReplicaOwnership
            int32_t busy = 1;     // +0x228; GetCommand refuses unless 0
            ModeList modes;       // +0x1A4
            uint32_t dropClass = 0; // +0x370, written with the active mode
        };

        // The building class a rig has picked and not yet placed, or 0. The
        // stock hover test (FUN_0049d230 line 36): active mode above
        // 0x1A and +0x228 == 0. The drop class must equal that mode too, so
        // a stale +0x370 (never cleared on cancel) or a PRODMENU submenu
        // stub (SetActiveMode never sees one) does not count.
        inline uint32_t PickedBuildClass(const RigPick& rig)
        {
            if (!rig.isRig || !rig.ownTeam || rig.replica || rig.busy != 0)
                return 0;
            const uint32_t mode = static_cast<uint32_t>(ModeAt(rig.modes, rig.modes.active));
            if (mode <= kLastFixedMode || mode != rig.dropClass)
                return 0;
            return mode;
        }

        // The rig's picked entry is still enabled (the build menu greys out
        // what the team cannot afford).
        inline bool PickedSlotEnabled(const RigPick& rig)
        {
            return SlotEnabled(rig.modes, rig.modes.active);
        }

        // Remote Target (Shift+T, B), Build at Nav, the mixed-selection menu,
        // smart Repair/Reload and Area Select: `sessionAllowed` is
        // CoopGameplay::RtsKeysAllowed(), so none runs in a network game
        // (co-op maps aside) or on a BZP map.
        inline bool SessionGatedAvailable(bool enabled, bool hooksInstalled, bool sessionAllowed)
        {
            return enabled && hooksInstalled && sessionAllowed;
        }

        // The Go To Nav entry reads "Build at Nav" while a selected rig has a
        // building picked.
        inline bool ShowBuildAtNavLabel(bool active, int mode, bool selectionHasPickedRig)
        {
            return active && mode == kModeGoToNav && selectionHasPickedRig;
        }

        enum class BuildAtNavVerdict
        {
            Build,
            NotAffordable, // the picked entry is disabled
            NoPosition,    // the nav's position could not be read
            BadSpot,       // GetCommand did not return CMD_DROPOFF
        };

        // `queried`: GetCommand ran without a fault and gave `result`.
        inline BuildAtNavVerdict DecideBuildAtNav(bool slotEnabled, bool havePosition, bool queried, int result)
        {
            if (!slotEnabled)
                return BuildAtNavVerdict::NotAffordable;
            if (!havePosition)
                return BuildAtNavVerdict::NoPosition;
            if (!queried || result != kCmdDropoff)
                return BuildAtNavVerdict::BadSpot;
            return BuildAtNavVerdict::Build;
        }

        inline const char* BuildAtNavVerdictName(BuildAtNavVerdict verdict)
        {
            switch (verdict)
            {
            case BuildAtNavVerdict::Build: return "build";
            case BuildAtNavVerdict::NotAffordable: return "entry disabled (cannot afford)";
            case BuildAtNavVerdict::NoPosition: return "nav position unreadable";
            case BuildAtNavVerdict::BadSpot: return "cannot build there";
            default: return "?";
            }
        }

        // The stock pick deselects after the order (SelectNone 0x004A6D50 at
        // 0x004A4A80). When every unit that would have been ordered was a
        // refused rig, nothing happened, so the selection stays and the
        // player can pick another nav.
        inline bool KeepSelectionAfterNavPick(int built, int stockOrdered, int refused)
        {
            return refused > 0 && built == 0 && stockOrdered == 0;
        }

        // ---- person orders (RtsPersonOrders) --------------------------------

        // Persons (RTTI exactly ".?AVPerson@@") join area and idle select only
        // while the option is active; otherwise ClassifyFamily's answer.
        inline Family ClassifyFamilyWithPersons(const char* rttiName, bool personOrders)
        {
            if (personOrders && rttiName && std::strcmp(rttiName, ".?AVPerson@@") == 0)
                return Family::Person;
            return ClassifyFamily(rttiName);
        }

        inline bool PersonOrdersAvailable(bool enabled, bool hooksInstalled, bool singlePlayer)
        {
            return enabled && hooksInstalled && singlePlayer;
        }

        // The person menu: Go To, Follow Me, Attack and Defend in the slots
        // Wingman::UpdateModeList (0x00613630) uses, so a mixed selection
        // with combat units keeps them through the stock intersect.
        constexpr int kPersonSlotGoTo = 0;
        constexpr int kPersonSlotFollowMe = 1;
        constexpr int kPersonSlotAttack = 3;
        constexpr int kPersonSlotDefend = 9;

        inline ModeList PersonModeList(int32_t active)
        {
            ModeList list;
            list.modes[kPersonSlotGoTo] = kModeGoTo;
            list.modes[kPersonSlotFollowMe] = kModeFollowMe;
            list.modes[kPersonSlotAttack] = kModeAttack;
            list.modes[kPersonSlotDefend] = kModeDefend;
            list.enabled = (1u << kPersonSlotGoTo) | (1u << kPersonSlotFollowMe) | (1u << kPersonSlotAttack) |
                           (1u << kPersonSlotDefend);
            list.active = active;
            return list;
        }

        // The smart reticle's object GetCommand (0x0045BBE0) refuses a person
        // (team slot -1). With nothing selected and the panel in its normal
        // mode, an own commandable person under the reticle answers
        // CMD_SELECT (1) instead; every other answer stays stock.
        constexpr int kCmdSelect = 1;

        inline int PersonReticleCommand(int stockCommand, bool active, int selectNum, int panelMode, bool ownPerson,
                                        bool commandable, bool isUser)
        {
            if (stockCommand != 0 || !active || selectNum != 0 || panelMode != 0 || !ownPerson || !commandable ||
                isUser)
                return stockCommand;
            return kCmdSelect;
        }

        // The satellite (OverView) click has the same contract, plus the
        // stock multi-select modifier (cmd_multi, Ctrl by default): with a
        // selection already standing, stock GetCommand asks the first
        // selected unit and answers 0 for an own person or gun tower (their
        // team slot / CanCommand tests fail there), so Ctrl+click could
        // never add one the way it adds a vehicle. While the modifier is
        // held the satellite answer is CMD_SELECT for an own commandable
        // person or gun tower; with nothing selected it is CMD_SELECT
        // either way, exactly as PersonReticleCommand. Every other answer
        // (a stock order, an armed panel pick, the player's own pilot, an
        // uncommandable or unpowered tower) stays stock, so a plain click
        // on an own person with units selected still orders nothing.
        // The modifier add is also refused when the selection is full or
        // already holds the target: the click then runs stock SelectAdd
        // 0x004A6C70, which checks neither (the drag supplement checks both).
        inline int SatelliteSelectCommand(int stockCommand, bool active, int selectNum, int panelMode,
                                          bool ownEligible, bool commandable, bool isUser, bool multiHeld,
                                          bool alreadySelected)
        {
            if (stockCommand != 0 || !active || panelMode != 0 || !ownEligible || !commandable || isUser)
                return stockCommand;
            if (selectNum == 0)
                return kCmdSelect;
            if (multiHeld && selectNum > 0 && selectNum < kSelectCapacity && !alreadySelected)
                return kCmdSelect;
            return stockCommand;
        }

        // ControlPanel::SelectRect's point test (0x0049F100, called with the
        // drag rectangle at ebp+8): the projected point counts as inside
        // when left <= x <= right and top <= y <= bottom, edges included.
        inline bool PointInSelectRect(int x, int y, int left, int top, int right, int bottom)
        {
            return x >= left && x <= right && y >= top && y <= bottom;
        }

        // PersonProcess::DoWait looks for an empty craft within 100 m every
        // wait tick. A player-team person this feature made selectable
        // (touched: the reticle offered it or X/J added it) with an order that
        // is not idle (IsIdle) skips that search, so a Follow or Defend does
        // not end in the nearest seat; after Go To ends the order is clear and
        // the stock search seats the pilot in an empty craft at the
        // destination. Persons only mission Lua or an AIP ordered stay stock.
        inline bool SuppressPersonGetIn(bool active, bool playerTeam, bool isUser, bool touched, int currentWhat,
                                        int pendingWhat)
        {
            return active && playerTeam && !isUser && touched && !IsIdle(currentWhat, pendingWhat);
        }

        // ---- gun tower orders (RtsGunTowerOrders) ----------------------------

        inline bool GunTowerOrdersAvailable(bool enabled, bool hooksInstalled, bool singlePlayer)
        {
            return enabled && hooksInstalled && singlePlayer;
        }

        // CanCommand 0x004DBC80 refuses any object whose current command
        // record starts with a non-zero word ([obj+0xA8]); the TurretCraft
        // ctor (0x005F05A6) writes {1, CMD_DEFEND}, so a gun tower is never
        // commandable. The TurretCraft slot answers the stock result, or, for
        // a player-team tower still on that ctor record, the remaining stock
        // tests (not the user, the 0x200 flag clear, an AI process). While
        // active, a player-team tower without a power source (+0x2C0 null,
        // TurretCraft::Simulate 0x005F0DBC) is never commandable, even when
        // stock would accept it (an earlier order left a {0, what} record).
        constexpr int kGunTowerRecordFirst = 1;
        constexpr int kGunTowerRecordWhat = kCmdDefend;

        inline bool GunTowerCanCommand(bool stock, bool active, bool playerTeam, bool isUser, bool flag200,
                                       bool hasProcess, bool powered, int recordFirst, int recordWhat)
        {
            if (active && playerTeam && !powered)
                return false;
            if (stock)
                return true;
            return active && playerTeam && !isUser && !flag200 && hasProcess &&
                   recordFirst == kGunTowerRecordFirst && recordWhat == kGunTowerRecordWhat;
        }

        // TurretCraft slot 13 (GetCommand while selected) is the shared
        // return-0 stub 0x00435A40. While active it answers CMD_ATTACK when
        // Craft::GetCommand 0x004AE110 does (an enemy target and a weapon);
        // every other answer stays stock.
        constexpr int kCmdAttackOrder = 4;

        inline int GunTowerTargetCommand(int stockCommand, bool active, int craftCommand)
        {
            if (stockCommand != 0 || !active || craftCommand != kCmdAttackOrder)
                return stockCommand;
            return kCmdAttackOrder;
        }
    }
}
