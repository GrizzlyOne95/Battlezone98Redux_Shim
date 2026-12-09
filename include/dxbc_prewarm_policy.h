// dxbc_prewarm_policy.h
// BZR Open Shim - manifest and decisions for the background DXBC prewarm
//
// Copyright (C) 2026 BZR Open Shim contributors
// SPDX-License-Identifier: MIT
//
// Engine-independent so it can be unit-tested. The D3DCompile hook records
// every compile request it sees (source name, defines, entry, target, flags,
// the key it produced and a hash of the raw source). In the shell a worker
// re-reads each source from disk, preprocesses it the same way, and compiles
// only keys the DXBC cache lacks, so a changed shader costs nothing on the
// next mission load. A worker key that the game then does not reproduce marks
// the record Unreproducible and it is never compiled again.
#pragma once

#include "dxbc_cache_policy.h"

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace BZROpenShim
{
    namespace DxbcPrewarm
    {
        constexpr char kManifestHeader[] = "openshim-dxbc-prewarm v1";
        constexpr wchar_t kManifestFileName[] = L"dxbc_prewarm.manifest";
        // A game compile this recent means Ogre is loading programs: stay off
        // the CPU even in the shell.
        constexpr uint64_t kQuietAfterGameCompileMs = 3000;

        enum class State : uint32_t
        {
            Unknown = 0,
            Reproducible = 1,   // the worker's key matched the game's
            Unreproducible = 2, // it did not: never compile this record
        };

        struct Define
        {
            std::string name;
            std::string value;
            bool operator==(const Define& o) const { return name == o.name && value == o.value; }
        };

        struct Record
        {
            // Identity: exactly what the game passed to D3DCompile.
            std::string source;
            std::vector<Define> defines;
            std::string entry;
            std::string target;
            uint32_t flags1 = 0;
            uint32_t flags2 = 0;
            // Last game observation.
            uint64_t lastKey = 0;
            uint64_t rawHash = 0;
            uint32_t rawSize = 0;
            // Worker state.
            std::string path;                  // resolved file on disk (UTF-8)
            std::vector<std::string> includes; // files the last preprocess opened
            uint64_t stamp = 0;                // size+mtime of path+includes when last handled
            uint64_t prewarmKey = 0;           // key the worker compiled, awaiting game confirmation
            uint64_t prewarmRaw = 0;           // raw-source hash the worker compiled it from
            State state = State::Unknown;
        };

        inline uint64_t RawHash(const void* data, size_t size)
        {
            return DxbcCachePolicy::HashBlob(data, size);
        }

        inline uint64_t RequestId(const std::string& source, const std::vector<Define>& defines,
                                  const std::string& entry, const std::string& target,
                                  uint32_t flags1, uint32_t flags2)
        {
            DxbcCachePolicy::Hasher h;
            h.Field(source.data(), source.size());
            h.U32(static_cast<uint32_t>(defines.size()));
            for (const Define& d : defines)
            {
                h.Field(d.name.data(), d.name.size());
                h.Field(d.value.data(), d.value.size());
            }
            h.Field(entry.data(), entry.size());
            h.Field(target.data(), target.size());
            h.U32(flags1);
            h.U32(flags2);
            return h.Value();
        }

        inline uint64_t RequestId(const Record& r)
        {
            return RequestId(r.source, r.defines, r.entry, r.target, r.flags1, r.flags2);
        }

        // Game side: fold one compile into its record. Returns true when the
        // record changed (and so must be saved). `confirmed`/`refuted` report a
        // pending worker key the game just matched or contradicted.
        inline bool ObserveCompile(Record& r, uint64_t key, uint64_t rawHash, uint32_t rawSize,
                                   bool* confirmed = nullptr, bool* refuted = nullptr)
        {
            if (confirmed) *confirmed = false;
            if (refuted) *refuted = false;
            if (r.lastKey == key && r.rawHash == rawHash && r.rawSize == rawSize && r.prewarmKey == 0)
                return false;
            if (r.prewarmKey != 0)
            {
                if (key == r.prewarmKey)
                {
                    r.state = State::Reproducible;
                    if (confirmed) *confirmed = true;
                }
                else if (rawHash == r.prewarmRaw)
                {
                    // The same source text the worker compiled, another key:
                    // the worker's recipe is wrong for this program.
                    r.state = State::Unreproducible;
                    if (refuted) *refuted = true;
                }
                r.prewarmKey = 0;
                r.prewarmRaw = 0;
            }
            if (r.lastKey != key || r.rawHash != rawHash || r.rawSize != rawSize)
                r.stamp = 0; // re-check on the next shell pass
            r.lastKey = key;
            r.rawHash = rawHash;
            r.rawSize = rawSize;
            return true;
        }

        enum class Precheck
        {
            Skip,       // unreproducible, or nothing on disk changed since last handled
            Resolve,    // no usable path yet
            Preprocess, // something changed: read and preprocess
        };

        inline Precheck Plan(const Record& r, bool pathExists, uint64_t currentStamp)
        {
            if (r.state == State::Unreproducible)
                return Precheck::Skip;
            if (r.path.empty() || !pathExists)
                return Precheck::Resolve;
            if (r.stamp != 0 && r.stamp == currentStamp)
                return Precheck::Skip;
            return Precheck::Preprocess;
        }

        enum class Outcome
        {
            Matches,   // disk reproduces the game's own key: already served
            Cached,    // a new key, already in the cache
            Compile,   // a new key missing from the cache
        };

        // `diskRawHash` is the hash of the file as it is now.
        inline Outcome Decide(Record& r, uint64_t diskRawHash, uint64_t diskKey, bool cached)
        {
            if (diskKey == r.lastKey)
            {
                if (diskRawHash == r.rawHash)
                    r.state = State::Reproducible;
                return Outcome::Matches;
            }
            return cached ? Outcome::Cached : Outcome::Compile;
        }

        enum class Gate
        {
            Run,
            Pause, // mission loading/running or the game is compiling: stop this pass
            Stop,  // shutting down
        };

        inline Gate Evaluate(bool stopping, bool shellSeen, bool missionActive,
                             uint64_t nowMs, uint64_t lastGameCompileMs)
        {
            if (stopping)
                return Gate::Stop;
            if (!shellSeen || missionActive)
                return Gate::Pause;
            if (lastGameCompileMs != 0 && nowMs - lastGameCompileMs < kQuietAfterGameCompileMs)
                return Gate::Pause;
            return Gate::Run;
        }

        // ---- manifest text form: one tab-separated record per line ----

        namespace Detail
        {
            inline void Escape(std::string& out, const std::string& s)
            {
                for (char c : s)
                {
                    switch (c)
                    {
                    case '\\': out += "\\\\"; break;
                    case '\t': out += "\\t"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case ';': out += "\\s"; break;
                    case '=': out += "\\e"; break;
                    case '|': out += "\\p"; break;
                    default: out += c; break;
                    }
                }
            }

            inline bool Unescape(const std::string& s, std::string& out)
            {
                out.clear();
                for (size_t i = 0; i < s.size(); ++i)
                {
                    if (s[i] != '\\')
                    {
                        out += s[i];
                        continue;
                    }
                    if (++i >= s.size())
                        return false;
                    switch (s[i])
                    {
                    case '\\': out += '\\'; break;
                    case 't': out += '\t'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 's': out += ';'; break;
                    case 'e': out += '='; break;
                    case 'p': out += '|'; break;
                    default: return false;
                    }
                }
                return true;
            }

            inline std::vector<std::string> Split(const std::string& s, char sep)
            {
                std::vector<std::string> parts;
                size_t start = 0;
                for (;;)
                {
                    const size_t at = s.find(sep, start);
                    parts.push_back(s.substr(start, at == std::string::npos ? std::string::npos : at - start));
                    if (at == std::string::npos)
                        return parts;
                    start = at + 1;
                }
            }

            inline void Hex(std::string& out, uint64_t v)
            {
                char buf[17];
                DxbcCachePolicy::HexName(v, buf);
                out += buf;
            }

            inline bool ParseHex(const std::string& s, uint64_t& v)
            {
                if (s.empty() || s.size() > 16)
                    return false;
                v = 0;
                for (char c : s)
                {
                    v <<= 4;
                    if (c >= '0' && c <= '9') v |= static_cast<uint64_t>(c - '0');
                    else if (c >= 'a' && c <= 'f') v |= static_cast<uint64_t>(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F') v |= static_cast<uint64_t>(c - 'A' + 10);
                    else return false;
                }
                return true;
            }
        }

        // Columns: source, defines (name=value;...), entry, target, flags1,
        // flags2, lastKey, rawHash, rawSize, path, includes (a|b), stamp,
        // prewarmKey, prewarmRaw, state. Numbers are hex.
        inline std::string Serialize(const std::vector<Record>& records)
        {
            using namespace Detail;
            std::string out = kManifestHeader;
            out += '\n';
            for (const Record& r : records)
            {
                Escape(out, r.source);
                out += '\t';
                for (const Define& d : r.defines)
                {
                    Escape(out, d.name);
                    out += '=';
                    Escape(out, d.value);
                    out += ';';
                }
                out += '\t';
                Escape(out, r.entry);
                out += '\t';
                Escape(out, r.target);
                out += '\t';
                Hex(out, r.flags1); out += '\t';
                Hex(out, r.flags2); out += '\t';
                Hex(out, r.lastKey); out += '\t';
                Hex(out, r.rawHash); out += '\t';
                Hex(out, r.rawSize); out += '\t';
                Escape(out, r.path);
                out += '\t';
                for (size_t i = 0; i < r.includes.size(); ++i)
                {
                    if (i)
                        out += '|';
                    Escape(out, r.includes[i]);
                }
                out += '\t';
                Hex(out, r.stamp); out += '\t';
                Hex(out, r.prewarmKey); out += '\t';
                Hex(out, r.prewarmRaw); out += '\t';
                Hex(out, static_cast<uint32_t>(r.state));
                out += '\n';
            }
            return out;
        }

        // A bad header rejects the file; a bad line is dropped (a dropped
        // record is simply re-recorded by the next game compile).
        inline bool Parse(const std::string& text, std::vector<Record>& out)
        {
            using namespace Detail;
            out.clear();
            std::vector<std::string> lines = Split(text, '\n');
            if (lines.empty() || lines[0] != kManifestHeader)
                return false;
            for (size_t li = 1; li < lines.size(); ++li)
            {
                const std::string& line = lines[li];
                if (line.empty())
                    continue;
                const std::vector<std::string> c = Split(line, '\t');
                if (c.size() != 15)
                    continue;
                Record r;
                uint64_t f1 = 0, f2 = 0, size = 0, state = 0;
                bool ok = Unescape(c[0], r.source) && !r.source.empty() &&
                          Unescape(c[2], r.entry) && Unescape(c[3], r.target) &&
                          ParseHex(c[4], f1) && ParseHex(c[5], f2) &&
                          ParseHex(c[6], r.lastKey) && ParseHex(c[7], r.rawHash) &&
                          ParseHex(c[8], size) && Unescape(c[9], r.path) &&
                          ParseHex(c[11], r.stamp) && ParseHex(c[12], r.prewarmKey) &&
                          ParseHex(c[13], r.prewarmRaw) && ParseHex(c[14], state) && state <= 2;
                if (ok && !c[1].empty())
                {
                    std::vector<std::string> defs = Split(c[1], ';');
                    if (!defs.back().empty())
                        ok = false;
                    defs.pop_back();
                    for (size_t i = 0; ok && i < defs.size(); ++i)
                    {
                        const std::vector<std::string> nv = Split(defs[i], '=');
                        Define d;
                        ok = nv.size() == 2 && Unescape(nv[0], d.name) && !d.name.empty() &&
                             Unescape(nv[1], d.value);
                        if (ok)
                            r.defines.push_back(d);
                    }
                }
                if (ok && !c[10].empty())
                {
                    for (const std::string& inc : Split(c[10], '|'))
                    {
                        std::string path;
                        ok = ok && Unescape(inc, path) && !path.empty();
                        if (ok)
                            r.includes.push_back(path);
                    }
                }
                if (!ok)
                    continue;
                r.flags1 = static_cast<uint32_t>(f1);
                r.flags2 = static_cast<uint32_t>(f2);
                r.rawSize = static_cast<uint32_t>(size);
                r.state = static_cast<State>(state);
                out.push_back(std::move(r));
            }
            return true;
        }
    }
}
