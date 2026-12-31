// one source for GD 2.2081 (Geode 5) and GD 2.2091 (Geode 6). everything uses the newer names, here is what they were called before
#pragma once
#include <Geode/Geode.hpp>
#include <Geode/utils/file.hpp>
#include <filesystem>

#if GEODE_COMP_GD_VERSION < 22090
#define m_usedRings m_ringRelatedSet
#define m_touchedForceIds m_jumpPadRelated
#define m_followSampleTimer m_unk838
#define m_reverseSyncStep m_maybeReverseAcceleration
#define m_staticCameraActive m_unkPoint17
#define m_dualStaticCamera m_unkBool1
#else
#include <asp/fs/std.hpp>
namespace gd { // the game and its mods share the same std now
    using std::string, std::vector, std::map, std::set, std::unordered_map, std::unordered_set;
}
#endif

namespace genie {

inline std::string utf8(std::filesystem::path const& p) {
    auto const s = p.u8string();
    return {s.begin(), s.end()};
}
#if GEODE_COMP_GD_VERSION < 22090
using GeodePath = std::filesystem::path;
inline GeodePath const& toGeode(std::filesystem::path const& p) { return p; }
inline GeodePath const& fromGeode(GeodePath const& p) { return p; }
#else
using GeodePath = asp::fs::Path; // utf-8
inline GeodePath toGeode(std::filesystem::path const& p) { return GeodePath(utf8(p)); }
inline std::filesystem::path fromGeode(GeodePath const& p) {
    auto const s = p.string();
    return std::u8string(s.begin(), s.end());
}
#endif

} // namespace genie
