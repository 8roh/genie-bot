// records the real game: what is near the player on every tick and where. triggers are in there for free,
// since the game itself ran them
#pragma once
#include "engine.hpp"
#include "sim.hpp"
#include <Geode/Geode.hpp>
#include <Geode/binding/ForceBlockGameObject.hpp>
#include <Geode/binding/RotateGameplayGameObject.hpp>
#include <Geode/binding/RingObject.hpp>
#include <Geode/binding/TeleportPortalObject.hpp>

namespace genie {

class Recorder {
public:
    sim::World w;
    std::array<float, 2> before{}; // x of the players before the running tick
    std::array<float, 2> beforeY{};
    uint8_t locked = 0;            // see sim::Frame
    std::set<GameObject*> avoid; // triggers that count as spikes

    bool avoids(GameObject* o) const { return !avoid.empty() && avoid.contains(o) && !o->m_isGroupDisabled; }

    void begin(GJBaseGameLayer* gl, int tick) {
        auto keep = std::move(avoid);
        *this = {};
        avoid = std::move(keep);
        w.first = tick;
        w.sub = sim::subOf(g.tps);
        w.exact = g.legacy;
        w.steps = g.substeps();
        w.sectionX = 1 / gl->m_sectionXFactor, w.sectionY = 1 / gl->m_sectionYFactor;
        w.ceiling = gl->m_maxGameplayY;
        w.end = gl->m_levelLength;
        w.circles = gl->m_levelSettings->m_fixRadiusCollision;
        w.unlinked = gl->m_gameState.m_unlinkDualGravity;
        auto p = gl->m_player1;
        w.fixGravity = p->m_fixGravityBug;
        w.noSqueeze = p->m_disablePlayerSqueeze;
        w.two = gl->m_levelSettings->m_twoPlayerMode;
        w.legacyRobot = !p->m_fixRobotJump;
        w.impulseFix = p->m_enableImpulseFix;
        w.objects.emplace_back(); // 0: none
        w.turnSync = p->m_reverseSync;
        layer = gl;
        bool wander = false; // may go somewhere that is not further on
        for (auto o : geode::cocos::CCArrayExt<GameObject*>(gl->m_objects)) {
            wander |= o->m_objectID == 2900; // rotates the gameplay
            if (o->m_uniqueID >= static_cast<int>(known.size())) known.resize(o->m_uniqueID + 1);
            if (!touchable(o) || o == gl->m_anticheatSpike) continue;
            if (auto e = geode::cast::typeinfo_cast<EffectGameObject*>(o)) wander |= e->m_isReverse || (o->m_objectID != 747 && (o->m_objectType == GameObjectType::TeleportPortal || o->m_objectType == GameObjectType::TeleportOrb));
            if (o->m_hasExtendedCollision) extended.push_back(o);
            auto const c = static_cast<size_t>(std::max(0.f, o->getPositionX() / w.sectionX));
            if (c < 100000) {
                if (w.heights.size() <= c) w.heights.resize(c + 1);
                w.heights[c].push_back(o->getPositionY());
            }
        }
        for (auto o : geode::cocos::CCArrayExt<GameObject*>(gl->m_objects)) if (o->m_objectID == 1814) { // Follow Player Y
            auto t = static_cast<EffectGameObject*>(o);
            for (auto it : geode::cocos::CCArrayExt<GameObject*>(gl->getGroup(t->m_targetGroupID))) if (touchable(it) && chasers.emplace(it, std::min(1.f, t->m_followYSpeed * 60 / static_cast<float>(g.tps))).second) followers.push_back(it);
        }
        for (auto o : geode::cocos::CCArrayExt<GameObject*>(gl->m_objects)) if (movesThings(o)) movers[static_cast<EffectGameObject*>(o)->m_targetGroupID]++;
        findGates(gl);
        findSwitches(gl);
        findLanes(gl);
        for (auto [o, much] : worth) if (auto const c = static_cast<size_t>(std::max(0.f, o->getPositionX() / w.sectionX)); !touchable(o) && c < 100000) { // somebody who is near a key is not lost
            if (w.heights.size() <= c) w.heights.resize(c + 1);
            w.heights[c].push_back(o->getPositionY());
        }
        for (auto& c : w.heights) std::sort(c.begin(), c.end());
        for (size_t g = 0; g < w.gates.size(); g++) if (w.gates[g].timer && counted(items[g]) >= w.gates[g].need) opened[w.gates[g].timer - 1] = .001f; // shortcut: long ago, until a level gets recorded from the middle of a slow one
        // shortcut: just toggles that get activated by being passed and take something away. what comes, moves or gets spawned can be a frame late over 1000 tps, until a level has a tight one
        for (auto o : geode::cocos::CCArrayExt<GameObject*>(gl->m_objects)) if (o->m_objectID == 1049) if (auto t = static_cast<EffectGameObject*>(o); !t->m_isTouchTriggered && !t->m_isSpawnTriggered && !t->m_activateGroup && t->m_targetGroupID > 0)
            for (auto it : geode::cocos::CCArrayExt<GameObject*>(gl->getGroup(t->m_targetGroupID))) ends[it].insert(o->getPositionX());
        findOnce(gl);
        if (!wander) return;
        sim::Frame f;
        f.dt = 60 / static_cast<float>(g.tps * w.steps);
        f.zoom = gl->m_gameState.m_cameraZoom;
        f.gravity = p->m_gravityMod;
        for (float x = 0; x < w.end + kSide; x += sim::World::kPlace) f.x = x, see(f, x, 2), w.places.push_back(f);
        w.columns = static_cast<int>(w.places.size());
    }

    // call when the objects moved but the player hasnt touched them yet
    void frame(float dt) {
        auto& gs = layer->m_gameState;
        sim::Frame f;
        f.sideways = sideways();
        if (f.sideways != (!w.frames.empty() && w.frames.back().sideways)) known.assign(known.size(), {}), w.turns = true; // everything is somewhere else now
        f.x = before[0];
        f.y = beforeY[0];
        f.locked = locked;
        step = w.frames.empty() ? std::array{0.f, 0.f} : std::array{f.x - w.frames.back().x, f.y - w.frames.back().y};
        f.dt = dt;
        f.zoom = gs.m_cameraZoom;
        f.zooming = gs.m_cameraZoom != gs.m_targetCameraZoom;
        f.offsetY = gs.m_cameraOffset.y;
        f.gravity = layer->m_player1->m_gravityMod;
        f.left = layer->m_player1->m_isGoingLeft;
        if (float const lo = layer->getMinPortalY(), hi = layer->getMaxPortalY(); std::abs(hi - lo - gs.m_lastModeHeight / f.zoom) > .5f) f.lo = lo, f.hi = hi;

        std::erase_if(comes, [&](auto o) { return o->m_isGroupDisabled && off.insert(o).second; }); // while nobody is there yet
        for (size_t n = 0; n < w.gates.size(); n++) if (int const t = w.gates[n].timer; t && !opened[t - 1] && counted(items[n]) >= w.gates[n].need) opened[t - 1] = std::max(.001f, static_cast<float>(layer->m_player1->m_totalTime)); // in the last tick, and it starts to move in the next one
        chase = 1;
        f.followAt = static_cast<uint32_t>(w.nearby.size());
        for (auto o : followers) if (auto const i = update(o, o->m_outerSectionIndex, o->m_middleSectionIndex); i && w.objects[i].flags & (sim::FollowsX | sim::FollowsY)) add(i), f.follow++;
        for (auto [o, n] : slid) { // those that may be here, wherever they rest
            auto& way = w.slides[n - 1];
            auto const [from, to] = std::minmax({0.f, sideways() ? way.y : way.x});
            if (float const x = at(o->m_startPosition).x; !w.columns && (x + from - 300 > f.x || x + to + 300 < f.x)) continue;
            if (auto const i = update(o, o->m_outerSectionIndex, o->m_middleSectionIndex)) add(i), f.follow++;
        }
        f.chase = chase;
        float const x = at(layer->m_player1).x, x2 = gs.m_isDualMode ? at(layer->m_player2).x : x;
        see(f, x, 0);
        if (w.two) {
            sim::Frame other = f;
            other.x = gs.m_isDualMode ? before[1] : before[0], other.y = gs.m_isDualMode ? beforeY[1] : beforeY[0];
            if (std::abs(x2 - x) > 20) see(other, x2, 1);
            w.second.push_back(other);
        }
        using sim::World;
        size_t const begun = w.places.size();
        if (w.columns) for (int k : {0, 1}) if (int const around = World::kRows[k].around; w.ticks() % World::kRows[k].every == 0) {
            auto& row = w.rows[k].emplace_back(World::Row{static_cast<int>(w.places.size()), {World::column(x) - around, World::column(x2) - around}});
            for (int from : row.from) for (int c = 0; c <= 2 * around; c++) {
                sim::Frame p = f;
                p.x = (from + c) * World::kPlace;
                auto const twin = std::find_if(w.places.begin() + begun, w.places.end(), [&](auto& q) { return q.x == p.x; });
                if (twin != w.places.end()) p = *twin; // near the other player too
                else { // 4 in a row share one wider list, their own would be 99% the same and thats a GB of nothing
                    int const first = static_cast<int>(std::floor((from + c) / 4.f)) * 4;
                    if (c && first <= from + c - 1) { auto const& q = w.places.back(); p.at = q.at, p.others = q.others, p.solids = q.solids, p.hazards = q.hazards; }
                    else side = kSide + 1.5f * World::kPlace, see(p, (first + 1.5f) * World::kPlace, 2), side = kSide;
                }
                w.places.push_back(p);
            }
        }
        w.frames.push_back(f); // last, `take` counts the ticks by them
    }

