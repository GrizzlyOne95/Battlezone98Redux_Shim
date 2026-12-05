// career_screen.cpp
// BZR Open Shim - the Career shell screen: what career_stats.cfg has recorded,
// on a screen built like the stock ones (shell_screens.cpp). The title menu's
// CAREER button (bzr_options_ui.cpp) asks the shell for it; Back and Esc pop
// it like any stock screen.
//
// The panel art is resources/ui/custom_widgets/osh_career_center.png, painted
// by mkscreens.py. Its title plate and four boxes are the layout contract with
// the constants below; change both together. The boxes carry no baked-in text,
// so the fourth box (KILLS BY TYPE, two columns of five rows) sits in the same
// painted rectangle as the others and the art is unchanged.

#include "career_accuracy_policy.h"
#include "bzr_hooks_internal.h"
#include "bzr_options_ui.h"
#include "openshim_layout.h"
#include "career_kill_class.h"
#include "openshim_l10n_text.h"
#include "patcher.h"
#include "shell_screens.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <unordered_set>

using BZROpenShim::L10n::ShimText;

namespace BZROpenShim
{
    namespace
    {
        namespace Shell = ShellScreens;

        constexpr const char* kCareerPanelTexture = "osh_career_center.png";

        // mkscreens.py CAREER_LAYOUT.
        constexpr Shell::Rect kTitleRect = { 470.0f, 132.0f, 500.0f, 56.0f };
        constexpr Shell::Rect kBoxRects[] = {
            { 244.0f, 238.0f, 464.0f, 300.0f },
            { 732.0f, 238.0f, 464.0f, 300.0f },
            { 244.0f, 566.0f, 464.0f, 300.0f },
            { 732.0f, 566.0f, 464.0f, 300.0f },
        };
        constexpr float kBoxHeaderH = 44.0f;   // painted header band
        constexpr float kBoxPadX = 28.0f;
        constexpr float kRowTop = 62.0f;       // first row, below the header band
        constexpr float kRowH = 46.0f;
        constexpr float kValueW = 150.0f;
        constexpr float kColumnValueW = 64.0f;  // value column inside a two-column box
        constexpr size_t kRowsPerBox = 5;

        // The stock top-corner Back button: Options builds its Back as
        // (0, 0, 342, 77) with the topcorner skin and a 28-unit caption inset.
        constexpr Shell::Rect kBackRect = { 0.0f, 0.0f, 342.0f, 77.0f };
        constexpr float kBackTextOffset = 28.0f;

        // ------------------------------------------------------------------
        // career_stats.cfg reader
        // ------------------------------------------------------------------
        //
        // The file is the flat "key=value" document bzr_hooks.cpp writes. Keys
        // are namespaced per profile (profile.<key>.career.totalKills and so
        // on). Values are summed across profiles: an install normally has one,
        // and summing is the honest answer when it has more rather than
        // silently picking whichever came first.
        // The nine named kill categories, in CareerKillClass::Category order;
        // "other" is derived on the screen, never read from the file.
        constexpr size_t kNamedKillClasses = 9;

        struct CareerTotals
        {
            bool fileFound = false;
            int profiles = 0;
            long long totalKills = 0;
            long long totalDeaths = 0;
            long long spKills = 0;
            long long spDeaths = 0;
            long long mpKills = 0;
            long long mpDeaths = 0;
            long long missionsPlayed = 0;
            long long spMissions = 0;
            long long mpMatches = 0;
            long long shotsFired = 0;
            long long shotsHit = 0;
            long long sniperKills = 0;
            long long killsByClass[kNamedKillClasses] = {};
            int missionsRecorded = 0;
        };

        std::filesystem::path GetCareerStatsPath()
        {
            // Player data stays in the game root, not beside openshim.ini.
            return Layout::GameRoot() / "career_stats.cfg";
        }

