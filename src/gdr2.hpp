// .gdr2, the binary format that Mega Hack and others open directly. one or two bytes for each input
// the layout: https://github.com/maxnut/GDReplayFormat
#pragma once
#include "core.hpp"
#include <bit>
#include <string_view>

namespace genie {

// Our first tick is 0. Mega Hack and xdBot look at the counter of the game after it went up, so that one is 1 for them.
// macros from before this have a "genie" in them with a version below kFormat
inline constexpr int kFirstTick = 1, kFormat = 1;
#ifdef GEODE_COMP_GD_VERSION
inline constexpr int kGameVersion = GEODE_COMP_GD_VERSION;
#else
inline constexpr int kGameVersion = 22081; // tests/core_test.cpp
#endif
inline int tickOffset(std::string_view bot, int version) { return bot == "genie" && version < kFormat ? 0 : kFirstTick; }

// Without the ones that let go of a button nobody holds.
// pressing it again while its held stays: that arms the click again, so it is not the same without it
inline std::vector<Input> withoutIdle(std::vector<Input> const& inputs) {
    std::vector<Input> out;
    out.reserve(inputs.size());
    bool held[2][4]{};
    for (auto& i : inputs) {
        if (!i.down && !held[i.p2][i.button & 3]) continue;
        held[i.p2][i.button & 3] = i.down;
        out.push_back(i);
    }
    return out;
}

namespace gdr2 {

struct Writer {
    std::string out;
    void number(uint64_t v) {
        for (; v > 127; v >>= 7) out += static_cast<char>(v | 128);
        out += static_cast<char>(v);
    }
    void big(uint64_t v, int bytes) { while (bytes--) out += static_cast<char>(v >> bytes * 8); }
    void text(std::string const& s) { number(s.size()), out += s; }
};

struct Reader { // files come from strangers, so every read checks what is left
    std::string_view in;
    bool bad = false;
    uint64_t number() {
        uint64_t v = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            if (in.empty()) break;
            auto const b = static_cast<uint8_t>(in[0]);
            in.remove_prefix(1);
            v |= static_cast<uint64_t>(b & 127) << shift;
            if (b < 128) return v;
        }
        return bad = true, 0;
    }
    uint64_t big(int bytes) {
        uint64_t v = 0;
        for (char c : take(bytes)) v = v << 8 | static_cast<uint8_t>(c);
        return v;
    }
    std::string_view take(uint64_t n) {
        if (n > in.size()) return bad = true, std::string_view{};
        auto const s = in.substr(0, n);
        in.remove_prefix(n);
        return s;
    }
};

// our own part, others skip it
inline std::string extra(Macro const& m) {
    Writer w;
    w.number(m.legacy), w.number(m.seed), w.number(m.path.size());
    std::array<int64_t, 4> last{};
    for (auto& point : m.path) for (int k = 0; k < 4; k++) { // tenths, just how much it changed
        int64_t const v = std::llround(point[k] * 10.), by = v - std::exchange(last[k], v);
        w.number(static_cast<uint64_t>(by) << 1 ^ static_cast<uint64_t>(by >> 63));
    }
    return w.out;
}

inline std::string write(Macro const& m) {
    auto const inputs = withoutIdle(m.inputs);
    bool const platformer = std::any_of(inputs.begin(), inputs.end(), [](auto& i) { return i.button != 1; });
    Writer w;
    w.out = "GDR";
    w.number(2), w.text("") /* no extras per input */, w.text("") /* author */, w.text("") /* description */;
    w.big(std::bit_cast<uint32_t>(static_cast<float>(inputs.empty() ? 0 : (inputs.back().frame + kFirstTick) / m.tps)), 4);
    w.number(kGameVersion);
    w.big(std::bit_cast<uint64_t>(m.tps), 8);
    w.number(m.seed & 0x7fffffff), w.number(0) /* coins */, w.number(0) /* ldm */, w.number(platformer);
    w.text("genie"), w.number(kFormat);
    w.number(static_cast<uint32_t>(std::max(0, m.levelID))), w.text(m.level);
    w.text(extra(m));
    w.number(0); // deaths
    w.number(inputs.size()), w.number(std::count_if(inputs.begin(), inputs.end(), [](auto& i) { return !i.p2; }));
    for (bool p2 : {false, true}) {
        int last = 0;
        for (auto& i : inputs) if (i.p2 == p2) {
            int const at = i.frame + kFirstTick;
            auto const by = static_cast<uint64_t>(at - std::exchange(last, at));
            w.number(platformer ? by << 3 | static_cast<uint64_t>(i.button) << 1 | i.down : by << 1 | i.down);
        }
    }
    return std::move(w.out);
}

// nullptr = fine, otherwise whats wrong with it
inline char const* read(std::string_view data, Macro& m) {
    Reader r{data};
    char const* const broken = "This file is broken or not a GDR macro";
    if (r.take(3) != "GDR" || r.number() != 2) return broken;
    bool const tagged = !r.take(r.number()).empty();
    r.take(r.number()), r.take(r.number()), r.big(4), r.number();
    m.tps = std::bit_cast<double>(r.big(8));
    m.seed = r.number(), r.number(), r.number();
    bool const platformer = r.number();
    auto const bot = r.take(r.number());
    int const version = static_cast<int>(r.number());
    m.levelID = static_cast<int>(r.number());
    m.level = r.take(r.number());
    auto const own = r.take(r.number());
    for (auto n = r.number(); n-- && !r.bad;) r.number();
    auto const count = r.number(), first = r.number();
    if (r.bad || count > r.in.size() || first > count) return broken;
    if (!(m.tps >= 1 && m.tps <= kMaxTps)) return "The macro has an invalid framerate";
    int const offset = tickOffset(bot, version);
    m.inputs.reserve(count);
    uint64_t at = 0;
    for (uint64_t i = 0; i < count; i++) {
        if (i == first) at = 0;
        auto const v = r.number();
        at += v >> (platformer ? 3 : 1);
        int const button = platformer ? v >> 1 & 3 : 1;
        if (tagged) r.take(r.number());
        if (r.bad) return broken;
        if (at > 0x7fffffff || !button) return "The macro contains an invalid input";
        m.inputs.push_back({std::max(0, static_cast<int>(at) - offset), button, i >= first, (v & 1) != 0});
    }
    m.sort();
    if (bot == "genie" && version >= kFormat) {
        Reader o{own};
        m.legacy = o.number(), m.seed = o.number();
        std::array<int64_t, 4> now{};
        for (auto n = o.number(); n-- && !o.bad;) {
            for (auto& v : now) { auto const by = o.number(); v += static_cast<int64_t>(by >> 1 ^ (~(by & 1) + 1)); }
            if (!o.bad) m.path.push_back({now[0] / 10.f, now[1] / 10.f, now[2] / 10.f, now[3] / 10.f});
        }
    }
    return nullptr;
}

} // namespace gdr2
} // namespace genie
