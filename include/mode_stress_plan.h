#pragma once
// mode_stress_plan.h
// BZR Open Shim - the plan-file parser of the mode-transition stress driver
// (src/patches/mode_stress_driver.cpp). Pure C++17 so the Linux test lane
// builds it (tests/mode_stress_plan_tests.cpp).
//
// One step per line; '#' starts a comment; blank lines are skipped:
//
//   mission <file.bzn> <seconds> [campaign]  ; campaign-mode load (optional
//                                             ; campaign id, e.g. cr_campaign)
//   ia <file.bzn> <seconds>                  ; Instant Action load
//   luacheck <file.bzn> <seconds> <tag>      ; Instant Action load of a check
//                                            ; mission whose own Lua prints
//                                            ; "[<tag>] ... PASS" lines; the
//                                            ; runner fails the step without one
//   mp_host <file.bzn> <seconds>             ; host a one-player LAN game in this
//                                            ; process (OpenShim no-sign-in host)
//   shell <seconds>                          ; idle on the main menu
//   ui <screen> <seconds>                    ; open an OpenShim shell screen and
//                                            ; click each registered control
//                                            ; through the stock mouse dispatch
//   qsave <seconds>                          ; QuickSave the running mission, then
//                                            ; hold <seconds>
//   qload <seconds>                          ; QuickLoad Save\quick.sav, wait for
//                                            ; the reload, then hold <seconds>
//   display <cycles>                         ; post Alt+Enter to the game window
//                                            ; twice per cycle (1-100), so it ends
//                                            ; in the mode it started in
//   loop <n>                                 ; run the whole list n times
//
// luacheck is an ia step to the driver (kind InstantAction, checkTag set):
// the mission's own script runs the check (e.g. an EXU tests/runtime script),
// and Run-BZRModeStress.ps1 reads the tag from the plan and asserts on it.
// <tag> is 1-31 letters, digits, _ or -.
//
// qsave and qload come only right after a mission, ia, luacheck, qsave or
// qload step, or a display step inside such a chain: the mission step before
// them does not leave, and the last of the chain leaves the mission as a
// mission step does. A display step anywhere else runs on the main menu
// (after an mp_host step too, which leaves first); Step::inMission says which.
//
// <seconds> counts from "ready" (the sim loop running) for mission/ia, from
// "saved" for qsave and "reloaded" for qload, and from the main menu for shell. For ui it is the step's time limit, from
// "begin" until it is back on the main menu; <screen> names a row of the
// driver's UI registry (mode_stress_driver.cpp, e.g. campaign_reset), which
// the driver checks when it loads the plan. display has no hold time: the
// driver waits a few seconds after each Alt+Enter, and fails the step when the
// window mode did not change or the mission or main menu it ran on was lost.
// Fail-closed: any bad line rejects the plan.

