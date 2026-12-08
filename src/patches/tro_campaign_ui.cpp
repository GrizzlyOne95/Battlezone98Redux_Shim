// Restores TRO 1.3 faction campaign screens in BZR:
//   - Black Dog & CRA mission victory screens (osh_bd_win.png / osh_ch_win.png,
//     or mod overrides bd_win.png / ch_win.png) on cUI_MissionSuccess.
//   - Black Dog & CRA mission failure screens (osh_bd_fail.png / osh_ch_fail.png,
//     or mod overrides bd_fail.png / ch_fail.png) on cUI_MissionFailed.
//   - Black Dog & CRA briefing frames (msnbrfbd_center.png / msnbrfch_center.png)
//     when provided by an active mod on cUI_Mission.
#include "tro_campaign_ui.h"
#include "campaign_manifest_id.h"
#include "bzr_string.h"
#include "hook_engine.h"
#include "ogre_runtime.h"
#include "shell_screens.h"
#include "shim_log.h"

#include <Windows.h>
#include <string>

namespace BZROpenShim
{
    namespace
    {
        using SetTextureFn = void(__thiscall*)(void* view, const char* textureName);
        using GetRgmSingletonFn = void*(__cdecl*)();
        using RgmResourceExistsFn = bool(__thiscall*)(void* rgm, const std::string& filename);

        SetTextureFn g_SetTexture = nullptr;
        const BzrString* g_CurrentCampaign = nullptr;
        const BzrString* g_BlackDogCampaign = nullptr;
        const BzrString* g_ChineseCampaign = nullptr;
        bool g_Resolved = false;
        bool g_ResolveOk = false;

        GetRgmSingletonFn g_GetRgm = nullptr;
        RgmResourceExistsFn g_RgmExists = nullptr;
        bool g_OgreResolved = false;

        bool ResolveOnce()
        {
            if (g_Resolved)
                return g_ResolveOk;
            g_Resolved = true;

            uint32_t setTex = 0;
            uint32_t cur = 0;
            uint32_t bd = 0;
            uint32_t ch = 0;
            const HookEngine::EngineRow rows[] = {
                { "SetTextureOff", &setTex },
                { "CampaignKeyCurrent", &cur },
                { "CampaignKeyBlackDogs", &bd },
                { "CampaignKeyChinese", &ch },
            };
            if (!HookEngine::BindEngineRows("TroCampaignUi", rows))
            {
                LogShimA(LogLevel::Warn, "TroCampaignUi",
                    "engine row bind failed; TRO screens stay stock");
                return false;
            }

            g_SetTexture = reinterpret_cast<SetTextureFn>(static_cast<uintptr_t>(setTex));
            g_CurrentCampaign = reinterpret_cast<const BzrString*>(static_cast<uintptr_t>(cur));
            g_BlackDogCampaign = reinterpret_cast<const BzrString*>(static_cast<uintptr_t>(bd));
            g_ChineseCampaign = reinterpret_cast<const BzrString*>(static_cast<uintptr_t>(ch));
            g_ResolveOk = true;
            return true;
        }

        bool EnsureOgreResourceApi()
        {
            if (g_OgreResolved)
                return g_GetRgm != nullptr && g_RgmExists != nullptr;
            g_OgreResolved = true;
            g_GetRgm = reinterpret_cast<GetRgmSingletonFn>(OgreRuntime::ResolveExport(
                "?getSingletonPtr@ResourceGroupManager@Ogre@@SAPAV12@XZ"));
            g_RgmExists = reinterpret_cast<RgmResourceExistsFn>(OgreRuntime::ResolveExport(
                "?resourceExistsInAnyGroup@ResourceGroupManager@Ogre@@QAE_NABV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z"));
            return g_GetRgm != nullptr && g_RgmExists != nullptr;
        }

