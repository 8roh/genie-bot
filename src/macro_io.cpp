#include "engine.hpp"
#include "msgpack.hpp"
#include <Geode/utils/file.hpp>

using namespace geode::prelude;

namespace genie {

std::filesystem::path macroDir() {
    auto dir = Mod::get()->getSettingValue<std::filesystem::path>("macros-folder");
    (void)file::createDirectoryAll(dir);
    return dir;
}

// GDR, which most other bots can open too, as .gdr.json or packed as .gdr. The "genie" part is ours, they just skip it.
Result<> saveMacro(std::string const& name, bool packed) {
    std::string safe;
    for (char c : name) safe += std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '-' || c == '_' ? c : '_';
    if (safe.find_first_not_of(' ') == std::string::npos) return Err("Give the macro a name");

    auto asJson = [](Input const& i) { return matjson::makeObject({{"frame", i.frame}, {"btn", i.button}, {"2p", i.p2}, {"down", i.down}}); };
    auto inputs = matjson::Value::array();
    if (!packed) for (auto& i : g.macro.inputs) inputs.push(asJson(i)); // shortcut: gigabytes with millions of inputs, those fit into .gdr only
    auto flight = matjson::Value::array(); // four numbers per point, in tenths
    for (auto& point : g.macro.path) for (float v : point) flight.push(static_cast<int>(std::lround(v * 10)));
    int const last = g.macro.inputs.empty() ? 0 : g.macro.inputs.back().frame;
    auto json = matjson::makeObject({
        {"gameVersion", 2.2081}, {"version", 1.0}, {"description", ""}, {"author", ""},
        {"duration", last / g.macro.tps}, {"framerate", g.macro.tps},
        {"seed", static_cast<int64_t>(g.macro.seed)}, {"coins", 0}, {"ldm", false},
        {"bot", matjson::makeObject({{"name", "genie"}, {"version", Mod::get()->getVersion().toNonVString()}})},
        {"level", matjson::makeObject({{"id", g.macro.levelID}, {"name", g.macro.level}})},
        {"genie", matjson::makeObject({{"legacyPhysics", g.macro.legacy}, {"path", flight}})},
    });
    if (!packed) json["inputs"] = inputs;
    // write beside the target, then swap, so a crash cannot leave half a macro
    auto path = macroDir() / (safe + (packed ? ".gdr" : ".gdr.json"));
    auto tmp = macroDir() / (safe + ".tmp");
    std::string data;
    if (packed) {
        msgpack::size(data, json.size() + 1, 0x80, 15, 0xde);
        for (auto& x : json) msgpack::text(data, x.getKey().value_or("")), msgpack::pack(data, x);
        msgpack::text(data, "inputs");
        msgpack::size(data, g.macro.inputs.size(), 0x90, 15, 0xdc);
        for (auto& i : g.macro.inputs) msgpack::pack(data, asJson(i));
    }
    else data = json.dump(matjson::NO_INDENTATION);
    GEODE_UNWRAP(file::writeBinary(tmp, ByteVector(data.begin(), data.end())));
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) return Err("Could not write the macro: " + ec.message());
    return Ok();
}

Result<> loadMacro(std::filesystem::path const& path) {
    GEODE_UNWRAP_INTO(auto const bytes, file::readBinary(path));
    std::string_view const data(reinterpret_cast<char const*>(bytes.data()), bytes.size());
    if (data.starts_with("GDR")) return Err("This is a GDR 2 file, Genie only reads the older .gdr for now");
    matjson::Value json;
    Macro m;
    bool valid = true;
    auto add = [&](matjson::Value const& i) {
        Input in{
            static_cast<int>(i["frame"].asInt().unwrapOr(-1)), static_cast<int>(i["btn"].asInt().unwrapOr(0)),
            i["2p"].asBool().unwrapOr(false), i["down"].asBool().unwrapOr(false),
        };
        valid = valid && in.frame >= 0 && in.button >= 1 && in.button <= 3;
        if (valid) m.inputs.push_back(in);
    };
    if (data.find_first_not_of(" \t\r\n") != data.npos && data[data.find_first_not_of(" \t\r\n")] == '{') { GEODE_UNWRAP_INTO(json, matjson::parse(data).mapErr([](auto e) { return std::string(e.message); })); }
    else {
        msgpack::Reader r{data, add};
        json = r.read();
        if (r.bad) return Err("This file is broken or not a GDR macro");
    }
    m.tps = json["framerate"].asDouble().unwrapOr(240);
    if (!(m.tps >= 1 && m.tps <= kMaxTps)) return Err("The macro has an invalid framerate");
    m.legacy = json["genie"]["legacyPhysics"].asBool().unwrapOr(false);
    m.seed = static_cast<uint64_t>(json["seed"].asInt().unwrapOr(1));
    m.level = json["level"]["name"].asString().unwrapOr("");
    m.levelID = static_cast<int>(json["level"]["id"].asInt().unwrapOr(0));
    if (!json["inputs"].isArray()) return Err("This is not a GDR macro");
    for (auto& i : json["inputs"]) add(i);
    if (!valid) return Err("The macro contains an invalid input");
    m.sort();
    if (auto const& flight = json["genie"]["path"]; flight.isArray()) {
        std::array<float, 4> point{};
        int k = 0;
        for (auto& v : flight) if (point[k++] = static_cast<float>(v.asDouble().unwrapOr(0) / 10); k == 4) m.path.push_back(point), k = 0;
    }
    g.macro = std::move(m);
    return Ok();
}

} // namespace genie