        void ReadCareerTotals(CareerTotals& out)
        {
            out = CareerTotals{};

            std::ifstream input(GetCareerStatsPath());
            if (!input.is_open())
                return;
            out.fileFound = true;

            std::unordered_set<std::string> profileKeys;
            std::unordered_set<std::string> missionKeys;

            std::string line;
            while (std::getline(input, line))
            {
                const size_t split = line.find('=');
                if (split == std::string::npos || split == 0)
                    continue;
                std::string key = line.substr(0, split);
                const long long value = std::atoll(line.c_str() + split + 1);

                if (key.rfind("profile.", 0) != 0)
                    continue;

                const size_t profileEnd = key.find('.', sizeof("profile.") - 1);
                if (profileEnd == std::string::npos)
                    continue;
                profileKeys.insert(key.substr(0, profileEnd));

                const std::string tail = key.substr(profileEnd + 1);
                if (tail == "career.totalKills")            out.totalKills += value;
                else if (tail == "career.totalDeaths")      out.totalDeaths += value;
                else if (tail == "career.spKills")          out.spKills += value;
                else if (tail == "career.spDeaths")         out.spDeaths += value;
                else if (tail == "career.mpKills")          out.mpKills += value;
                else if (tail == "career.shotsFired")       out.shotsFired += value;
                else if (tail == "career.shotsHit")         out.shotsHit += value;
                else if (tail == "career.snipes")           out.sniperKills += value;
                else if (tail == "career.mpDeaths")         out.mpDeaths += value;
                else if (tail == "career.missionsPlayed")   out.missionsPlayed += value;
                else if (tail == "career.spMissionsPlayed") out.spMissions += value;
                else if (tail == "career.mpMatchesPlayed")  out.mpMatches += value;
                else if (tail.rfind("career.killsByClass.", 0) == 0)
                {
                    const std::string classKey = tail.substr(sizeof("career.killsByClass.") - 1);
                    for (size_t c = 0; c < kNamedKillClasses; ++c)
                    {
                        if (classKey == CareerKillClass::KillClassKey(static_cast<CareerKillClass::Category>(c)))
                            out.killsByClass[c] += value;
                    }
                }
                else if (tail.rfind("mission.", 0) == 0)
                {
                    const size_t nameEnd = tail.find('.', sizeof("mission.") - 1);
                    if (nameEnd != std::string::npos)
                        missionKeys.insert(tail.substr(0, nameEnd));
                }
            }

            out.profiles = static_cast<int>(profileKeys.size());
            out.missionsRecorded = static_cast<int>(missionKeys.size());
        }

        std::string FormatRatio(long long kills, long long deaths)
        {
            if (deaths <= 0)
                return kills > 0 ? ShimText("openshim_ui:career_perfect", "perfect") : "-";
            char buffer[32] = {};
            _snprintf_s(buffer, _TRUNCATE, "%.2f",
                        static_cast<double>(kills) / static_cast<double>(deaths));
            return buffer;
        }

        // One box of the page: a title in the painted header band and up to
        // kRowsPerBox caption/value rows. Captions and values are separate
        // labels on fixed columns so the numbers line up; the font is
        // proportional, so padding one string with spaces aligns nothing.
        struct CareerRow
        {
            std::string caption;
            std::string value;
        };
        struct CareerBox
        {
            std::string title;
            CareerRow rows[kRowsPerBox];
            // Optional second column (KILLS BY TYPE): when columns2 is set the
            // box is drawn as two equal columns, rows[] left and rows2[] right.
            bool columns2 = false;
            CareerRow rows2[kRowsPerBox];
        };

