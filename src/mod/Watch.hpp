// Records what is on the screen while a part is scanned.
#pragma once
#include "../core/Sight.hpp"
#include <Geode/Geode.hpp>
#include <vector>

class Watch {
public:
    void clear() { *this = Watch(); }
    void add(GameObject* object, int index, gdp::Object const& o); // something the player has to see
    void begin(PlayLayer* layer);                                  // after the last add()
    void step(PlayLayer* layer);                                   // once per step of the scan
    gdp::Screen finish();
private:
    // Many levels hide the obstacles and draw something else over them: what is drawn at the place counts.
    struct Cover { GameObject* object; float fit, dx, dy; };       // fit: 0-1, like the obstacle in size and place
    struct Obstacle { GameObject* object; int index; std::vector<Cover> covers; };
    std::vector<Obstacle> m_obstacles;
    gdp::Screen m_screen;
    int m_inside = 0;                                              // steps with the icon in the recorded picture
    bool m_anything = false;                                       // some obstacle was drawn
};
