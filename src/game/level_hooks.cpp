// Tells LevelEvents what happens in a level. It only looks: nothing in here changes how the game plays.
// The PlayLayer is still there after each of the game's own functions: even onQuit only asks for the next scene, and the old one
// goes away when the next frame begins.
#include "game/controller.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/EndLevelLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>

#include <string>
#include <type_traits>
#include <utility>

using namespace geode::prelude;
using gdr::steadyNow;
using gdr::game::Controller;
using gdr::game::LevelState;

namespace {

gdr::game::LevelEvents g_events;
static_assert(std::is_trivially_destructible_v<gdr::game::LevelEvents>);

LevelState stateOf(PlayLayer* play) {
    return {
        .flags = {.practice = play->m_isPracticeMode, .testMode = play->m_isTestMode, .ignoreDamage = play->m_ignoreDamageInAttempt},
        .best = play->m_level ? play->m_level->m_normalPercent.value() : 0,
        .checkpoints = play->m_checkpointArray ? static_cast<int>(play->m_checkpointArray->count()) : 0,
        .dead = play->m_player1 && play->m_player1->m_isDead,
    };
}

} // namespace

class $modify(GdrPlayLayer, PlayLayer) {
    struct Fields {
        int visit = 0;  // from LevelEvents::entered()
        // For every way out that none of the hooks below sees.
        ~Fields() { leave(visit); }
    };

    static void leave(int& visit) {
        if (visit == 0) return;
        if (auto* const session = Controller::get().session()) g_events.left(*session, visit, steadyNow());
        visit = 0;
    }

    void onEnterTransitionDidFinish() override {
        PlayLayer::onEnterTransitionDidFinish();
        auto* const session = Controller::get().session();
        if (!session || m_fields->visit != 0) return;
        gdr::LevelInfo level{m_level ? std::string(m_level->m_levelName) : std::string(), m_isPlatformer};
        m_fields->visit = g_events.entered(*session, std::move(level), stateOf(this), Controller::get().clock(), steadyNow());
    }

    void resetLevel() override {
        auto* const session = Controller::get().session();
        if (!session) return PlayLayer::resetLevel();
        auto const before = stateOf(this);
        PlayLayer::resetLevel();
        g_events.reset(*session, m_fields->visit, before, stateOf(this), Controller::get().clock(), steadyNow());
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) override {
        auto* const session = Controller::get().session();
        // At the start of a level the game lets the player touch a spike of its own, to see whether a mod switched dying off.
        bool const test = object && object == m_anticheatSpike;
        if (!session || test) return PlayLayer::destroyPlayer(player, object);
        auto const before = stateOf(this);
        auto const time = steadyNow();  // the crash sound starts inside the game's own function
        g_events.begin();
        PlayLayer::destroyPlayer(player, object);
        g_events.died(*session, m_fields->visit, before, stateOf(this), time);
    }

    void levelComplete() {
        auto* const session = Controller::get().session();
        if (!session) return PlayLayer::levelComplete();
        auto const time = steadyNow();
        g_events.begin();
        PlayLayer::levelComplete();
        g_events.completed(*session, m_fields->visit, stateOf(this), time);
    }

    void togglePracticeMode(bool practice) {
        auto* const session = Controller::get().session();
        if (!session) return PlayLayer::togglePracticeMode(practice);
        g_events.begin();
        PlayLayer::togglePracticeMode(practice);
        g_events.practiceSwitched(*session, m_fields->visit, stateOf(this), steadyNow());
    }

    void onQuit() {
        leave(m_fields->visit);
        PlayLayer::onQuit();
    }
};

// The Edit buttons go to the editor without onQuit.
class $modify(GdrPauseEdit, PauseLayer) {
    void goEdit() {
        if (auto* const play = PlayLayer::get()) GdrPlayLayer::leave(static_cast<GdrPlayLayer*>(play)->m_fields->visit);
        PauseLayer::goEdit();
    }
};

class $modify(GdrEndEdit, EndLevelLayer) {
    void goEdit() {
        if (m_playLayer) GdrPlayLayer::leave(static_cast<GdrPlayLayer*>(m_playLayer)->m_fields->visit);
        EndLevelLayer::goEdit();
    }
};