    // For the editor, where nobody flies: the level as it is there, on the way of somebody with that speed. Nothing moves
    void still(GJBaseGameLayer* gl, float from, float until, float speed) {
        begin(gl, 0);
        w.sub = 1, w.end = until + 100;
        w.ceiling = 1e9f; // only known while someone plays
        w.sectionX = w.sectionY = 100;
        for (auto& c : w.heights) c.clear();
        for (auto o : geode::cocos::CCArrayExt<GameObject*>(gl->m_objects)) if (float const x = o->getPositionX(); touchable(o) && x >= 0 && x < 1e7f) {
            auto const c = static_cast<size_t>(x / w.sectionX);
            if (w.heights.size() <= c) w.heights.resize(c + 1);
            w.heights[c].push_back(o->getPositionY());
        }
        for (auto& c : w.heights) std::sort(c.begin(), c.end());
        w.places.clear(), w.columns = 0;
        before = beforeY = {-1e6f, -1e6f};
        struct Seen { uint32_t i; int c, r; float x0, x1; };
        std::vector<Seen> all;
        for (auto o : geode::cocos::CCArrayExt<GameObject*>(gl->m_objects)) {
            auto const at = o->getPosition();
            int const c = static_cast<int>(at.x / w.sectionX), r = static_cast<int>(at.y / w.sectionY);
            if (uint32_t const i = at.x < 0 || at.y < 0 ? 0 : update(o, c, r)) {
                auto& s = w.objects[i];
                float const wide = s.type == sim::Slope ? (s.box.x1 - s.box.x0) * .5f : 0;
                Seen const seen{i, c, r, std::min(s.box.x0 - wide, s.x - s.radius) - side, std::max(s.box.x1 + wide, s.x + s.radius) + side};
                if (seen.x1 > from && seen.x0 < until) all.push_back(seen);
            }
        }
        std::stable_sort(all.begin(), all.end(), [](auto& a, auto& b) { return std::pair(a.c, a.r) < std::pair(b.c, b.r); }); // the order of the game
        std::vector<uint32_t> list, last;
        for (float x = from; x < until; x += static_cast<float>(speed * sim::speedOf(speed).x * .25)) {
            sim::Frame f;
            f.x = x;
            for (auto& l : now) l.clear();
            for (auto& s : all) if (s.x0 <= x && x <= s.x1) {
                auto& o = w.objects[s.i];
                now[sim::kindOf(o.type)].push_back(s.i);
                if (o.type == sim::Modifier && o.box.x0 < x + 15 && x < o.box.x1) switch (o.special) { case 200: speed = .7f; break; case 201: speed = .9f; break; case 202: speed = 1.1f; break; case 203: speed = 1.3f; break; case 1334: speed = 1.6f; break; default: break; }
            }
            list.clear();
            for (auto& l : now) list.insert(list.end(), l.begin(), l.end());
            f.others = static_cast<uint16_t>(now[0].size()), f.solids = static_cast<uint16_t>(now[1].size()), f.hazards = static_cast<uint16_t>(now[2].size());
            if (!w.frames.empty() && list == last) f.at = w.frames.back().at;
            else { f.at = static_cast<uint32_t>(w.nearby.size()); for (auto i : list) add(i); }
            last = list;
            w.frames.push_back(f);
        }
    }

    bool sideways() const { return layer->m_player1->m_isSideways; }
    cocos2d::CCPoint at(cocos2d::CCPoint p) const { return sideways() ? cocos2d::CCPoint{p.y, p.x} : p; } // how the sim has it
    cocos2d::CCPoint at(PlayerObject* p) const { return at(p->getPosition()); }
    // the gameplay was rotated in this tick
    void turn(RotateGameplayGameObject* o, bool was) {
        if (w.frames.empty() || o->m_channelOnly) return;
        for (int i = 0; i < 1 + layer->m_gameState.m_isDualMode; i++) {
            auto p = i ? layer->m_player2 : layer->m_player1;
            sim::More m;
            m.turn = sim::Rotates | (p->m_isSideways ? sim::Sideways : 0) | (p->m_isGoingLeft ? sim::TurnsLeft : 0) | (p->m_isUpsideDown ? sim::TurnsDown : 0) | (!o->m_editVelocity ? 0 : o->m_overrideVelocity ? sim::SetsSpeed : sim::EditsSpeed) | (o->m_dontSlide ? sim::Stands : 0);
            m.forceY = o->m_velocityModY;
            int other = 0; // the last turn in this tick
            for (int at = w.frames.back().jump[i]; at; at = w.more[at - 1].next) if (w.more[at - 1].turn) other = at;
            if (was != p->m_isSideways) m.turn |= sim::Back;
            else if (other) { // changes nothing, the speed is that of the first one
                auto& first = w.more[other - 1];
                first.turn = static_cast<uint8_t>((m.turn & (sim::Rotates | sim::Sideways | sim::TurnsLeft | sim::TurnsDown)) | (first.turn & (sim::EditsSpeed | sim::SetsSpeed | sim::Stands | sim::Back)));
                continue;
            }
            then(i, m);
        }
    }
    // after everything else that already happened to them in this tick
    void then(int player, sim::More const& m) {
        w.more.push_back(m);
        int const at = static_cast<int>(w.more.size());
        if (int last = w.frames.back().jump[player]) {
            while (w.more[last - 1].next) last = w.more[last - 1].next;
            w.more[last - 1].next = at;
            return;
        }
        w.frames.back().jump[player] = at;
        if (!w.second.empty()) w.second.back().jump[player] = at;
    }
    void jump(TeleportPortalObject* t, int player) { // a trigger does this, after the tick was already recorded
        sim::More m;
        if (!w.frames.empty() && teleport(t, at(t->getRealPosition()), m)) then(player, m);
    }

