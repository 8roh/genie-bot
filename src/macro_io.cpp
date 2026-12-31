#include "engine.hpp"
#include "gdr2.hpp"
#include "msgpack.hpp"
#include <Geode/utils/file.hpp>

using namespace geode::prelude;

namespace genie {

std::filesystem::path macroDir() {
    auto dir = fromGeode(Mod::get()->getSettingValue<GeodePath>("macros-folder"));
    (void)file::createDirectoryAll(toGeode(dir));
    return dir;
}

static bool isMacro(std::filesystem::path const& path) {
    auto name = utils::string::toLower(utf8(path.filename()));
    return name.ends_with(".gdr2") || name.ends_with(".gdr") || name.ends_with(".json");
}

std::vector<std::filesystem::path> macroFiles() {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator(macroDir(), ec)) if (isMacro(e.path())) files.push_back(e.path());
    return files;
}

Result<std::filesystem::path> addMacro(std::filesystem::path const& from) {
    if (!isMacro(from)) return Err("Only .gdr2, .gdr and .gdr.json macros can be added");
    std::error_code ec;
    auto const dir = macroDir();
    if (std::filesystem::equivalent(from.parent_path(), dir, ec)) return Ok(from);
    auto const name = from.filename().wstring();
    auto const dot = name.ends_with(L".gdr.json") ? name.size() - 9 : name.rfind(L'.');
    for (int n = 1; n < 1000; n++) {
        auto const to = dir / (n == 1 ? name : name.substr(0, dot) + L" (" + std::to_wstring(n) + L")" + name.substr(dot));
        if (std::filesystem::copy_file(from, to, std::filesystem::copy_options::none, ec)) return Ok(to);
        if (!std::filesystem::exists(to)) break;
    }
    return Err("Could not copy the macro: " + ec.message());
}

// GDR, which most other bots can open too: .gdr2, or the older .gdr.json, also packed as .gdr. The "genie" part is ours, they just skip it.
Result<> saveMacro(std::string const& name, std::string const& ending) {
    bool const packed = ending == ".gdr";
    std::string safe;
    for (char c : name) safe += std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '-' || c == '_' ? c : '_';
    if (safe.find_first_not_of(' ') == std::string::npos) return Err("Give the macro a name");

    auto asJson = [](Input const& i) { return matjson::makeObject({{"frame", i.frame + kFirstTick}, {"btn", i.button}, {"2p", i.p2}, {"down", i.down}}); };
    auto const list = withoutIdle(g.macro.inputs);
    auto inputs = matjson::Value::array();
    if (ending == ".gdr.json") for (auto& i : list) inputs.push(asJson(i)); // shortcut: gigabytes with millions of inputs, those fit into .gdr only
    auto flight = matjson::Value::array(); // four numbers per point, in tenths
    for (auto& point : g.macro.path) for (float v : point) flight.push(static_cast<int>(std::lround(v * 10)));
    int const last = list.empty() ? 0 : list.back().frame + kFirstTick;
    auto json = matjson::makeObject({
        {"gameVersion", kGameVersion / 10000.}, {"version", 1.0}, {"description", ""}, {"author", ""},
        {"duration", last / g.macro.tps}, {"framerate", g.macro.tps},
        {"seed", static_cast<int64_t>(g.macro.seed)}, {"coins", 0}, {"ldm", false},
        {"bot", matjson::makeObject({{"name", "genie"}, {"version", std::to_string(kFormat)}})},
        {"level", matjson::makeObject({{"id", g.macro.levelID}, {"name", g.macro.level}})},
        {"genie", matjson::makeObject({{"legacyPhysics", g.macro.legacy}, {"path", flight}})},
    });
    if (!packed) json["inputs"] = inputs;
    // write beside the target, then swap, so a crash cannot leave half a macro
    auto path = macroDir() / (safe + ending);
    auto tmp = macroDir() / (safe + ".tmp");
    std::string data;
    if (ending == ".gdr2") data = gdr2::write(g.macro);
    else if (packed) {
        msgpack::size(data, json.size() + 1, 0x80, 15, 0xde);
        for (auto& x : json) msgpack::text(data, x.getKey().value_or("")), msgpack::pack(data, x);
        msgpack::text(data, "inputs");
        msgpack::size(data, list.size(), 0x90, 15, 0xdc);
        for (auto& i : list) msgpack::pack(data, asJson(i));
    }
    else data = json.dump(matjson::NO_INDENTATION);
    GEODE_UNWRAP(file::writeBinary(toGeode(tmp), ByteVector(data.begin(), data.end())));
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) return Err("Could not write the macro: " + ec.message());
    return Ok();
}

Result<> loadMacro(std::filesystem::path const& path) {
    GEODE_UNWRAP_INTO(auto const bytes, file::readBinary(toGeode(path)));
    std::string_view const data(reinterpret_cast<char const*>(bytes.data()), bytes.size());
    matjson::Value json;
    Macro m;
    if (data.starts_with("GDR")) {
        if (auto const wrong = gdr2::read(data, m)) return Err(wrong);
        g.macro = std::move(m);
        return Ok();
    }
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
    if (int const offset = tickOffset(json["bot"]["name"].asString().unwrapOr(""), std::atoi(json["bot"]["version"].asString().unwrapOr("").c_str()))) for (auto& i : m.inputs) i.frame = std::max(0, i.frame - offset);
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
