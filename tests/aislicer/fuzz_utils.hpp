// SPDX-License-Identifier: AGPL-3.0-only
// Seeded random JSON and byte mutations for the bounded fuzz tests of the RPC input and the schema
// validation (test_rpc_server.cpp, test_schema.cpp). ctest runs a short pass with a fixed seed;
// AISLICER_FUZZ_SEED and AISLICER_FUZZ_ITERATIONS ask for another seed or a longer run.
#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <random>
#include <string>
#include <utility>

namespace aislicer_fuzz {

inline std::uint64_t env_or(const char* name, std::uint64_t fallback)
{
    const char* v = std::getenv(name);
    return v != nullptr && *v != '\0' ? std::strtoull(v, nullptr, 10) : fallback;
}

class Gen
{
public:
    explicit Gen(std::uint64_t seed) : m_rng(seed) {}

    std::uint64_t below(std::uint64_t n) { return n == 0 ? 0 : m_rng() % n; }
    bool          percent(int p) { return below(100) < std::uint64_t(p); }

    // Text with the characters parsers trip on: quotes, escapes, controls, multibyte UTF-8.
    std::string text(std::size_t max_len)
    {
        static const char* const pieces[] = {"a", "Z", "0", " ", "\"", "\\", "/", "\t", "\x01", "\xC3\xA9", "\xF0\x9F\x98\x80", "{", "]", ":", ",", "\\u0000", "%s", "..", "~"};
        std::string              out;
        const std::size_t        len = below(max_len + 1);
        while (out.size() < len)
            out += pieces[below(sizeof(pieces) / sizeof(pieces[0]))];
        return out;
    }

    nlohmann::json number()
    {
        switch (below(10)) {
        case 0: return 0;
        case 1: return -1;
        case 2: return std::int64_t(1) << 53;
        case 3: return (std::int64_t(1) << 53) + 1;
        case 4: return std::numeric_limits<std::int64_t>::min();
        case 5: return std::numeric_limits<std::uint64_t>::max();
        case 6: return 1e308;
        case 7: return -0.0;
        case 8: return double(below(2000)) / 4.0 - 250.0;
        default: return std::int64_t(below(5000)) - 1000;
        }
    }

    nlohmann::json value(int depth)
    {
        switch (below(depth > 0 ? 7 : 4)) {
        case 0: return nullptr;
        case 1: return percent(50);
        case 2: return number();
        case 3: return text(24);
        case 4:
        case 5: {
            nlohmann::json a = nlohmann::json::array();
            for (std::uint64_t i = below(5); i > 0; --i)
                a.push_back(value(depth - 1));
            return a;
        }
        default: {
            nlohmann::json o = nlohmann::json::object();
            for (std::uint64_t i = below(5); i > 0; --i)
                o[text(8)] = value(depth - 1);
            return o;
        }
        }
    }

    // `s` with a few random byte-level edits: flips, inserts, deletes, duplicated or spliced ranges.
    std::string mutate(std::string s, const std::string& other)
    {
        for (std::uint64_t edits = 1 + below(4); edits > 0; --edits) {
            const std::size_t at = std::size_t(below(s.size() + 1));
            switch (below(6)) {
            case 0:
                if (!s.empty())
                    s[std::min(at, s.size() - 1)] ^= char(1u << below(8));
                break;
            case 1: s.insert(at, 1, char(below(256))); break;
            case 2: s.erase(at, std::size_t(below(8))); break;
            case 3: s.insert(at, s.substr(at, std::size_t(below(16)))); break;
            case 4: s.insert(at, other.substr(std::size_t(below(other.size() + 1)), std::size_t(below(24)))); break;
            default: s.insert(at, text(6)); break;
            }
        }
        return s;
    }

private:
    std::mt19937_64 m_rng;
};

} // namespace aislicer_fuzz
