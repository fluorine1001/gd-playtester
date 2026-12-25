#include "StartPanel.hpp"

using namespace geode::prelude;

namespace {
constexpr float kWidth = 320, kHeight = 236;
const char* const kSpeeds[] = {"0.5x", "1x", "2x", "3x", "4x"};
}

void StartPanel::open(std::optional<StartAt> const& start, Done done) {
    auto panel = new StartPanel();
    if (!panel->init(start, std::move(done))) { delete panel; return; }
    panel->autorelease();
    panel->show();
}

bool StartPanel::init(std::optional<StartAt> const& start, Done done) {
    if (!Popup::init(kWidth, kHeight, "GJ_square01.png")) return false;
    m_done = std::move(done);
    setTitle("Start position", "goldFont.fnt", .7f, 17.f);
    m_set = start.has_value();
    m_at = start.value_or(Session::whereNow(PlayLayer::get()));
    refresh();
    return true;
}

void StartPanel::refresh() {
    if (m_content) m_content->removeFromParent();
    m_content = CCNode::create();
    m_content->setContentSize({kWidth, kHeight});
    m_mainLayer->addChild(m_content, 1);
    m_menu = CCMenu::create();
    m_menu->setPosition({0, 0});
    m_content->addChild(m_menu, 3);

    number({86, 188}, "X", m_at.x);
    number({216, 188}, "Y", m_at.y);
    choice(154, "Mode", gdp::modeName(m_at.mode), [this](int step) { m_at.mode = (gdp::Mode)(((int)m_at.mode + step + 8) % 8); });
    choice(124, "Speed", kSpeeds[m_at.speed], [this](int step) { m_at.speed = (m_at.speed + step + 5) % 5; });
    toggle({40, 92}, "Mini", m_at.mini);
    toggle({110, 92}, "Dual", m_at.dual);
    toggle({180, 92}, "Upside down", m_at.flipped);
    toggle({40, 64}, "Reverse", m_at.reverse);
    toggle({180, 64}, "Rotated gameplay", m_at.sideways);

    auto action = [this](char const* caption, char const* bg, float x, std::function<void()> f) {
        auto sprite = ButtonSprite::create(caption, "bigFont.fnt", bg, .8f);
        sprite->setScale(.5f);
        // Later, because the click may close or rebuild this window.
        auto item = CCMenuItemExt::createSpriteExtra(sprite, [this, f = std::move(f)](auto) { queueInMainThread([self = Ref(this), f] { f(); }); });
        item->setPosition({x, 26});
        m_menu->addChild(item);
    };
    action("Use", "GJ_button_01.png", 58, [this] { auto done = m_done; auto at = m_at; at.own = true; onClose(nullptr); done(at); });
    action("Player's place", "GJ_button_04.png", 150, [this] { m_at = Session::whereNow(PlayLayer::get()); refresh(); });
    if (m_set)
        action("Remove", "GJ_button_06.png", 256, [this] { auto done = m_done; onClose(nullptr); done({}); });
}

void StartPanel::number(CCPoint at, char const* name, float& value) {
    auto label = CCLabelBMFont::create(name, "bigFont.fnt");
    label->setScale(.45f);
    label->setPosition({at.x - 46, at.y});
    m_content->addChild(label);
    auto input = TextInput::create(110, name, "bigFont.fnt");
    input->setCommonFilter(CommonFilter::Float);
    input->setMaxCharCount(9);
    input->setString(fmt::format("{:.2f}", value));
    input->setScale(.75f);
    input->setPosition({at.x + 8, at.y});
    input->setCallback([&value](std::string const& text) { if (auto v = numFromString<float>(text)) value = v.unwrap(); });
    m_content->addChild(input, 3);
}

void StartPanel::choice(float y, char const* name, std::string const& value, std::function<void(int)> change) {
    auto label = CCLabelBMFont::create(name, "bigFont.fnt");
    label->setAnchorPoint({0, .5f});
    label->setScale(.42f);
    label->setPosition({34, y});
    m_content->addChild(label);
    auto shown = CCLabelBMFont::create(value.c_str(), "goldFont.fnt");
    shown->setScale(.6f);
    shown->setPosition({200, y + 1});
    m_content->addChild(shown);
    for (int step : {-1, 1}) {
        auto arrow = CCSprite::createWithSpriteFrameName("GJ_arrow_03_001.png");
        arrow->setScale(.45f);
        arrow->setFlipX(step > 0);
        auto item = CCMenuItemExt::createSpriteExtra(arrow, [this, step, change](auto) { queueInMainThread([self = Ref(this), step, change] { change(step); self->refresh(); }); });
        item->setPosition({200.f + step * 62, y});
        m_menu->addChild(item);
    }
}

void StartPanel::toggle(CCPoint at, char const* name, bool& value) {
    auto item = CCMenuItemExt::createTogglerWithStandardSprites(.55f, [&value](CCMenuItemToggler* t) { value = !t->isToggled(); });
    item->toggle(value);
    item->setPosition(at);
    m_menu->addChild(item);
    auto label = CCLabelBMFont::create(name, "bigFont.fnt");
    label->setAnchorPoint({0, .5f});
    label->setScale(.35f);
    label->setPosition({at.x + 13, at.y});
    m_content->addChild(label);
}
