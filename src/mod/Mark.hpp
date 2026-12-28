// A place in a flight from which the real game can go on: its own checkpoint, and what that leaves out.
//
// What a checkpoint of the game does not carry was measured by PathWeaver (gdsolver authors, MIT licence), whose list
// this follows. Nothing here is taken on trust: Physics compares every flight that starts from a mark with the
// recording it has the mark from, and flies some of them once more from an earlier mark or the start.
#pragma once
#include <Geode/Geode.hpp>
#include <memory>
#include <vector>

struct Flight;

class Mark {
public:
    int tick = 0; bool down = false;                                 // steps flown so far; whether the button is held

    // At the end of a frame. `last` is an earlier one, to share what has not changed.
    static std::shared_ptr<Mark> take(PlayLayer* layer, int tick, bool down, Mark const* last);
    void load(PlayLayer* layer) const;                               // restarts the level there
    bool empty() const { return !m_checkpoint; }
    void clear();                                                    // gives the memory back

    static size_t memory();                                          // what the whole game takes up, in bytes; 0 if not known
    static inline size_t each = 0;                                   // about how much one of them takes up
    static void seed();                                              // chance goes the same way in every flight
    static inline bool busy = false;                                 // the game must not notice
    static inline bool off = false;                                  // they do not work in this level

private:
    using Bytes = std::shared_ptr<std::vector<uint8_t> const>;
    struct Moved { GameObject* object; float offsets[10]; double x, y; float scaleX, scaleY; int stamp; bool skip; };
    struct Node { cocos2d::CCPoint position; float scaleX = 1, scaleY = 1, rotation = 0; };
    struct Cell { GameObject* object; int column, row; };
    geode::Ref<CheckpointObject> m_checkpoint;
    std::unique_ptr<GJGameState> m_state;
    std::vector<uint64_t> m_players; std::shared_ptr<Flight const> m_touched;
    std::vector<uint8_t> m_layer;                                    // members of the layer
    Node m_nodes[5];
    Bytes m_flags, m_chances;                                        // of every object
    std::vector<Moved> m_moved;
    std::vector<std::pair<GameObject*, cocos2d::CCPoint>> m_late;    // drawn somewhere else than they are
    std::vector<std::pair<GameObject*, cocos2d::CCPoint>> m_turned;
    std::vector<Cell> m_cells;
    std::vector<float> m_heights[2];                                 // where the players have been, for what follows them
    std::vector<GameObject*> m_area, m_areaDone; int m_areaIndex = 0, m_areaDoneIndex = 0;
    uint64_t m_seeds[3] = {}, m_seed = 0;
    bool m_damageVerified = true;
};
