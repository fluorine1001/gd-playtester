#pragma once
#include "Session.hpp"
#include <Geode/ui/Popup.hpp>
#include <functional>

// Chooses where and in which state the part starts, with the options of the editor's start position.
class StartPanel : public geode::Popup {
public:
    static void open(std::function<void()> done);

protected:
    bool init(std::function<void()> done);
    void refresh();
    void choice(float y, char const* name, std::string const& value, std::function<void(int)> change);
    void toggle(cocos2d::CCPoint at, char const* name, bool& value);
    void number(cocos2d::CCPoint at, char const* name, float& value);

    StartAt m_at;
    std::function<void()> m_done;
    cocos2d::CCNode* m_content = nullptr;
    cocos2d::CCMenu* m_menu = nullptr;
};
