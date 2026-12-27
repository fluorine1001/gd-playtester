#pragma once
#include "../core/Gameplay.hpp"
#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <functional>

// The playtest window, opened from the pause menu.
class Panel : public geode::Popup {
public:
    static void open();
    static cocos2d::ccColor3B colorOf(int group);

protected:
    bool init() ;
    void onClose(cocos2d::CCObject*) override;
    void refresh();
    void buildSetup();
    void openEditor(bool section);
    void buildList();
    void buildGraph();
    void buildDetails();
    void buildMarks();
    void buildTabs();
    void buildNothing();
    void select(int group);               // -1: the overall rating
    void tick(float);
    void say(std::string const& text);

    cocos2d::CCLabelBMFont* text(std::string const& s, char const* font, float scale, cocos2d::CCPoint at, cocos2d::CCPoint anchor = {0, .5f}, float maxWidth = 0);
    CCMenuItemSpriteExtra* button(char const* caption, char const* bg, float scale, cocos2d::CCPoint at, std::function<void()> action, bool enabled = true);
    // Runs after the click has been handled, because actions may rebuild or close this window.
    void later(std::function<void()> action);
    void box(cocos2d::CCRect area);

    cocos2d::CCNode* m_content = nullptr;
    cocos2d::CCMenu* m_menu = nullptr;
    cocos2d::CCLabelBMFont* m_status = nullptr;
    geode::TextInput* m_end = nullptr;
    int m_page = 0;
    // What the graph and the box under it show; kept while the game runs.
    static inline bool s_gameplay = false;
    static inline int s_element = (int)gdp::Element::Fun;
    std::string m_error;
};
