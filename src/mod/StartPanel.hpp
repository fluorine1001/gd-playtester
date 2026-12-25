#pragma once
#include "Session.hpp"
#include <Geode/ui/Popup.hpp>
#include <functional>

// Chooses where and in which state the part starts, with the options of the editor's start position.
class StartPanel : public geode::Popup {
public:
    // `done` gets the new start, or nothing if it was removed.
    using Done = std::function<void(std::optional<StartAt>)>;
    static void open(std::optional<StartAt> const& start, Done done);

protected:
    bool init(std::optional<StartAt> const& start, Done done);
    void refresh();
    void choice(float y, char const* name, std::string const& value, std::function<void(int)> change);
    void toggle(cocos2d::CCPoint at, char const* name, bool& value);
    void number(cocos2d::CCPoint at, char const* name, float& value);

    StartAt m_at;
    bool m_set = false;                   // there was one before
    Done m_done;
    cocos2d::CCNode* m_content = nullptr;
    cocos2d::CCMenu* m_menu = nullptr;
};
