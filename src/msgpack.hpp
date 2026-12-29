// .gdr files are just the .gdr.json ones packed as MessagePack, so this does the few types those need.
#pragma once
#include <Geode/loader/Mod.hpp>
#include <bit>
#include <functional>

namespace genie::msgpack {

inline void put(std::string& out, uint64_t v, int bytes) {
    while (bytes--) out += static_cast<char>(v >> bytes * 8); // big end first
}

inline void size(std::string& out, size_t n, uint8_t few, uint8_t most, uint8_t big) { // `big` has 16 bits, the one after it 32
    if (n <= most) out += static_cast<char>(few | n);
    else if (n <= 0xffff) put(out, big, 1), put(out, n, 2);
    else put(out, big + 1, 1), put(out, n, 4);
}

inline void text(std::string& out, std::string const& s) {
    if (s.size() > 31 && s.size() <= 0xff) put(out, 0xd9, 1), put(out, s.size(), 1);
    else size(out, s.size(), 0xa0, 31, 0xda);
    out += s;
}

inline void pack(std::string& out, matjson::Value const& v) {
    using matjson::Type;
    switch (v.type()) {
        case Type::Bool: put(out, v.asBool().unwrap() ? 0xc3 : 0xc2, 1); break;
        case Type::String: text(out, v.asString().unwrap()); break;
        case Type::Number:
            if (auto const n = v.isExactlyDouble() ? -1 : v.asInt().unwrapOr(-1); n < 0) put(out, 0xcb, 1), put(out, std::bit_cast<uint64_t>(v.asDouble().unwrap()), 8);
            else if (n < 0x80) put(out, n, 1);
            else if (n <= 0xffff) put(out, 0xcd, 1), put(out, n, 2);
            else if (n <= 0xffffffff) put(out, 0xce, 1), put(out, n, 4);
            else put(out, 0xcf, 1), put(out, n, 8);
            break;
        case Type::Array: size(out, v.size(), 0x90, 15, 0xdc); for (auto& x : v) pack(out, x); break;
        case Type::Object: size(out, v.size(), 0x80, 15, 0xde); for (auto& x : v) text(out, x.getKey().value_or("")), pack(out, x); break;
        default: put(out, 0xc0, 1);
    }
}

// Files come from strangers, so every read checks what is left. Sets `bad` when something is off.
struct Reader {
    std::string_view in;
    std::function<void(matjson::Value const&)> input = {}; // gets the inputs one by one, millions of them as one value take gigabytes
    bool bad = false;

    uint64_t get(int bytes) {
        if (in.size() < static_cast<size_t>(bytes)) return bad = true, 0;
        uint64_t v = 0;
        for (int i = 0; i < bytes; i++) v = v << 8 | static_cast<uint8_t>(in[i]);
        in.remove_prefix(bytes);
        return v;
    }
    std::string chars(uint64_t n) {
        if (n > in.size()) return bad = true, "";
        std::string s(in.substr(0, n));
        in.remove_prefix(n);
        return s;
    }
    matjson::Value list(uint64_t n, int depth) {
        auto v = matjson::Value::array();
        while (n-- && !bad) v.push(read(depth + 1));
        return v;
    }
    matjson::Value map(uint64_t n, int depth) {
        auto v = matjson::Value::object();
        while (n-- && !bad) {
            auto const key = read(depth + 1);
            if (auto const t = in.empty() ? 0 : static_cast<uint8_t>(in[0]); input && !depth && key.asString().unwrapOr("") == "inputs" && ((t & 0xf0) == 0x90 || t == 0xdc || t == 0xdd)) {
                get(1);
                for (uint64_t k = t < 0xa0 ? t & 15 : get(t == 0xdc ? 2 : 4); k-- && !bad;) if (auto const i = read(depth + 2); !bad) input(i);
                v.set("inputs", matjson::Value::array());
            }
            else v.set(key.asString().unwrapOr(""), read(depth + 1));
        }
        return v;
    }
    matjson::Value read(int depth = 0) {
        auto const t = static_cast<uint8_t>(get(1));
        if (bad || depth > 16) return bad = true, nullptr;
        if (t < 0x80) return static_cast<int64_t>(t);
        if (t < 0x90) return map(t & 15, depth);
        if (t < 0xa0) return list(t & 15, depth);
        if (t < 0xc0) return chars(t & 31);
        if (t >= 0xe0) return static_cast<int64_t>(static_cast<int8_t>(t));
        switch (t) {
            case 0xc0: return nullptr;
            case 0xc2: case 0xc3: return t == 0xc3;
            case 0xca: return static_cast<double>(std::bit_cast<float>(static_cast<uint32_t>(get(4))));
            case 0xcb: return std::bit_cast<double>(get(8));
            case 0xcc: case 0xcd: case 0xce: case 0xcf: return static_cast<int64_t>(get(1 << (t - 0xcc)));
            case 0xd0: return static_cast<int64_t>(static_cast<int8_t>(get(1)));
            case 0xd1: return static_cast<int64_t>(static_cast<int16_t>(get(2)));
            case 0xd2: return static_cast<int64_t>(static_cast<int32_t>(get(4)));
            case 0xd3: return static_cast<int64_t>(get(8));
            case 0xd9: return chars(get(1));
            case 0xda: return chars(get(2));
            case 0xdb: return chars(get(4));
            case 0xdc: return list(get(2), depth);
            case 0xdd: return list(get(4), depth);
            case 0xde: return map(get(2), depth);
            case 0xdf: return map(get(4), depth);
        }
        return bad = true, nullptr; // nobody puts binary blobs in a macro
    }
};

} // namespace genie::msgpack
