#pragma once

// Pure rule for [Gameplay] TugPiloted (src/patches/tug_piloted_pickup.cpp,
// issue #1308): when a player's tug may be ordered to pick up a piloted craft
// of its own team. No engine or Windows calls (tests/tug_pickup_policy_tests.cpp).
//
// Stock Tug::GetCommand (GOG 2.2.301 0x005ED0B0, Tug vtable 0x00889008 slot
// 13; 1.5 symbol Tug::GetCommand 0x004B3148, same control flow) offers
// CMD_PICKUP (7) for a craft only when the tug carries nothing (+0x300 == 0),
// the target class's category ([class+0x1C]) is 1 or 6, and the target has no
// AI process ([obj+0xFC] == 0: an empty craft). A piloted craft of the same
// set falls through to FriendP and gets CMD_FOLLOW (5). The wrapper runs the
// stock function first and turns that one CMD_FOLLOW into CMD_PICKUP. The same
// rule then guards the two places the pickup itself refused a piloted craft,
// and CarriedAiHeld decides when the carried craft's AI is held (issue #1929).

#include <cstdint>

namespace BZROpenShim
{
    namespace TugPickupPolicy
    {
        constexpr int kCmdFollow = 5;
        constexpr int kCmdPickup = 7;
        // GameObjectClass category values for which stock offers pickup of an
        // empty craft ([class+0x1C], compared at 0x005ED198 / 0x005ED19E).
        constexpr int kCraftCategoryA = 1;
        constexpr int kCraftCategoryB = 6;
        // PersonClass signature 'PERS': never picked up.
        constexpr uint32_t kSigPerson = 0x50455253u;

        struct Query
        {
            int stockCommand = 0;       // what stock Tug::GetCommand returned
            bool optionOn = false;      // [Gameplay] TugPiloted
            bool singlePlayer = false;  // IsSinglePlayerSession()
            bool readOk = false;        // every field below was read without a fault
            bool tugHasCargo = true;    // tug +0x300 != 0
            int tugTeam = -1;
            int targetTeam = -2;
            int userTeam = -3;          // the player's craft's team
            bool targetIsUser = true;   // the target is the player's own craft
            bool targetIsTug = true;
            uint32_t targetSig = 0;     // target class +0x14
            int targetCategory = 0;     // target class +0x1C
            bool targetHasAiProcess = false;  // target +0xFC != 0: piloted
            bool targetIsCargo = true;  // target +0x9C: already carried
            int targetDeployState = 1;  // target +0x228: 0 = undeployed
            bool tugIsCargo = true;     // tug +0x9C: itself carried (so its
                                        // carrier can never become its cargo)
        };

        // True only for the one case the option adds: the player's tug, empty,
        // asked about a piloted craft (not the player's own, not a person, not
        // deployed, not carried) of its own team, in a single-player session.
        inline bool PilotedPickupAllowed(const Query& q)
        {
            if (q.stockCommand != kCmdFollow || !q.optionOn || !q.singlePlayer || !q.readOk)
                return false;
            if (q.tugHasCargo || q.targetIsUser || q.targetIsTug)
                return false;
            if (q.targetIsCargo || q.tugIsCargo || q.targetDeployState != 0)
                return false;
            if (q.tugTeam <= 0 || q.tugTeam != q.targetTeam || q.tugTeam != q.userTeam)
                return false;
            if (q.targetSig == kSigPerson)
                return false;
            if (q.targetCategory != kCraftCategoryA && q.targetCategory != kCraftCategoryB)
                return false;
            return q.targetHasAiProcess;
        }

        // The command the wrapper returns.
        inline int Decide(const Query& q)
        {
            return PilotedPickupAllowed(q) ? kCmdPickup : q.stockCommand;
        }

        // What the AI step knows about a craft that is some tug's cargo.
        struct CarriedQuery
        {
            bool optionOn = false;
            bool singlePlayer = false;
            bool readOk = false;
            bool craftIsUser = true;       // the player's own craft
            bool processIsCrafts = false;  // craft +0xFC is the process asked about
            bool carrierIsTug = false;     // craft +0xA0 has the Tug vtable
            bool carrierHoldsCraft = false;  // carrier +0x300 == craft
            int carrierTeam = -1;
            int userTeam = -3;
        };

        // True while the craft hangs from the player's tug: its AI step is
        // skipped (orders stay queued) and its controls are zeroed. It ends by
        // itself on the first step after the drop.
        inline bool CarriedAiHeld(const CarriedQuery& q)
        {
            return q.optionOn && q.singlePlayer && q.readOk && !q.craftIsUser && q.processIsCrafts &&
                   q.carrierIsTug && q.carrierHoldsCraft && q.carrierTeam > 0 &&
                   q.carrierTeam == q.userTeam;
        }
    }

    // Rule for OpenShim's tuggable-building ODF keys (src/patches/
    // pond_class_label.cpp, TuggableBuildingCtorHook). A tug can carry a
    // building only while its hitch (Building +0x220) is set; stock
    // Tug::GetCommand reads that field. Three things can set it:
    // - stock Building::Building, for the hardcoded ODF `abstor` (untouched);
    // - EXU `exu.SetPortable(h, true)` from a mission script, the same field
    //   `exu.IsPortable(h)` reads (EXU optional: without it nothing sets it);
    // - OpenShim, after construction, for an ODF with
    //   `[BuildingClass] tuggable = 1`.
    // OpenShim only ever sets the hitch, never clears it, so the first two
    // keep working everywhere. This rule decides the third one: always in
    // single player, but in a network game only when the ODF also says
    // `tuggableInMultiplayer = 1` (default 0). Both keys are inherited from
    // the ODF's parent like other BuildingClass keys.
    namespace TuggableBuildingPolicy
    {
        inline bool OpenShimSetsHitch(bool odfTuggable,
                                      bool odfTuggableInMultiplayer,
                                      bool singlePlayer)
        {
            if (!odfTuggable)
                return false;
            return singlePlayer || odfTuggableInMultiplayer;
        }
    }
}