    struct Item { int id = 0; std::vector<EffectGameObject*> orbs; GameObject* gone = nullptr; bool comes = false; std::vector<std::pair<GameObject*, int>> of; }; // counted by the game, or how many of these were used, or if that one is gone (or there), or what all of these gave
    // what comes, goes and moves when a trigger does this to a group, and after how many seconds
    struct Change { GameObject* object; bool appears = false; float delay = 0; EffectGameObject* move = nullptr; };
    static void changes(GJBaseGameLayer* gl, int group, bool on, float delay, std::vector<Change>& out, std::set<std::pair<int, bool>>& seen) {
        if (group <= 0 || seen.size() > 200 || !seen.insert({group, on}).second) return;
        for (auto o : geode::cocos::CCArrayExt<GameObject*>(gl->getGroup(group))) {
            if (on && (o->m_objectID == 1049 || o->m_objectID == 1268)) { // toggle, spawn
                auto t = static_cast<EffectGameObject*>(o);
                changes(gl, t->m_targetGroupID, o->m_objectID == 1268 || t->m_activateGroup, delay + (o->m_objectID == 1268 ? std::max(0.f, static_cast<SpawnTriggerGameObject*>(o)->m_spawnDelay) : 0), out, seen);
            }
            else if (on && o->m_objectID == 901) {
                auto t = static_cast<EffectGameObject*>(o);
                if (t->m_lockToPlayerX || t->m_lockToPlayerY || t->m_lockToCameraX || t->m_lockToCameraY || t->m_useMoveTarget || t->m_targetGroupID <= 0) continue; // shortcut: just those that go a fixed way, the others are where the recording had them
                for (auto it : geode::cocos::CCArrayExt<GameObject*>(gl->getGroup(t->m_targetGroupID))) if (touchable(it)) out.push_back({it, false, delay, t});
            }
            else if (touchable(o)) out.push_back({o, on, delay});
        }
    }
    static std::vector<Change> changes(GJBaseGameLayer* gl, int group, bool on) {
        std::vector<Change> out;
        std::set<std::pair<int, bool>> seen;
        changes(gl, group, on, 0, out, seen);
        return out;
    }
    static bool passed(EffectGameObject* t) { return !t->m_isTouchTriggered && !t->m_isSpawnTriggered; } // everybody who gets there sets it off
    // what touching or clicking it adds to which item, less than 0 = takes away
    static std::pair<int, int> counts(GJBaseGameLayer* gl, GameObject* o) {
        auto e = geode::cast::typeinfo_cast<EffectGameObject*>(o);
        if (!e) return {};
        auto const pickup = [](GameObject* it) -> std::pair<int, int> {
            if (it->m_objectID == 1817) { auto t = static_cast<CountTriggerGameObject*>(it); return t->m_isOverride ? std::pair{0, 0} : std::pair{t->m_itemID, t->m_pickupCount}; }
            if (it->m_objectID != 3619) return {};
            auto t = static_cast<ItemTriggerGameObject*>(it); // shortcut: plus or minus a number, those that multiply or use other items do nothing here. until a level needs that
            bool const plain = t->m_targetItemMode == 1 && !t->m_item1Mode && !t->m_item2Mode && (t->m_resultType1 == 1 || t->m_resultType1 == 2);
            return plain ? std::pair{t->m_targetGroupID, static_cast<int>(t->m_resultType1 == 2 ? -t->m_mod1 : t->m_mod1)} : std::pair{0, 0};
        };
        if (o->m_objectType == GameObjectType::Collectible && e->m_collectibleIsPickupItem) return {e->m_itemID, e->m_subtractCount ? -1 : 1};
        if (o->m_objectID == 1817 || o->m_objectID == 3619) return e->m_isTouchTriggered ? pickup(o) : std::pair{0, 0};
        if (o->m_objectType != GameObjectType::CustomRing && !((o->m_objectID == 1049 || o->m_objectID == 1268) && e->m_isTouchTriggered)) return {};
        if (e->m_targetGroupID > 0) for (auto it : geode::cocos::CCArrayExt<GameObject*>(gl->getGroup(e->m_targetGroupID))) if (it->m_objectID == 1817 || it->m_objectID == 3619) return pickup(it);
        return {};
    }
    // what a trigger wants to know about an item, `than`: 0 the same, 1 more, 2 at least, 3 less, 4 at most
    struct Asks { int item = 0, than = 0, much = 0, yes = 0, no = 0; bool on = true; };
    static Asks asks(GameObject* o) {
        if (o->m_objectID == 1611 || o->m_objectID == 1811) {
            auto t = static_cast<CountTriggerGameObject*>(o);
            return {t->m_itemID, o->m_objectID == 1811 ? std::array{0, 1, 3}[std::clamp(t->m_pickupTriggerMode, 0, 2)] : 0, t->m_pickupCount, t->m_targetGroupID, 0, t->m_activateGroup};
        }
        if (o->m_objectID != 3620) return {};
        auto t = static_cast<ItemTriggerGameObject*>(o);
        if (t->m_item1Mode != 1 || t->m_item2Mode || t->m_mod1 != 1 || t->m_resultType3 > 4) return {};
        return {t->m_itemID, t->m_resultType3, static_cast<int>(t->m_mod2), t->m_targetGroupID, t->m_centerGroupID};
    }
    // the first gate for these, 0 = nothing new. what comes later has gates of its own behind it, see World::Gate::also
    uint8_t gate(int need, int orbs, bool lane, Item const& item, std::vector<Change> const& parts) {
        std::set<float> delays;
        for (auto& it : parts) if (it.move ? !slid.contains(it.object) && moversOf(it.object) == 1 : !gated.contains(it.object)) delays.insert(it.delay);
        uint8_t head = 0;
        for (float const delay : delays) {
            if (w.gates.size() >= sim::kGates) break;
            sim::World::Gate one{need, orbs, false, lane};
            Item counter = item;
            auto const n = static_cast<uint8_t>(w.gates.size() + 1);
            if (timers < sim::kTimers) one.delay = delay;
            std::map<EffectGameObject*, uint8_t> moves;
            bool any = false, gone = false;
            for (auto& it : parts) if (it.delay == delay) {
                if (!it.move) {
                    if (!gated.try_emplace(it.object, n).second) continue;
                    any = true;
                    if (it.appears) comes.insert(it.object);
                    if (lane && !std::exchange(gone, true)) counter = {0, {}, it.object, it.appears};
                }
                else if (timers < sim::kTimers && w.slides.size() < sim::kTimers && moversOf(it.object) == 1 && !slid.contains(it.object)) {
                    auto& slide = moves[it.move];
                    if (!slide) {
                        auto t = it.move;
                        w.slides.push_back({n, t->m_moveOffset.x, t->m_moveOffset.y, t->m_duration, static_cast<int>(t->m_easingType), t->m_easingRate}), slide = static_cast<uint8_t>(w.slides.size());
                    }
                    slid[it.object] = slide, any = true;
                }
            }
            if (!any) continue;
            if (one.delay > 0 || !moves.empty()) one.timer = static_cast<uint8_t>(++timers);
            w.gates.push_back(one), items.push_back(counter);
            if (head) behind(head, n);
            else head = n;
        }
        return head;
    }
    void behind(uint8_t head, uint8_t n) { while (w.gates[head - 1].also) head = w.gates[head - 1].also; w.gates[head - 1].also = n; } // both count it
    int moversOf(GameObject* o) const { // how many triggers move it
        int n = 0;
        for (int i = 0; i < o->m_groupCount; i++) if (auto const it = movers.find((*o->m_groups)[i]); it != movers.end()) n += it->second;
        return n;
    }
    // triggers that do something once there is enough of an item (or little enough): from toggle orbs, coins, keys or touched triggers
    void findGates(GJBaseGameLayer* gl) {
        std::map<int, std::vector<std::pair<GameObject*, int>>> from; // item -> what gives it, how much
        std::map<int, std::vector<std::pair<float, ItemTriggerGameObject*>>> begins; // what everybody passes
        for (auto o : geode::cocos::CCArrayExt<GameObject*>(gl->m_objects)) {
            if (auto const [item, n] = counts(gl, o); n) from[item].emplace_back(o, n), gated[o] = 0;
            if (o->m_objectID == 3619) if (auto t = static_cast<ItemTriggerGameObject*>(o); passed(t) && t->m_targetItemMode == 1 && !t->m_item1Mode && !t->m_item2Mode && t->m_resultType1 < 3) begins[t->m_targetGroupID].emplace_back(o->getPositionX(), t);
        }
        std::map<int, uint8_t> last; // item -> gate
        for (auto o : geode::cocos::CCArrayExt<GameObject*>(gl->m_objects)) if (auto const ask = asks(o); ask.item && from.contains(ask.item)) {
            auto& list = from[ask.item];
            bool const less = list[0].second < 0; // counts down
            if (std::any_of(list.begin(), list.end(), [&](auto& it) { return (it.second < 0) != less; })) continue; // shortcut: up and down at once, until a level does that
            int start = 0; // how much there is without them
            auto& first = begins[ask.item];
            std::sort(first.begin(), first.end());
            for (auto [x, t] : first) if (x < o->getPositionX() || !passed(static_cast<EffectGameObject*>(o))) start = (t->m_resultType1 ? start : 0) + static_cast<int>(t->m_resultType1 == 2 ? -t->m_mod1 : t->m_mod1);
            if (ask.than && (less ? ask.than < 3 : ask.than > 2)) continue; // true until then
            int const need = (less ? start - ask.much : ask.much - start) + (ask.than == 1 || ask.than == 3);
            if (need < 1 || need > 250) continue;
            Item item{ask.item};
            if (start || less) item.of = list;
            size_t const before = w.gates.size();
            auto const n = gate(need, static_cast<int>(list.size()), false, item, changes(gl, ask.yes, ask.on));
            if (!n) continue;
            if (o->m_objectID != 1611 && passed(static_cast<EffectGameObject*>(o))) for (size_t k = before; k < w.gates.size(); k++) w.gates[k].by = o->getPositionX();
            if (auto const same = last[ask.item]) behind(same, n);
            else for (auto [it, much] : list) gated[it] = n, last[ask.item] = n;
        }
        for (auto& [item, list] : from) for (auto [it, much] : list) if (gated[it]) worth[it] = std::abs(much);
            else gated.erase(it); // nothing asks for those
    }
    // or a single one that does it, like the spike near the middle of GRIEF. any of those with the same group will do
    void findSwitches(GJBaseGameLayer* gl) {
        std::map<std::pair<int, bool>, uint8_t> known; // group -> gate
        for (auto o : geode::cocos::CCArrayExt<GameObject*>(gl->m_objects)) if (o->m_objectType == GameObjectType::CustomRing || o->m_objectType == GameObjectType::Collectible) {
            auto orb = static_cast<EffectGameObject*>(o);
            if (gated.contains(o) || (o->m_objectType == GameObjectType::Collectible && !orb->m_collectibleIsToggleTrigger)) continue;
            auto& n = known[{orb->m_targetGroupID, orb->m_activateGroup}];
            if (n) for (int k = n; k; k = w.gates[k - 1].also) w.gates[k - 1].orbs++, items[k - 1].orbs.push_back(orb);
            else n = gate(1, 1, false, {0, {orb}}, changes(gl, orb->m_targetGroupID, orb->m_activateGroup));
            if (n) gated[o] = n, worth[o] = 1;
        }
    }
    // or a trigger that has to be touched. In levels for two each one opens the lane of the other one with it
    void findLanes(GJBaseGameLayer* gl) {
        for (auto o : geode::cocos::CCArrayExt<GameObject*>(gl->m_objects)) if ((o->m_objectID == 1049 || o->m_objectID == 1268 || o->m_objectID == 901) && !gated.contains(o)) {
            auto t = static_cast<EffectGameObject*>(o);
            if (!t->m_isTouchTriggered) continue;
            std::vector<Change> parts;
            if (o->m_objectID != 901) parts = changes(gl, t->m_targetGroupID, o->m_objectID == 1268 || t->m_activateGroup);
            else if (!(t->m_lockToPlayerX || t->m_lockToPlayerY || t->m_lockToCameraX || t->m_lockToCameraY || t->m_useMoveTarget)) for (auto it : geode::cocos::CCArrayExt<GameObject*>(gl->getGroup(t->m_targetGroupID))) if (touchable(it)) parts.push_back({it, false, 0, t});
            if (o->m_objectID == 1268) for (auto& it : parts) it.delay += std::max(0.f, static_cast<SpawnTriggerGameObject*>(o)->m_spawnDelay);
            if (auto const n = gate(1, 1, true, {0, {t}}, parts)) gated[o] = n, worth[o] = 1;
        }
    }
    bool opens(GameObject* o) const { return gated.contains(o) || slid.contains(o); } // the sim knows what takes it away
    static bool movesThings(GameObject* o) {
        static std::set<int> const still = {29, 30, 104, 105, 221, 717, 718, 743, 744, 899, 1006, 1007, 1049, 1268, 1520, 1611, 1612, 1613, 1616, 1811, 1817};
        return o->m_isTrigger && !still.contains(o->m_objectID) && geode::cast::typeinfo_cast<EffectGameObject*>(o);
    }
    // see World::ends
    void findOnce(GJBaseGameLayer* gl) {
        std::set<int> moved;
        std::vector<std::pair<float, int>> once;
        for (auto o : geode::cocos::CCArrayExt<GameObject*>(gl->m_objects)) if (movesThings(o)) moved.insert(static_cast<EffectGameObject*>(o)->m_targetGroupID);
        for (auto o : geode::cocos::CCArrayExt<GameObject*>(gl->m_objects)) {
            auto const type = o->m_objectType;
            if (type != GameObjectType::YellowJumpPad && type != GameObjectType::PinkJumpPad && type != GameObjectType::GravityPad && type != GameObjectType::RedJumpPad && type != GameObjectType::InverseGravityPortal && type != GameObjectType::NormalGravityPortal) continue;
            auto const e = geode::cast::typeinfo_cast<EffectGameObject*>(o);
            if (!e || e->m_isMultiActivate || !touchable(o)) continue;
            bool moves = false;
            for (int i = 0; i < o->m_groupCount; i++) moves |= moved.contains((*o->m_groups)[i]);
            if (!moves) once.emplace_back(o->getObjectRect().getMaxX(), o->m_uniqueID);
        }
        std::sort(once.begin(), once.end());
        ranks.assign(known.size(), 0);
        for (auto [end, id] : once) w.ends.push_back(end), ranks[id] = static_cast<uint32_t>(w.ends.size());
    }
    int counted(Item const& item) const {
        if (item.gone) return item.gone->m_isGroupDisabled != item.comes;
        if (!item.of.empty()) {
            int n = 0;
            for (auto [o, much] : item.of) if (auto e = static_cast<EnhancedGameObject*>(o); e->m_activatedByPlayer1 || e->m_activatedByPlayer2 || (o->m_objectType == GameObjectType::Collectible && o->m_isDisabled)) n += std::abs(much);
            return std::min(n, 255);
        }
        if (item.orbs.empty()) return std::clamp(layer->m_effectManager->countForItem(item.id), 0, 255);
        return static_cast<int>(std::count_if(item.orbs.begin(), item.orbs.end(), [](auto o) { return o->m_activatedByPlayer1 || o->m_activatedByPlayer2 || (o->m_objectType == GameObjectType::Collectible && o->m_isDisabled); }));
    }