        void* GetRgmRaw()
        {
            __try
            {
                return g_GetRgm();
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        bool OgreResourceExistsRaw(void* rgm, const std::string* name)
        {
            __try
            {
                return g_RgmExists(rgm, *name);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool OgreResourceExists(const char* filename)
        {
            if (!filename || !filename[0])
                return false;
            if (!EnsureOgreResourceApi())
                return false;
            void* rgm = GetRgmRaw();
            if (!rgm)
                return false;
            const std::string name(filename);
            return OgreResourceExistsRaw(rgm, &name);
        }

        bool TryReadCampaignString(const BzrString* s, char* out, size_t outCap)
        {
            if (!s || !out || outCap == 0)
                return false;
            __try
            {
                const char* data = BzrStringData(s);
                if (!data || s->size >= outCap)
                    return false;
                std::memcpy(out, data, s->size);
                out[s->size] = '\0';
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                out[0] = '\0';
                return false;
            }
        }

        TroCampaignFaction GetActiveTroFaction()
        {
            char cur[64] = {};
            char bd[64] = {};
            char ch[64] = {};
            if (!TryReadCampaignString(g_CurrentCampaign, cur, sizeof(cur)))
                return TroCampaignFaction::Other;
            TryReadCampaignString(g_BlackDogCampaign, bd, sizeof(bd));
            TryReadCampaignString(g_ChineseCampaign, ch, sizeof(ch));
            TroCampaignFaction faction = ClassifyTroCampaign(cur, bd, ch);
            const char* source = "stock key";
            if (faction == TroCampaignFaction::Other)
            {
                // Custom campaigns opt in with [WORKSHOP] campaignFaction.
                char declared[32] = {};
                if (CampaignManifestId::TryGetCampaignFaction(cur, declared, sizeof(declared)))
                {
                    faction = ParseTroCampaignFaction(declared);
                    source = "campaignFaction";
                }
            }
            static std::string s_LastLogged;
            const std::string logKey = std::string(cur) + "|" + std::to_string(static_cast<int>(faction));
            if (logKey != s_LastLogged)
            {
                s_LastLogged = logKey;
                LogShimA(LogLevel::Info, "TroCampaignUi", "campaign '%s' -> faction %d (%s)",
                    cur, static_cast<int>(faction), faction == TroCampaignFaction::Other ? "none" : source);
            }
            return faction;
        }

        void DispatchSetTexture(void* view, TroUiScreen screen, const char* stockTexture)
        {
            if (!g_SetTexture)
                return;

            const TroCampaignFaction faction = GetActiveTroFaction();
            const char* chosen = stockTexture;
            if (faction != TroCampaignFaction::Other)
            {
                ShellScreens::EnsureOpenShimUiResourceLocation();
                chosen = SelectTroScreenTexture(screen, faction, stockTexture, OgreResourceExists);
            }
            g_SetTexture(view, chosen);
        }

        void __fastcall TroMissionSuccessSetTexture(void* view, void* /*edx*/, const char* stockTexture)
        {
            DispatchSetTexture(view, TroUiScreen::MissionSuccess, stockTexture);
        }

        void __fastcall TroMissionFailedSetTexture(void* view, void* /*edx*/, const char* stockTexture)
        {
            DispatchSetTexture(view, TroUiScreen::MissionFailed, stockTexture);
        }

        void __fastcall TroMissionBriefingSetTexture(void* view, void* /*edx*/, const char* stockTexture)
        {
            DispatchSetTexture(view, TroUiScreen::MissionBriefing, stockTexture);
        }
    }

    void* PrepareTroCampaignUiHook(uint32_t callAddress, TroUiScreen screen)
    {
        if (!ResolveOnce())
            return nullptr;
        void* original = HookEngine::ResolveRelCallTarget(callAddress);
        if (reinterpret_cast<uintptr_t>(original) != reinterpret_cast<uintptr_t>(g_SetTexture))
        {
            LogShimA(LogLevel::Warn, "TroCampaignUi",
                "call 0x%08X reaches %p, not SetTextureOff %p; leaving stock screen",
                callAddress, original, reinterpret_cast<void*>(g_SetTexture));
            return nullptr;
        }
        switch (screen)
        {
        case TroUiScreen::MissionSuccess:
            return reinterpret_cast<void*>(&TroMissionSuccessSetTexture);
        case TroUiScreen::MissionFailed:
            return reinterpret_cast<void*>(&TroMissionFailedSetTexture);
        case TroUiScreen::MissionBriefing:
            return reinterpret_cast<void*>(&TroMissionBriefingSetTexture);
        }
        return nullptr;
    }
}
