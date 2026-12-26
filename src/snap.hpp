// exact copy of a players physics. gds own checkpoints forget half of it and then replays desync
#pragma once
#include <Geode/Geode.hpp>
#include <Geode/binding/PlayerObject.hpp>
#include <cstring>

namespace genie {

class Snap {
    std::vector<uint8_t> m_bytes;
    cocos2d::CCPoint m_pos;
    double m_x = 0, m_y = 0;
    float m_rotation = 0;
    bool m_impulseFix = false;
    std::vector<geode::Ref<cocos2d::CCObject>> m_rings;
    decltype(PlayerObject::m_rotateObjectsRelated) m_rotateObjects;
    decltype(PlayerObject::m_potentialSlopeMap) m_slopes;
    decltype(PlayerObject::m_ringRelatedSet) m_ringSet;
    decltype(PlayerObject::m_touchedRings) m_touched;
    decltype(PlayerObject::m_playerFollowFloats) m_follow;
    decltype(PlayerObject::m_jumpPadRelated) m_pads;
    decltype(PlayerObject::m_holdingButtons) m_holding;

    // the plain fields between all the containers, sprites and particles
    template <class F>
    static void eachRange(PlayerObject* p, F f) {
        auto run = [&](auto& first, auto& end) {
            auto a = reinterpret_cast<uint8_t*>(std::addressof(first));
            f(a, static_cast<size_t>(reinterpret_cast<uint8_t*>(std::addressof(end)) - a));
        };
        run(p->m_wasTeleported, p->m_collisionLogTop);
        run(p->m_lastCollisionBottom, p->m_dashFireSprite);
        run(p->m_isBallRotating, p->m_particleSystems);
        run(p->m_slopeAngleRadians, p->m_rotateObjectsRelated);
        run(p->m_rotationSpeed, p->m_ghostTrail);
        run(p->m_speedMultiplier, p->m_ringRelatedSet);
        run(p->m_objectSnappedTo, p->m_pendingCheckpoint);
        run(p->m_slopeRotation, p->m_touchingRings);
        run(p->m_lastActivatedPortal, p->m_playerFollowFloats);
        run(p->m_unk838, p->m_jumpPadRelated);
        run(p->m_lastMovedTime, p->m_holdingButtons);
        run(p->m_inputsLocked, p->m_currentRobotAnimation);
        run(p->m_isOutOfBounds, p->m_enableImpulseFix);
    }

public:
    bool valid() const { return !m_bytes.empty(); }

    void save(PlayerObject* p) { save(p, p->getPosition()); }

    void save(PlayerObject* p, cocos2d::CCPoint at) {
        m_bytes.clear();
        eachRange(p, [&](uint8_t* a, size_t n) { m_bytes.insert(m_bytes.end(), a, a + n); });
        m_impulseFix = p->m_enableImpulseFix;
        m_pos = at;
        m_x = p->m_positionX;
        m_y = p->m_positionY;
        m_rotation = p->getRotation();
        m_rings.clear();
        for (auto o : geode::cocos::CCArrayExt<cocos2d::CCObject*>(p->m_touchingRings)) m_rings.emplace_back(o);
        m_rotateObjects = p->m_rotateObjectsRelated;
        m_slopes = p->m_potentialSlopeMap;
        m_ringSet = p->m_ringRelatedSet;
        m_touched = p->m_touchedRings;
        m_follow = p->m_playerFollowFloats;
        m_pads = p->m_jumpPadRelated;
        m_holding = p->m_holdingButtons;
    }

    void load(PlayerObject* p) const {
        p->setPosition(m_pos);
        p->setRotation(m_rotation);
        size_t at = 0;
        eachRange(p, [&](uint8_t* a, size_t n) { std::memcpy(a, m_bytes.data() + at, n); at += n; });
        p->m_enableImpulseFix = m_impulseFix;
        p->m_positionX = m_x;
        p->m_positionY = m_y;
        p->m_touchingRings->removeAllObjects();
        for (auto& o : m_rings) p->m_touchingRings->addObject(o);
        p->m_rotateObjectsRelated = m_rotateObjects;
        p->m_potentialSlopeMap = m_slopes;
        p->m_ringRelatedSet = m_ringSet;
        p->m_touchedRings = m_touched;
        p->m_playerFollowFloats = m_follow;
        p->m_jumpPadRelated = m_pads;
        p->m_holdingButtons = m_holding;
        p->setObjectRectDirty(true);
        p->setOrientedRectDirty(true);
    }
};

} // namespace genie