    void finish(bool completed) {
        if (completed) w.end = layer->m_player1->getPositionX();
        auto fit = [](auto&... v) { ((v.capacity() > v.size() + v.size() / 8 ? v.shrink_to_fit() : void()), ...); }; // up to a third of a GB or more
        fit(w.objects, w.nearby, w.rects, w.ids, w.places);
    }
    // make about as much room as last time, growing it bit by bit needs twice the ram for a moment
    void like(sim::World const& last) {
        auto room = [](auto& v, auto& old) { v.reserve(old.size() + old.size() / 16); };
        room(w.objects, last.objects), room(w.nearby, last.nearby), room(w.rects, last.rects), room(w.ids, last.ids), room(w.places, last.places);
    }

    // everything around x
    void see(sim::Frame& f, float x, int who) {
        for (auto& l : now) l.clear();
        auto& all = layer->m_nonEffectObjects;
        auto section = [&](float v) { return static_cast<int>(std::floor(v * layer->m_sectionXFactor)); };
        bool const up = sideways();
        float const from = up ? layer->m_player1->getPositionX() - 1500 : x - side, to = up ? from + 3000 : x + side; // shortcut: nobody is further away from the walls sideways, until a level is wider
        for (int c = std::max(0, section(from) - 1); c <= section(to) + 1 && c < static_cast<int>(all.size()); c++) if (all[c])
            for (size_t r = up ? std::max(0, static_cast<int>(std::floor((x - side) * layer->m_sectionYFactor)) - 1) : 0; r < all[c]->size() && !(up && r > (x + side) * layer->m_sectionYFactor + 1); r++) if (auto list = (*all[c])[r]) {
                int const n = (*layer->m_nonEffectObjectsSizes[c])[r];
                for (int i = 0; i < n; i++) take((*list)[i], x, c, static_cast<int>(r));
            }
        for (auto o : extended) take(o, x, o->m_outerSectionIndex, o->m_middleSectionIndex);
        for (auto [o, n] : slid) if (known[o->m_uniqueID].away) take(o, x, o->m_outerSectionIndex, o->m_middleSectionIndex, true);
        // what was there one tick ago
        auto const& frames = who == 2 ? w.places : who ? w.second : w.frames;
        auto const old = who == 2 ? w.columns ? &frames[w.placeAt(w.ticks() - 1, x) - 1] : nullptr : frames.empty() ? nullptr : &frames.back();
        bool same = old && old->others == now[0].size() && old->solids == now[1].size() && old->hazards == now[2].size();
        if (same) for (auto from = w.nearby.begin() + old->at; auto& l : now) same = same && std::equal(l.begin(), l.end(), from), from += l.size();
        if (same) f.at = old->at;
        else {
            f.at = static_cast<uint32_t>(w.nearby.size());
            for (auto& l : now) for (auto i : l) add(i);
        }
        f.others = static_cast<uint16_t>(now[0].size()), f.solids = static_cast<uint16_t>(now[1].size()), f.hazards = static_cast<uint16_t>(now[2].size());
    }