        void BuildCareerBoxes(CareerBox (&boxes)[4])
        {
            // Tracking off: show no recorded totals, only a notice. The file may
            // hold old data; it is neither read nor shown.
            if (!Hooks::IsCareerStatsTrackingEnabled())
            {
                boxes[0].title = ShimText("openshim_ui:career_overall", "OVERALL");
                boxes[1].title = ShimText("openshim_ui:career_single_player", "SINGLE PLAYER");
                boxes[2].title = ShimText("openshim_ui:career_multiplayer", "MULTIPLAYER");
                boxes[3].title = ShimText("openshim_ui:career_kills_by_type", "KILLS BY TYPE");
                boxes[0].rows[0] = { ShimText("openshim_ui:career_tracking_off", "Stats tracking is off."), "" };
                boxes[0].rows[2] = { ShimText("openshim_ui:career_tracking_off_how1", "Turn it on: OpenShim Options,"), "" };
                boxes[0].rows[3] = { ShimText("openshim_ui:career_tracking_off_how2", "System, Career Stats (restart)."), "" };
                return;
            }

            CareerTotals t;
            ReadCareerTotals(t);
            const auto num = [](long long v) { return std::to_string(v); };

            boxes[0].title = ShimText("openshim_ui:career_overall", "OVERALL");
            boxes[0].rows[0] = { ShimText("openshim_ui:career_kills", "Kills"), num(t.totalKills) };
            boxes[0].rows[1] = { ShimText("openshim_ui:career_deaths", "Deaths"), num(t.totalDeaths) };
            boxes[0].rows[2] = { ShimText("openshim_ui:career_kill_death", "Kill / death"), FormatRatio(t.totalKills, t.totalDeaths) };

            boxes[1].title = ShimText("openshim_ui:career_single_player", "SINGLE PLAYER");
            boxes[1].rows[0] = { ShimText("openshim_ui:career_kills", "Kills"), num(t.spKills) };
            boxes[1].rows[1] = { ShimText("openshim_ui:career_deaths", "Deaths"), num(t.spDeaths) };
            // career.spMissionsPlayed is written only by the OpenShim career
            // layer; career.missionsPlayed predates it and is what every record
            // written before this feature shipped actually carries. Preferring
            // the specific key and falling back to the general one is why an
            // existing install reads its real total instead of a flat zero.
            boxes[1].rows[2] = { ShimText("openshim_ui:career_missions_played", "Missions played"), num(t.spMissions > 0 ? t.spMissions : t.missionsPlayed) };

            boxes[2].title = ShimText("openshim_ui:career_multiplayer", "MULTIPLAYER");
            boxes[2].rows[0] = { ShimText("openshim_ui:career_kills", "Kills"), num(t.mpKills) };
            boxes[2].rows[1] = { ShimText("openshim_ui:career_deaths", "Deaths"), num(t.mpDeaths) };
            boxes[2].rows[2] = { ShimText("openshim_ui:career_matches_played", "Matches played"), num(t.mpMatches) };

            boxes[3].title = ShimText("openshim_ui:career_kills_by_type", "KILLS BY TYPE");
            if (!t.fileFound)
            {
                boxes[3].rows[0] = { ShimText("openshim_ui:career_no_record", "No record yet."), "" };
                boxes[3].rows[1] = { ShimText("openshim_ui:career_no_record2", "Kills, deaths and missions"), "" };
                boxes[3].rows[2] = { ShimText("openshim_ui:career_no_record3", "are recorded as you play."), "" };
                boxes[3].rows[4] = { ShimText("openshim_ui:career_off_switch", "Off switch: OpenShim Options, System."), "" };
                return;
            }
            boxes[0].rows[3] = { ShimText("openshim_ui:career_accuracy", "Accuracy"),
                                 CareerAccuracy::FormatAccuracy(t.shotsFired, t.shotsHit) };
            boxes[0].rows[4] = { ShimText("openshim_ui:career_sniper_kills", "Sniper kills"), num(t.sniperKills) };
            // Five rows a box and OVERALL is full: the mission and profile
            // counts sit under the single- and multiplayer figures.
            boxes[1].rows[3] = { ShimText("openshim_ui:career_distinct_missions", "Distinct missions"), num(t.missionsRecorded) };
            if (t.profiles > 1)
                boxes[2].rows[3] = { ShimText("openshim_ui:career_profiles_combined", "Profiles combined"), num(t.profiles) };

            // "Other" is whatever the total holds beyond the nine named
            // categories: kills recorded before this feature existed and kills
            // whose victim could not be classified.
            long long named = 0;
            for (long long v : t.killsByClass)
                named += v;
            const long long other = t.totalKills > named ? t.totalKills - named : 0;
            boxes[3].columns2 = true;
            boxes[3].rows[0] = { ShimText("openshim_ui:career_class_pilots", "Pilots"), num(t.killsByClass[0]) };
            boxes[3].rows[1] = { ShimText("openshim_ui:career_class_tanks", "Tanks"), num(t.killsByClass[1]) };
            boxes[3].rows[2] = { ShimText("openshim_ui:career_class_fighters", "Fighters"), num(t.killsByClass[2]) };
            boxes[3].rows[3] = { ShimText("openshim_ui:career_class_scouts", "Scouts"), num(t.killsByClass[3]) };
            boxes[3].rows[4] = { ShimText("openshim_ui:career_class_bombers", "Bombers"), num(t.killsByClass[4]) };
            boxes[3].rows2[0] = { ShimText("openshim_ui:career_class_turrets", "Turrets"), num(t.killsByClass[5]) };
            boxes[3].rows2[1] = { ShimText("openshim_ui:career_class_artillery", "Artillery"), num(t.killsByClass[6]) };
            boxes[3].rows2[2] = { ShimText("openshim_ui:career_class_support", "Support"), num(t.killsByClass[7]) };
            boxes[3].rows2[3] = { ShimText("openshim_ui:career_class_buildings", "Buildings"), num(t.killsByClass[8]) };
            boxes[3].rows2[4] = { ShimText("openshim_ui:career_class_other", "Other"), num(other) };
        }

