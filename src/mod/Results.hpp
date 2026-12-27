#pragma once
#include "ResultStore.hpp"
#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <functional>

// The window with the saved results of the level, opened from the playtest window.
class Results : public geode::Popup {
public:
    static void open(std::function<void()> changed); // called when another result is shown, or none

protected:
    bool init();
    void refresh();
    void save();
    void load(ResultFile const& file);
    void replaceWith(ResultFile const& file);
    void clear();
    void say(std::string const& text, bool bad);
    CCMenuItemSpriteExtra* button(char const* caption, char const* bg, float scale, cocos2d::CCPoint at, std::function<void()> action, bool enabled = true);
    void later(std::function<void()> action);

    std::function<void()> m_changed;
    std::vector<ResultFile> m_files;
    cocos2d::CCNode* m_content = nullptr;
    cocos2d::CCMenu* m_menu = nullptr;
    geode::TextInput* m_name = nullptr;
    int m_page = 0;
    std::string m_said;
    bool m_bad = false;
};