    // the real players right now, the sim starts from this
    sim::State state(bool inside) const { // inside of an update of the game or not
        sim::State s;
        auto& gs = layer->m_gameState;
        s.time = layer->m_player1->m_totalTime - (inside ? static_cast<double>(gs.m_timeWarp) / (g.tps * g.substeps()) : 0); // that of the running tick, inside
        s.dual = gs.m_isDualMode;
        s.hold = layer->m_player1->m_holdingButtons[1] | (w.two && s.dual && layer->m_player2->m_holdingButtons[1] ? 2 : 0);
        s.freeCamera = gs.m_isFreeMode, s.noGrid = gs.m_disableCameraGridSnap;
        s.lastHi = layer->getMaxPortalY();
        s.height = gs.m_lastModeHeight;
        s.middle = layer->getMinPortalY() - gs.m_cameraOffset.y + s.height * .5f / gs.m_cameraZoom;
        if (auto o = gs.m_lastActivatedPortal1) s.portalY[0] = o->m_startPosition.y;
        if (auto o = gs.m_lastActivatedPortal2) s.portalY[1] = o->m_startPosition.y, s.secondPortal = true;
        for (int i = 0; i < 1 + s.dual; i++) player(s.p[i], i ? layer->m_player2 : layer->m_player1, inside);
        for (size_t i = 0; i < items.size(); i++) {
            s.clicks[0][i] = static_cast<uint8_t>(counted(items[i]));
            if (int const t = w.gates[i].timer; t && s.clicks[0][i] >= w.gates[i].need) s.since[t - 1] = opened[t - 1] ? opened[t - 1] : static_cast<float>(s.time + 1. / g.tps); // or right now
        }
        s.lastMode = s.p[0].flies() ? sim::Ship : s.p[0].mode == sim::Ball || s.p[0].mode == sim::Spider ? s.p[0].mode : sim::Cube;
        // what they already used
        for (int i = 0; i < 1 + (w.two && s.dual && std::abs(s.p[1].x - s.p[0].x) > 20); i++) been(s, s.p[i].x);
        return s;
    }

    void been(sim::State& s, float x) const {
        auto& all = layer->m_nonEffectObjects;
        bool const up = sideways();
        int const at = static_cast<int>((up ? layer->m_player1->getPositionX() : x) * layer->m_sectionXFactor), wide = up ? 15 : 2;
        for (int c = std::max(0, at - wide); c <= at + wide && c < static_cast<int>(all.size()); c++) if (all[c])
            for (size_t r = 0; r < all[c]->size(); r++) if (auto list = (*all[c])[r])
                for (int i = 0, n = (*layer->m_nonEffectObjectsSizes[c])[r]; i < n; i++) {
                    auto o = (*list)[i];
                    bool const taken = worth.contains(o) && o->m_objectType != GameObjectType::CustomRing; // counts once for both players
                    if (!(touchable(o) || taken) || o->m_objectType == GameObjectType::Solid || o->m_objectType == GameObjectType::Hazard || o->m_objectType == GameObjectType::Slope || o->m_objectType == GameObjectType::AnimatedHazard) continue;
                    auto e = geode::cast::typeinfo_cast<EnhancedGameObject*>(o);
                    if (!e) continue;
                    auto const& b = o->getObjectRect();
                    if (up ? b.getMaxY() < x - 20 || b.getMinY() > x + 40 : b.getMaxX() < x - 20 || b.getMinX() > x + 40) continue;
                    for (int k = 0; k < 2; k++) if ((k ? e->m_activatedByPlayer2 : e->m_activatedByPlayer1) || (taken && !k && o->m_isDisabled)) {
                        if (auto const rank = ranks[o->m_uniqueID]) { s.been[k].move(w.ends, up ? s.p[k].y : s.p[k].x), s.been[k].set(rank - 1); continue; }
                        s.used[s.usedAt] = o->m_uniqueID | (k && !taken && o->m_objectType != GameObjectType::Modifier ? 1u << 30 : 0);
                        s.usedTo[s.usedAt] = up ? b.getMaxY() : b.getMaxX();
                        s.usedAt = static_cast<uint8_t>((s.usedAt + 1) % s.used.size());
                        // multi activate ones only work again after you left them
                        float const half = s.p[k].side() * .5f, y = s.p[k].y;
                        bool const inside = std::abs((up ? b.getMidY() : b.getMidX()) - s.p[k].x) < half + (up ? b.size.height : b.size.width) * .5f && std::abs((up ? b.getMidX() : b.getMidY()) - y) < half + (up ? b.size.width : b.size.height) * .5f;
                        if (auto free = std::find(s.kept.begin(), s.kept.end(), 0u); inside && free != s.kept.end()) *free = s.used[(s.usedAt + s.used.size() - 1) % s.used.size()];
                    }
                }
    }

private:
    static constexpr float kSide = 75;
    float side = kSide; // how far to look right now
    struct Known { uint32_t at = 0; int tick = 0; bool fixed = false, chases = false, away = false /* not where it rests, see World::slides */; int8_t withX = 0, withY = 0; /* for how many ticks (up to 3) it has moved like the first player */ float wide = 1, tall = 1; /* scale */ };
    std::vector<Known> known;
    std::vector<uint32_t> ranks; // of World::ends, by unique id
    std::vector<GameObject*> extended, followers;
    std::map<GameObject*, float> chasers; // triggers that send stuff to player ones height, and how fast
    std::map<GameObject*, uint8_t> gated; // parts of World::gates
    std::map<GameObject*, int> worth;     // those that open them, and how much they count
    std::map<GameObject*, uint8_t> slid;  // parts of World::slides
    std::map<int, int> movers;            // by group, how many triggers move it
    int timers = 0;
    std::array<float, sim::kTimers> opened{}; // see State::since
    std::set<GameObject*> comes, off;     // those that appear, and which of them were really away
    std::map<GameObject*, std::set<float>> ends; // at which x triggers take them away
    std::vector<Item> items;              // what opens them
    float chase = 1;
    std::array<float, 2> step{}; // how far the first player went
    std::array<std::vector<uint32_t>, 3> now;
    GJBaseGameLayer* layer = nullptr;