        void __cdecl OnCareerBackClicked()
        {
            Shell::Back(Shell::LiveScreen(Shell::kCareerScreenId));
        }

        bool BuildCareerScreen(void* screen)
        {
            const char* texture =
                Shell::IsTextureDeployed(kCareerPanelTexture) ? kCareerPanelTexture : nullptr;
            if (!texture)
                Log(L"[CAREERUI] %hs is not deployed; Career shows the bare stock background\n",
                    kCareerPanelTexture);

            void* panel = Shell::AddPanel(screen, nullptr, "OpenShimCareer_Overlay",
                                          { 0.0f, 0.0f, 1440.0f, 1080.0f }, texture);
            if (!panel)
                return false;

            Shell::AddLabel(panel, panel, "OpenShimCareer_Title", kTitleRect, ShimText("openshim_ui:career_title", "CAREER"),
                            Shell::kTitleLabelFlags);

            CareerBox boxes[4];
            BuildCareerBoxes(boxes);
            char name[64] = {};
            for (size_t b = 0; b < 4; ++b)
            {
                const Shell::Rect& box = kBoxRects[b];
                _snprintf_s(name, _TRUNCATE, "OpenShimCareer_Box%zu", b);
                Shell::AddLabel(panel, panel, name,
                                { box.x + kBoxPadX, box.y + 4.0f, box.w - 2.0f * kBoxPadX, kBoxHeaderH - 6.0f },
                                boxes[b].title.c_str());

                const size_t columns = boxes[b].columns2 ? 2 : 1;
                const float innerW = box.w - 2.0f * kBoxPadX;
                const float columnW = innerW / static_cast<float>(columns);
                const float valueW = boxes[b].columns2 ? kColumnValueW : kValueW;
                for (size_t c = 0; c < columns; ++c)
                {
                    const float columnX = box.x + kBoxPadX + columnW * static_cast<float>(c);
                    for (size_t r = 0; r < kRowsPerBox; ++r)
                    {
                        const CareerRow& row = c == 0 ? boxes[b].rows[r] : boxes[b].rows2[r];
                        if (row.caption.empty())
                            continue;
                        const float y = box.y + kRowTop + kRowH * static_cast<float>(r);
                        _snprintf_s(name, _TRUNCATE, "OpenShimCareer_Cap%zu_%zu_%zu", b, c, r);
                        Shell::AddLabel(panel, panel, name,
                                        { columnX, y, columnW - valueW, kRowH },
                                        row.caption.c_str());
                        if (row.value.empty())
                            continue;
                        _snprintf_s(name, _TRUNCATE, "OpenShimCareer_Val%zu_%zu_%zu", b, c, r);
                        Shell::AddLabel(panel, panel, name,
                                        { columnX + columnW - valueW, y, valueW, kRowH },
                                        row.value.c_str());
                    }
                }
            }

            return Shell::AddButton(panel, nullptr, "OpenShimCareer_Back", kBackRect, ShimText("openshim_ui:back", "Back"),
                                    Shell::kSkinTopCorner, 1.0f, kBackTextOffset,
                                    &OnCareerBackClicked) != nullptr;
        }
    }

    bool RegisterCareerScreen()
    {
        static const bool registered = Shell::RegisterScreen({
            Shell::kCareerScreenId, "Career", &BuildCareerScreen, nullptr });
        return registered;
    }
}
