// save_side_data_policy.h
// BZR Open Shim - the file that keeps objective texts next to a save, and the
// team-switch records (no engine access). See src/patches/save_side_data.cpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace BZROpenShim
{
    namespace SaveSideData
    {
        inline constexpr size_t kMaxObjectives = 10;
        inline constexpr size_t kNameSize = 16;
        inline constexpr size_t kMaxText = 8192;
        inline constexpr char kMagic[8] = { 'O', 'S', 'O', 'B', 'J', 'T', '0', '1' };

        struct ObjectiveText
        {
            uint32_t index = 0; // place in the panel
            std::string name;   // at most kNameSize - 1 characters
            std::string text;
        };

        // Which save the texts belong to. A save that was replaced or edited
        // does not match, and its leftover file is ignored.
        struct SaveId
        {
            uint64_t size = 0;
            uint64_t hash = 0;
            bool operator==(const SaveId& other) const { return size == other.size && hash == other.hash; }
        };

        inline SaveId Identify(const std::string& saveBytes)
        {
            uint64_t hash = 14695981039346656037ull; // FNV-1a
            for (const char c : saveBytes)
            {
                hash ^= static_cast<uint8_t>(c);
                hash *= 1099511628211ull;
            }
            return { saveBytes.size(), hash };
        }

        namespace Detail
        {
            template <typename T>
            void Put(std::string& out, T value)
            {
                char raw[sizeof(T)];
                std::memcpy(raw, &value, sizeof(T));
                out.append(raw, sizeof(T));
            }
            template <typename T>
            bool Take(const std::string& in, size_t& at, T& value)
            {
                if (in.size() - at < sizeof(T))
                    return false;
                std::memcpy(&value, in.data() + at, sizeof(T));
                at += sizeof(T);
                return true;
            }
            inline bool TakeText(const std::string& in, size_t& at, size_t limit, std::string& value)
            {
                uint32_t length = 0;
                if (!Take(in, at, length) || length > limit || in.size() - at < length)
                    return false;
                value.assign(in, at, length);
                at += length;
                return value.find('\0') == std::string::npos;
            }
        }

        inline std::string Encode(const SaveId& id, const std::vector<ObjectiveText>& texts)
        {
            std::string out(kMagic, sizeof(kMagic));
            Detail::Put(out, id.size);
            Detail::Put(out, id.hash);
            Detail::Put(out, static_cast<uint32_t>(texts.size()));
            for (const ObjectiveText& entry : texts)
            {
                Detail::Put(out, entry.index);
                Detail::Put(out, static_cast<uint32_t>(entry.name.size()));
                out += entry.name;
                Detail::Put(out, static_cast<uint32_t>(entry.text.size()));
                out += entry.text;
            }
            return out;
        }

        // False, with `texts` empty, for anything that is not a whole, valid
        // file.
        inline bool Decode(const std::string& in, SaveId& id, std::vector<ObjectiveText>& texts)
        {
            texts.clear();
            size_t at = sizeof(kMagic);
            uint32_t count = 0;
            if (in.size() < at || std::memcmp(in.data(), kMagic, sizeof(kMagic)) != 0 ||
                !Detail::Take(in, at, id.size) || !Detail::Take(in, at, id.hash) ||
                !Detail::Take(in, at, count) || count > kMaxObjectives)
                return false;
            for (uint32_t i = 0; i < count; ++i)
            {
                ObjectiveText entry;
                if (!Detail::Take(in, at, entry.index) || entry.index >= kMaxObjectives ||
                    !Detail::TakeText(in, at, kNameSize - 1, entry.name) ||
                    !Detail::TakeText(in, at, kMaxText, entry.text))
                {
                    texts.clear();
                    return false;
                }
                texts.push_back(entry);
            }
            if (at != in.size())
                texts.clear();
            return at == in.size();
        }

        // The saved text for the entry the panel adds back at `index`.
        inline const char* TextFor(const std::vector<ObjectiveText>& texts, uint32_t index, const char* name)
        {
            for (const ObjectiveText& entry : texts)
                if (entry.index == index && name && std::strncmp(name, entry.name.c_str(), kNameSize) == 0)
                    return entry.text.c_str();
            return nullptr;
        }

        // Units under a MAS Grenade: who switched them, and the team they had.
        struct TeamSwitch
        {
            const void* switcher = nullptr;
            int target = 0;
            int switchedTeam = 0;
            int originalTeam = 0;
        };

        class TeamSwitches
        {
        public:
            // One tick of a switcher: the target's team before and after it.
            void Tick(const void* switcher, int target, int before, int after, int switchedTeam, bool ended)
            {
                if (ended)
                {
                    Remove(switcher);
                    return;
                }
                if (before == switchedTeam || after != switchedTeam || before < 0)
                    return;
                for (TeamSwitch& entry : entries_)
                {
                    if (entry.switcher != switcher)
                        continue;
                    entry = { switcher, target, switchedTeam, before };
                    return;
                }
                entries_.push_back({ switcher, target, switchedTeam, before });
            }

            void Remove(const void* switcher)
            {
                for (size_t i = entries_.size(); i-- > 0;)
                    if (entries_[i].switcher == switcher)
                        entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(i));
            }

            void Clear() { entries_.clear(); }
            // Newest first, so a unit switched twice goes back step by step.
            std::vector<TeamSwitch> NewestFirst() const { return { entries_.rbegin(), entries_.rend() }; }

        private:
            std::vector<TeamSwitch> entries_;
        };
    }
}