    static uint32_t id(GameObject* o) { return o ? static_cast<uint32_t>(o->m_uniqueID) : 0; }

    static bool touchable(GameObject* o) {
        using T = GameObjectType;
        switch (o->m_objectType) {
            case T::Decoration: case T::InverseMirrorPortal: case T::NormalMirrorPortal: case T::SecretCoin: case T::UserCoin: case T::Collectible: case T::CollisionObject: case T::EnterEffectObject: return false;
            case T::Modifier: switch (o->m_objectID) { case 200: case 201: case 202: case 203: case 1334: return true; default: return false; }
            default: return !o->m_isNoTouch;
        }
    }

    void add(uint32_t i) {
        auto& o = w.objects[i];
        w.nearby.push_back(i);
        w.ids.push_back(o.id);
        w.rects.push_back(o.type == sim::Slope ? o.box.scaled(2, 2) : o.radius > 0 ? sim::Rect{std::min(o.box.x0, o.x - o.radius), std::min(o.box.y0, o.y - o.radius), std::max(o.box.x1, o.x + o.radius), std::max(o.box.y1, o.y + o.radius)} : o.box);
    }

    // how it looks right now, and its number in World. 0 = its gone
    uint32_t update(GameObject* o, int c, int r) {
        if (sideways()) std::swap(c, r);
        bool const avoid = avoids(o);
        auto const gate = gated.empty() ? gated.end() : gated.find(o);
        auto const gives = worth.empty() ? worth.end() : worth.find(o);
        bool const lane = gate != gated.end() && w.gates[gate->second - 1].lane, trigger = gives != worth.end() && o->m_objectType != GameObjectType::CustomRing;
        if (!(touchable(o) || avoid || trigger) || o == layer->m_anticheatSpike) return 0;
        auto& k = known[o->m_uniqueID];
        int const tick = static_cast<int>(w.frames.size()) + 1;
        if ((!k.fixed || !k.at) && !(k.at && k.tick == tick)) {
            bool const appears = gate != gated.end() && gives == worth.end() && (off.contains(o) || comes.contains(o));
            bool const open = appears ? off.contains(o) : gate != gated.end() && gives == worth.end() && (lane || o->m_objectType == GameObjectType::Hazard || o->m_objectType == GameObjectType::Solid) && counted(items[gate->second - 1]) >= w.gates[gate->second - 1].need; // another way may not have opened it
            if ((o->m_isGroupDisabled && !open) || (o->m_isDisabled && !trigger)) { k.tick = k.withX = k.withY = 0; return 0; }
            auto real = at(o->getRealPosition());
            cocos2d::CCPoint rest;
            auto const slide = slid.empty() ? slid.end() : slid.find(o);
            if (slide != slid.end()) {
                auto const there = at(o->m_startPosition);
                rest = there - real, real = there;
                if ((k.away = std::abs(rest.x) + std::abs(rest.y) > .01f)) c = static_cast<int>(real.x / (sideways() ? w.sectionY : w.sectionX)), r = static_cast<int>(real.y / (sideways() ? w.sectionX : w.sectionY));
            }
            float const angle = sideways() ? -90 - o->getRotation() : o->getRotation();
            sim::Object* old = k.at ? &w.objects[k.at] : nullptr;
            float lastX = real.x, lastY = real.y, lastAngle = angle;
            if (old && k.tick == tick - 1) lastX = old->x, lastY = old->y, lastAngle = old->angle;
            if (old && k.tick == tick - 1) { // does it move just like the first player?
                auto along = [&](int8_t& n, float d, float player, bool sure) {
                    if (std::abs(d - player) > .004f) n = 0;
                    else if (sure && std::abs(player) > .01f && n < 3 && ++n == 3 && std::find(followers.begin(), followers.end(), o) == followers.end()) followers.push_back(o);
                };
                along(k.withX, real.x - lastX, step[0], true), along(k.withY, real.y - lastY, step[1], !layer->m_player1->m_isOnGround && (k.withY || std::abs(real.y - lastY - (old->y - old->lastY)) > .004f)); // or it is the player who moves with the block
            }
            else k.withX = k.withY = 0;
            if (auto it = chasers.find(o); it != chasers.end()) {
                float const way = beforeY[0] - lastY;
                bool const goes = k.tick == tick - 1 && std::abs(real.y - lastY - it->second * way) < .01f;
                k.chases |= goes && std::abs(way) > .1f; // so near to it, a still one looks the same
                k.withY = goes && k.chases ? 3 : 0;
                if (k.withY) chase = it->second;
            }
            uint32_t follows = slide != slid.end() ? static_cast<uint32_t>(sim::Slides) : (k.withX == 3 ? sim::FollowsX : 0) | (k.withY == 3 ? sim::FollowsY : 0);
            if (slide == slid.end()) for (int i = 0; i < 1 + layer->m_gameState.m_isDualMode; i++) if (std::abs(real.x - before[i]) + std::abs(real.y - beforeY[i]) < .01f && o->m_groupCount) { // it sits on one
                follows = sim::FollowsX | sim::FollowsY | (i ? sim::FollowsSecond : 0);
                if (std::find(followers.begin(), followers.end(), o) == followers.end()) followers.push_back(o);
                break;
            }
            k.tick = tick;
            k.fixed = !o->m_groupCount;
            bool const resized = (std::exchange(k.wide, o->m_scaleX) != o->m_scaleX) | (std::exchange(k.tall, o->m_scaleY) != o->m_scaleY); // a scale trigger
            if (!old || resized || old->x != real.x || old->y != real.y || old->lastX != lastX || old->lastY != lastY || old->lastAngle != lastAngle || old->angle != angle || old->col != c || old->row != r || (old->flags & (sim::FollowsX | sim::FollowsY | sim::FollowsSecond | sim::Slides)) != follows || (appears && off.contains(o)) != old->is(sim::Appears) || (old->is(sim::Ends) && w.more[old->more].toX < before[0] /* its back */)) {
                auto s = capture(o, real);
                if (avoid) s.type = sim::Hazard, s.radius = 0;
                if (gate != gated.end()) s.gate = gate->second;
                if (gives != worth.end()) s.special = static_cast<int16_t>(gives->second);
                if (appears && off.contains(o)) s.flags |= sim::Appears;
                if (trigger) s.type = sim::Switch;
                s.flags |= follows;
                if (slide != slid.end()) {
                    s.slide = slide->second;
                    s.box.x0 += rest.x, s.box.x1 += rest.x, s.box.y0 += rest.y, s.box.y1 += rest.y;
                    if (s.is(sim::Turned)) w.boxes[s.turned].move(rest.x, rest.y);
                }
                if (int const n = w.per(); n > 1) lastX = s.x - (s.x - lastX) / n, lastY = s.y - (s.y - lastY) / n, lastAngle = s.angle - (s.angle - lastAngle) / n;
                s.lastX = lastX, s.lastY = lastY, s.lastAngle = lastAngle, s.col = static_cast<int16_t>(c), s.row = static_cast<int16_t>(r);
                k.at = static_cast<uint32_t>(w.objects.size());
                w.objects.push_back(s);
            }
        }
        return k.at;
    }
    void take(GameObject* o, float x, int c, int r, bool slides = false) {
        uint32_t const i = update(o, c, r);
        if (!i || (known[o->m_uniqueID].away && !slides)) return;
        auto& s = w.objects[i];
        float const wide = s.type == sim::Slope ? (s.box.x1 - s.box.x0) * .5f : 0;
        if (std::max(s.box.x1 + wide, s.x + s.radius) < x - side || std::min(s.box.x0 - wide, s.x - s.radius) > x + side) return;
        now[sim::kindOf(s.type)].push_back(i);
    }