#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace BZROpenShim
{
namespace ModeStress
{
    enum class StepKind
    {
        Mission,
        InstantAction,
        MpHost,
        Shell,
        Ui,
        QuickSave,
        QuickLoad,
        Display,
    };

    struct Step
    {
        StepKind kind = StepKind::Shell;
        std::string arg;       // bzn name or ui screen id; empty for shell
        std::string campaign;  // mission only; empty = leave the current one
        std::string checkTag;  // luacheck only (kind InstantAction); empty otherwise
        uint32_t seconds = 0;
        uint32_t cycles = 0;     // display only
        bool inMission = false;  // qsave/qload always; display inside a chain
        int line = 0;
    };

    struct Plan
    {
        std::vector<Step> steps;
        uint32_t loops = 1;
    };

    struct ParseResult
    {
        bool ok = false;
        Plan plan;
        int errorLine = 0;
        std::string error;
    };

    // Widened to 64 chars (63 + NUL) by LongMapNameFix (#1671); IaLaunch
    // checks Hooks::QueuedLoadNameBufferCapacity() at runtime so plans with
    // >15-char names fail closed if the widened buffer is not active.
    inline constexpr size_t kMaxBznChars = 63;
    inline constexpr size_t kMaxCampaignChars = 63;
    inline constexpr size_t kMaxUiScreenChars = 31;
    inline constexpr size_t kMaxCheckTagChars = 31;
    inline constexpr uint32_t kMaxSeconds = 3600;
    inline constexpr uint32_t kMaxLoops = 100;
    inline constexpr uint32_t kMaxDisplayCycles = 100;
    inline constexpr size_t kMaxSteps = 64;

    inline const char* KindName(StepKind kind)
    {
        switch (kind)
        {
        case StepKind::Mission: return "mission";
        case StepKind::InstantAction: return "ia";
        case StepKind::MpHost: return "mp_host";
        case StepKind::Shell: return "shell";
        case StepKind::Ui: return "ui";
        case StepKind::QuickSave: return "qsave";
        case StepKind::QuickLoad: return "qload";
        case StepKind::Display: return "display";
        }
        return "?";
    }

    namespace PlanDetail
    {
        inline bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f'; }

        inline std::vector<std::string_view> Tokens(std::string_view line)
        {
            std::vector<std::string_view> out;
            size_t i = 0;
            while (i < line.size())
            {
                while (i < line.size() && IsSpace(line[i]))
                    ++i;
                const size_t start = i;
                while (i < line.size() && !IsSpace(line[i]))
                    ++i;
                if (i > start)
                    out.push_back(line.substr(start, i - start));
            }
            return out;
        }

        inline bool ParseUnsigned(std::string_view text, uint32_t minValue, uint32_t maxValue, uint32_t& out)
        {
            if (text.empty() || text.size() > 9)
                return false;
            uint32_t value = 0;
            for (const char c : text)
            {
                if (c < '0' || c > '9')
                    return false;
                value = value * 10u + static_cast<uint32_t>(c - '0');
            }
            if (value < minValue || value > maxValue)
                return false;
            out = value;
            return true;
        }

        inline bool IsNameChar(char c)
        {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '_' || c == '-';
        }

        inline bool ValidBzn(std::string_view text)
        {
            if (text.size() < 5 || text.size() > kMaxBznChars)
                return false;
            const std::string_view ext = text.substr(text.size() - 4);
            if (ext[0] != '.' || (ext[1] | 0x20) != 'b' || (ext[2] | 0x20) != 'z' || (ext[3] | 0x20) != 'n')
                return false;
            for (size_t i = 0; i + 4 < text.size(); ++i)
            {
                if (!IsNameChar(text[i]))
                    return false;
            }
            return true;
        }

        inline bool ValidCampaign(std::string_view text)
        {
            if (text.empty() || text.size() > kMaxCampaignChars)
                return false;
            for (const char c : text)
            {
                if (!IsNameChar(c))
                    return false;
            }
            return true;
        }
    }

    inline ParseResult ParsePlan(std::string_view text)
    {
        using namespace PlanDetail;
        ParseResult result;
        bool sawLoop = false;
        int lineNumber = 0;
        auto fail = [&](const std::string& why) {
            result.ok = false;
            result.errorLine = lineNumber;
            result.error = why;
            result.plan = Plan{};
            return result;
        };

        // The previous step leaves a single-player mission running for this one.
        auto continuesMission = [&]() {
            if (result.plan.steps.empty())
                return false;
            const Step& last = result.plan.steps.back();
            return last.kind == StepKind::Mission || last.kind == StepKind::InstantAction || last.inMission;
        };

        size_t pos = 0;
        while (pos <= text.size())
        {
            const size_t end = text.find('\n', pos);
            std::string_view line = text.substr(pos, end == std::string_view::npos ? std::string_view::npos : end - pos);
            pos = end == std::string_view::npos ? text.size() + 1 : end + 1;
            ++lineNumber;

            const size_t hash = line.find('#');
            if (hash != std::string_view::npos)
                line = line.substr(0, hash);
            const std::vector<std::string_view> tok = Tokens(line);
            if (tok.empty())
                continue;

            const std::string_view kind = tok[0];
            Step step;
            step.line = lineNumber;
            if (kind == "loop")
            {
                if (sawLoop)
                    return fail("loop given twice");
                if (tok.size() != 2 || !ParseUnsigned(tok[1], 1, kMaxLoops, result.plan.loops))
                    return fail("loop takes one count 1-100");
                sawLoop = true;
                continue;
            }
            if (kind == "shell")
            {
                step.kind = StepKind::Shell;
                if (tok.size() != 2 || !ParseUnsigned(tok[1], 0, kMaxSeconds, step.seconds))
                    return fail("shell takes <seconds> 0-3600");
            }
            else if (kind == "mission" || kind == "ia")
            {
                const bool mission = kind == "mission";
                step.kind = mission ? StepKind::Mission : StepKind::InstantAction;
                const size_t maxTokens = mission ? 4 : 3;
                if (tok.size() < 3 || tok.size() > maxTokens)
                    return fail(mission ? "mission takes <file.bzn> <seconds> [campaign]"
                                        : "ia takes <file.bzn> <seconds>");
                if (!ValidBzn(tok[1]))
                    return fail("bad bzn name (letters, digits, _ or -, ending .bzn, at most 15 chars)");
                if (!ParseUnsigned(tok[2], 1, kMaxSeconds, step.seconds))
                    return fail("seconds must be 1-3600");
                step.arg.assign(tok[1].data(), tok[1].size());
                if (tok.size() == 4)
                {
                    if (!ValidCampaign(tok[3]))
                        return fail("bad campaign id (letters, digits, _ or -)");
                    step.campaign.assign(tok[3].data(), tok[3].size());
                }
            }
            else if (kind == "luacheck")
            {
                step.kind = StepKind::InstantAction;
                if (tok.size() != 4)
                    return fail("luacheck takes <file.bzn> <seconds> <tag>");
                if (!ValidBzn(tok[1]))
                    return fail("bad bzn name (letters, digits, _ or -, ending .bzn, at most 15 chars)");
                if (!ParseUnsigned(tok[2], 1, kMaxSeconds, step.seconds))
                    return fail("seconds must be 1-3600");
                if (tok[3].size() > kMaxCheckTagChars || !ValidCampaign(tok[3]))
                    return fail("bad check tag (letters, digits, _ or -, at most 31 chars)");
                step.arg.assign(tok[1].data(), tok[1].size());
                step.checkTag.assign(tok[3].data(), tok[3].size());
            }
            else if (kind == "mp_host")
            {
                step.kind = StepKind::MpHost;
                if (tok.size() != 3)
                    return fail("mp_host takes <file.bzn> <seconds>");
                if (!ValidBzn(tok[1]))
                    return fail("bad bzn name (letters, digits, _ or -, ending .bzn, at most 15 chars)");
                if (!ParseUnsigned(tok[2], 1, kMaxSeconds, step.seconds))
                    return fail("seconds must be 1-3600");
                step.arg.assign(tok[1].data(), tok[1].size());
            }
            else if (kind == "ui")
            {
                step.kind = StepKind::Ui;
                if (tok.size() != 3)
                    return fail("ui takes <screen> <seconds>");
                if (tok[1].size() > kMaxUiScreenChars || !ValidCampaign(tok[1]))
                    return fail("bad ui screen id (letters, digits, _ or -, at most 31 chars)");
                if (!ParseUnsigned(tok[2], 1, kMaxSeconds, step.seconds))
                    return fail("seconds must be 1-3600");
                step.arg.assign(tok[1].data(), tok[1].size());
            }
            else if (kind == "qsave" || kind == "qload")
            {
                const bool save = kind == "qsave";
                step.kind = save ? StepKind::QuickSave : StepKind::QuickLoad;
                if (tok.size() != 2 || !ParseUnsigned(tok[1], 1, kMaxSeconds, step.seconds))
                    return fail(save ? "qsave takes <seconds> 1-3600" : "qload takes <seconds> 1-3600");
                // Only inside a running single-player mission.
                if (!continuesMission())
                    return fail(save ? "qsave must follow a mission, ia, luacheck, qsave, qload or in-mission display step"
                                     : "qload must follow a mission, ia, luacheck, qsave, qload or in-mission display step");
                step.inMission = true;
            }
            else if (kind == "display")
            {
                step.kind = StepKind::Display;
                if (tok.size() != 2 || !ParseUnsigned(tok[1], 1, kMaxDisplayCycles, step.cycles))
                    return fail("display takes <cycles> 1-100");
                step.inMission = continuesMission();
            }
            else
            {
                return fail("unknown step kind");
            }
            if (result.plan.steps.size() >= kMaxSteps)
                return fail("more than 64 steps");
            result.plan.steps.push_back(step);
        }
        lineNumber = 0;
        if (result.plan.steps.empty())
            return fail("plan has no steps");
        result.ok = true;
        return result;
    }
}
}