    sim::Object capture(GameObject* o, cocos2d::CCPoint real) {
        using namespace sim;
        Object s;
        s.id = id(o);
        s.type = static_cast<uint8_t>(o->m_objectType);
        auto flag = [&](bool on, Flag f) { if (on) s.flags |= f; };
        flag(o->m_isPassable, Passable);
        flag(o->m_hasExtendedCollision, Extended);
        flag(o->m_isNonStickY, NoStick);
        flag(o->m_isExtraSticky, Sticky);
        flag(o->m_isDontBoostY, NoBoost);
        s.rank = ranks[o->m_uniqueID];
        s.x = real.x, s.y = real.y;
        auto const& b = o->getObjectRect();
        s.box = {b.origin.x, b.origin.y, b.origin.x + b.size.width, b.origin.y + b.size.height};
        if (sideways()) std::swap(s.box.x0, s.box.y0), std::swap(s.box.x1, s.box.y1);
        s.angle = sideways() ? -90 - o->getRotation() : o->getRotation();
        flag(o->m_isFlipX && (s.type == sim::DashOrb || s.type == sim::GravityDashOrb), Mirrored);
        if (o->m_objectRadius > 0) s.radius = o->m_objectRadius * std::max(o->m_scaleX, o->m_scaleY);
        if (o->m_objectType == GameObjectType::Slope) {
            s.slope = static_cast<uint8_t>(o->m_slopeDirection);
            if (sideways() && s.slope < 8) s.slope = std::array<uint8_t, 8>{3, 1, 2, 0, 4, 5, 7, 6}[s.slope]; // solid at the bottom right and at the top left are swapped
            flag(o->m_slopeUphill, Uphill);
            flag(o->m_slopeIsHazard, Deadly);
        }
        if (o->m_shouldUseOuterOb) if (auto box = o->getOrientedBox()) {
            Box t;
            for (int i = 0; i < 4; i++) { auto const c = at(box->m_corners[i]); t.x[i] = c.x, t.y[i] = c.y; }
            t.finish();
            s.turned = static_cast<int>(w.boxes.size());
            w.boxes.push_back(t);
            flag(true, Turned);
        }
        if (o->m_objectType == GameObjectType::Special || o->m_objectType == GameObjectType::Modifier) s.special = static_cast<int16_t>(o->m_objectID);
        auto e = geode::cast::typeinfo_cast<EffectGameObject*>(o);
        if (!e) return s;
        flag(e->m_objectType == GameObjectType::Modifier ? e->m_isMultiTriggered : e->m_isMultiActivate, Again);
        flag(o->isFacingDown(), Down);
        flag(e->m_isReverse, Turns);
        flag(e->m_cameraIsFreeMode, FreeCamera);
        flag(e->m_cameraDisableGridSnap, NoGrid);
        if (auto ring = geode::cast::typeinfo_cast<RingObject*>(o)) flag(ring->m_claimTouch, Claims);
        More more;
        more.startY = at(o->m_startPosition).y;
        bool needed = false;
        switch (s.type) {
            case ShipPortal: case CubePortal: case BallPortal: case UfoPortal: case WavePortal: case RobotPortal: case SpiderPortal: case SwingPortal: case DualPortal: case SoloPortal: needed = true; break;
            case Teleport: case TeleportOrb: needed = teleport(static_cast<TeleportPortalObject*>(o), real, more); break;
            case Special: if (auto f = geode::cast::typeinfo_cast<ForceBlockGameObject*>(o)) {
                needed = true;
                more.key = f->m_forceID;
                float const angle = ((o->m_isFlipY ? 180.f : 0.f) + 90 - s.angle) * .017453292f; // `s.angle` is already swapped
                more.pushX = std::cos(angle) * f->m_force, more.pushY = std::sin(angle) * f->m_force;
                if ((more.force = f->m_forceRange || f->m_relativeForce)) {
                    more.relative = f->m_relativeForce, more.angle = !more.relative ? angle : o->m_isFlipY ? 0 : 3.1415927f;
                    more.redirectMin = f->m_forceRange ? f->m_minForce : f->m_force, more.redirectMax = f->m_forceRange ? f->m_maxForce : f->m_force;
                    more.toX = std::max(1.f, s.radius > 0 ? s.radius : std::max(s.box.x1 - s.box.x0, s.box.y1 - s.box.y0) * .5f);
                }
            }
            default: break;
        }
        if (auto const it = ends.find(o); it != ends.end() && !needed && !sideways()) if (auto const x = it->second.lower_bound(before[0]); x != it->second.end()) needed = true, s.flags |= Ends, more.toX = *x;
        if (needed) {
            s.more = static_cast<int>(w.more.size());
            w.more.push_back(more);
        }
        return s;
    }

    bool teleport(TeleportPortalObject* t, cocos2d::CCPoint real, sim::More& m) {
        GameObject* to = t->m_orangePortal;
        float up = to ? to->m_startPosition.y - t->m_startPosition.y : t->m_teleportYOffset;
        if (!to && t->m_targetGroupID > 0) {
            auto group = layer->getGroup(t->m_targetGroupID);
            if (group && group->count()) to = static_cast<GameObject*>(group->objectAtIndex(0));
        }
        if (!to) return false;
        if (t->m_objectID == 747) m.keepX = true, m.toY = real.y + up;
        else { auto const there = at(to->getRealPosition()); m.toX = there.x, m.toY = there.y; }
        m.keepX |= sideways() ? t->m_ignoreY : t->m_ignoreX, m.keepY |= sideways() ? t->m_ignoreX : t->m_ignoreY;
        if (t->m_saveOffset) m.relative = true, m.toX -= real.x, m.toY -= real.y;
        m.gravity = t->m_gravityMode;
        m.force = t->m_staticForceEnabled, m.forceY = t->m_staticForce, m.addForce = t->m_staticForceAdditive;
        m.redirect = t->m_redirectForceEnabled, m.redirectMod = t->m_redirectForceMod, m.redirectMin = t->m_redirectForceMin, m.redirectMax = t->m_redirectForceMax;
        int const kind = to->m_objectID;
        float const base = kind == 38 || kind == 747 || kind == 749 || kind == 2064 || kind == 2902 ? 180.f : 90.f;
        m.angle = ((to->m_isFlipX ? 180.f : 0.f) + base - to->getRotation()) * .017453292f;
        return true;
    }

    static void player(sim::Player& s, PlayerObject* p, bool inside) {
        auto at = inside ? p->getPosition() : p->m_position; // m_position is only written at the end of an update
        if (p->m_isSideways) std::swap(at.x, at.y);
        s.x = at.x, s.y = at.y;
        s.lastX = s.x, s.lastY = s.y;
        s.vy = p->m_yVelocity;
        s.angle = p->getRotation(), s.spin = p->m_isRotating || p->m_isBallRotating2 || p->m_isBallRotating ? p->m_rotationSpeed : 0;
        s.drawnX = p->m_shipRotation.x, s.drawnY = p->m_shipRotation.y;
        if (p->m_isSideways) std::swap(s.drawnX, s.drawnY), s.angle = -s.angle, s.spin = -s.spin; // mirrored
        s.mode = p->m_isShip ? sim::Ship : p->m_isBall ? sim::Ball : p->m_isBird ? sim::Ufo : p->m_isDart ? sim::Wave : p->m_isRobot ? sim::Robot : p->m_isSpider ? sim::Spider : p->m_isSwing ? sim::Swing : sim::Cube;
        s.mini = p->m_vehicleSize != 1, s.down = p->m_isUpsideDown, s.left = p->m_isGoingLeft;
        s.ground = p->m_isOnGround, s.ground2 = p->m_isOnGround2, s.boosted = p->m_maybeIsBoosted, s.gravityOff = p->m_isAccelerating;
        s.held = p->m_jumpBuffered, s.fresh = p->m_stateRingJump, s.released = p->m_touchedPad, s.padded = p->m_padRingRelated;
        s.dashing = p->m_isDashing;
        s.onSlope = p->m_isOnSlope, s.wasOnSlope = p->m_wasOnSlope, s.slopeTop = p->m_isCurrentSlopeTop, s.slopeFlip = p->m_slopeFlipGravityRelated;
        s.slopeUnder = p->m_maybeUpsideDownSlope, s.slopeCapped = p->m_unk3e0, s.slopeEnded = p->m_unk3e1;
        s.sticking = p->m_isCollidingWithSlope, s.seen = p->m_unk669, s.teleported = p->m_wasTeleported, s.outside = p->m_isOutOfBounds, s.ringReady = p->m_stateRingJump2;
        s.ballFast = p->m_isBallRotating, s.ballRing = p->m_isBallRotating2;
        auto count = [](int v) { return static_cast<int8_t>(std::clamp(v, 0, 9)); };
        s.hHead = count(p->m_stateHitHead), s.dSlide = count(p->m_stateDartSlide), s.jStop = count(p->m_stateNoAutoJump), s.fFlip = count(p->m_stateFlipGravity), s.force = count(p->m_stateForce), s.noBoost = count(p->m_stateBoostX);
        s.speed = p->m_playerSpeed;
        s.slopeV = p->m_slopeVelocity, s.slopeAngle = static_cast<float>(p->m_slopeRotation * 57.29577951308232);
        s.slopeV0 = p->m_currentSlopeYVelocity, s.slopeY = p->m_unk3d0;
        s.slopeLift = s.onSlope || s.wasOnSlope ? s.side() * .5 * (1 / std::max(.1, std::abs(std::cos(p->m_slopeRotation))) - 1) : 0;
        s.hold = p->m_accelerationOrSpeed, s.dashY = p->m_dashY, s.groundV = p->m_yVelocityRelated;
        auto when = [](double t) { return t == 0 ? -9 : t; };
        s.flipAt = when(p->m_lastFlipTime), s.modeAt = when(p->m_gameModeChangedTime), s.spiderAt = when(p->m_lastSpiderFlipTime), s.slopeAt = p->m_slopeStartTime;
        s.snapDist = p->m_snapDistance;
        s.owed = p->m_maybeReverseSpeed, s.owedNow = p->m_maybeReverseAcceleration;
        if (auto o = p->m_objectSnappedTo) { auto const at = o->getRealPosition(); s.snapped = o->m_objectType == GameObjectType::Solid ? id(o) : 0, s.snapX = at.x, s.snapY = at.y, s.snapMoves = !at.equals(o->m_lastPosition); }
        s.pushY = p->m_stateForceVector.y;
        s.standing = id(p->m_lastGroundObject), s.slopeOn = id(p->m_currentSlope), s.slope2 = id(p->m_currentSlope2), s.maybeSlope = id(p->m_currentPotentialSlope), s.slopeId = std::max(0, p->m_collidingWithSlopeId);
        s.lastTop = std::max(0, p->m_lastCollisionTop), s.lastBottom = std::max(0, p->m_lastCollisionBottom);
        size_t n = 0;
        for (auto o : geode::cocos::CCArrayExt<GameObject*>(p->m_touchingRings)) if (n < s.rings.size()) s.ringsNow |= p->m_touchedRings.contains(o->m_uniqueID) << n, s.rings[n++] = id(o);
    }
};

using T_ = GameObjectType;
static_assert(static_cast<int>(T_::Solid) == sim::Solid && static_cast<int>(T_::Hazard) == sim::Hazard && static_cast<int>(T_::InverseGravityPortal) == sim::GravityUp && static_cast<int>(T_::NormalGravityPortal) == sim::GravityDown
    && static_cast<int>(T_::ShipPortal) == sim::ShipPortal && static_cast<int>(T_::CubePortal) == sim::CubePortal && static_cast<int>(T_::YellowJumpPad) == sim::YellowPad && static_cast<int>(T_::PinkJumpPad) == sim::PinkPad
    && static_cast<int>(T_::GravityPad) == sim::GravityPad && static_cast<int>(T_::YellowJumpRing) == sim::YellowOrb && static_cast<int>(T_::PinkJumpRing) == sim::PinkOrb && static_cast<int>(T_::GravityRing) == sim::GravityOrb
    && static_cast<int>(T_::BallPortal) == sim::BallPortal && static_cast<int>(T_::RegularSizePortal) == sim::NormalSize && static_cast<int>(T_::MiniSizePortal) == sim::MiniSize && static_cast<int>(T_::UfoPortal) == sim::UfoPortal
    && static_cast<int>(T_::Modifier) == sim::Modifier && static_cast<int>(T_::Breakable) == sim::Breakable && static_cast<int>(T_::DualPortal) == sim::DualPortal && static_cast<int>(T_::SoloPortal) == sim::SoloPortal
    && static_cast<int>(T_::Slope) == sim::Slope && static_cast<int>(T_::WavePortal) == sim::WavePortal && static_cast<int>(T_::RobotPortal) == sim::RobotPortal && static_cast<int>(T_::TeleportPortal) == sim::Teleport
    && static_cast<int>(T_::GreenRing) == sim::GreenOrb && static_cast<int>(T_::DropRing) == sim::BlackOrb && static_cast<int>(T_::SpiderPortal) == sim::SpiderPortal && static_cast<int>(T_::RedJumpPad) == sim::RedPad
    && static_cast<int>(T_::RedJumpRing) == sim::RedOrb && static_cast<int>(T_::CustomRing) == sim::CustomOrb && static_cast<int>(T_::DashRing) == sim::DashOrb && static_cast<int>(T_::GravityDashRing) == sim::GravityDashOrb
    && static_cast<int>(T_::Special) == sim::Special && static_cast<int>(T_::SwingPortal) == sim::SwingPortal && static_cast<int>(T_::GravityTogglePortal) == sim::GravityToggle && static_cast<int>(T_::SpiderOrb) == sim::SpiderOrb
    && static_cast<int>(T_::SpiderPad) == sim::SpiderPad && static_cast<int>(T_::TeleportOrb) == sim::TeleportOrb && static_cast<int>(T_::AnimatedHazard) == sim::MovingHazard);

} // namespace genie
