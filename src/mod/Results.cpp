#include "Results.hpp"
#include "Session.hpp"
#include <algorithm>
#include <ctime>

using namespace geode::prelude;

namespace {
constexpr float kWidth = 360, kHeight = 250, kRow = 28;
constexpr int kRows = 5;
const CCRect kList{12, 40, 336, 148};

std::string when(int64_t seconds) {
    const std::time_t t = (std::time_t)seconds;
    char text[32] = "";
    std::tm parts{};
    if (!localtime_s(&parts, &t)) std::strftime(text, sizeof text, "%Y-%m-%d %H:%M", &parts);
    return text;
}
} // namespace

void Results::open(std::function<void()> changed) {
    if (!PlayLayer::get() || CCScene::get()->getChildByID("results"_spr)) return;
    auto window = new Results();
    window->m_changed = std::move(changed);
    if (!window->init()) { delete window; return; }
    window->autorelease();
    window->setID("results"_spr);
    window->show();
}

bool Results::init() {
    if (!Popup::init(kWidth, kHeight, "GJ_square01.png")) return false;
    setTitle("Saved results", "goldFont.fnt", .7f, 17.f);
    m_files = listResults(PlayLayer::get());
    refresh();
    return true;
}

void Results::later(std::function<void()> action) {
    queueInMainThread([self = Ref(this), action = std::move(action)] { action(); });
}

CCMenuItemSpriteExtra* Results::button(char const* caption, char const* bg, float scale, CCPoint at, std::function<void()> action, bool enabled) {
    auto sprite = ButtonSprite::create(caption, "bigFont.fnt", bg, .8f);
    sprite->setScale(scale);
    auto item = CCMenuItemExt::createSpriteExtra(sprite, [this, action = std::move(action)](auto) { later(action); });
    item->setPosition(at);
    if (!enabled) { item->setEnabled(false); sprite->setColor({120, 120, 120}); sprite->setCascadeColorEnabled(true); }
    m_menu->addChild(item);
    return item;
}

void Results::say(std::string const& text, bool bad) { m_said = text; m_bad = bad; refresh(); }

void Results::refresh() {
    auto& s = Session::get();
    const std::string typed = m_name ? std::string(m_name->getString()) : s.name;
    if (m_content) m_content->removeFromParent();
    m_content = CCNode::create();
    m_content->setContentSize({kWidth, kHeight});
    m_mainLayer->addChild(m_content, 1);
    m_menu = CCMenu::create();
    m_menu->setPosition({0, 0});
    m_content->addChild(m_menu, 3);
    auto text = [&](std::string const& t, char const* font, float scale, CCPoint at, CCPoint anchor, float width, ccColor3B color = {255, 255, 255}) {
        auto l = CCLabelBMFont::create(t.c_str(), font);
        l->setAnchorPoint(anchor); l->setPosition(at); l->setColor(color);
        l->limitLabelWidth(width, scale, .1f);
        m_content->addChild(l, 2);
    };

    // The result that is shown now
    const float y = 207;
    m_name = TextInput::create(230, "Name", "chatFont.fnt");
    m_name->setCommonFilter(CommonFilter::Any);
    m_name->setMaxCharCount(40);
    m_name->setString(typed);
    m_name->setScale(.8f);
    m_name->setPosition({104, y});
    m_name->setEnabled(s.any());
    m_content->addChild(m_name, 3);
    button("Save", "GJ_button_01.png", .55f, {230, y}, [this] { save(); }, s.any());
    button("Clear", "GJ_button_06.png", .55f, {306, y}, [this] { clear(); }, s.any());

    auto bg = NineSlice::create("square02b_001.png");
    bg->setColor({0, 0, 0}); bg->setOpacity(85); bg->setScaleMultiplier(.4f);
    bg->setContentSize(kList.size); bg->setAnchorPoint({0, 0}); bg->setPosition(kList.origin);
    m_content->addChild(bg);

    const int total = (int)m_files.size(), pages = std::max(1, (total + kRows - 1) / kRows);
    m_page = std::clamp(m_page, 0, pages - 1);
    if (!total) text("Nothing saved for this level yet.", "bigFont.fnt", .35f, {kList.getMidX(), kList.getMidY()}, {.5f, .5f}, kList.size.width - 16);
    for (int r = 0; r < kRows && m_page * kRows + r < total; ++r) {
        auto const& file = m_files[m_page * kRows + r];
        auto const& i = file.info;
        const float at = kList.getMaxY() - 4 - kRow * (r + .5f), left = kList.getMinX() + 8;
        auto row = NineSlice::create("square02b_001.png");
        row->setScaleMultiplier(.3f); row->setColor({130, 70, 35});
        row->setContentSize({kList.size.width - 8, kRow - 2}); row->setPosition({kList.getMidX(), at});
        m_content->addChild(row, 1);
        text(i.name, "chatFont.fnt", .6f, {left, at + 6}, {0, .5f}, 180);
        text(fmt::format("{}   {:.1f}-{:.1f}%   {}", when(i.time), i.from, i.to, i.types ? fmt::format("{} type{}", i.types, i.types == 1 ? "" : "s") : "no way through"),
            "chatFont.fnt", .45f, {left, at - 6}, {0, .5f}, 180, {215, 190, 160});
        if (i.types) text(fmt::format("{:.1f}", i.rating), "goldFont.fnt", .5f, {left + 218, at}, {1, .5f}, 32);
        button("Load", "GJ_button_01.png", .45f, {left + 252, at}, [this, file] { load(file); });
        auto cross = CCSprite::createWithSpriteFrameName("GJ_deleteIcon_001.png");
        cross->setScale(.55f);
        auto item = CCMenuItemExt::createSpriteExtra(cross, [this, file](auto) {
            later([this, file] {
                createQuickPopup("Delete", fmt::format("Delete <cy>{}</c>?", file.info.name), "Cancel", "Delete", [self = Ref(this), file](auto, bool yes) {
                    if (!yes) return;
                    const bool done = removeResult(file.path);
                    self->m_files = listResults(PlayLayer::get());
                    self->say(done ? "Deleted." : "The file could not be deleted.", !done);
                });
            });
        });
        item->setPosition({left + 304, at});
        m_menu->addChild(item);
    }
    if (pages > 1) {
        text(fmt::format("{}/{}", m_page + 1, pages), "bigFont.fnt", .3f, {kWidth - 58, 24}, {.5f, .5f}, 40);
        for (int dir : {-1, 1}) {
            auto arrow = CCSprite::createWithSpriteFrameName("GJ_arrow_03_001.png");
            arrow->setScale(.4f);
            arrow->setFlipX(dir > 0);
            auto item = CCMenuItemExt::createSpriteExtra(arrow, [this, dir, pages](auto) { later([this, dir, pages] { m_page = (m_page + dir + pages) % pages; refresh(); }); });
            item->setPosition({kWidth - 58 + dir * 32.f, 24});
            m_menu->addChild(item);
        }
    }
    const std::string foot = !m_said.empty() ? m_said : "The last result of a level stays by itself. Save it to keep it after the next analysis.";
    text(foot, "chatFont.fnt", .55f, {14, 24}, {0, .5f}, pages > 1 ? 240 : 332, m_said.empty() ? ccColor3B{215, 190, 160} : m_bad ? ccColor3B{255, 120, 120} : ccColor3B{125, 255, 100});
    m_said.clear();
}

void Results::save() {
    auto& s = Session::get();
    auto layer = PlayLayer::get();
    if (!layer || !s.any()) return;
    std::string name = m_name->getString();
    if (name.find_first_not_of(' ') == std::string::npos) name = fmt::format("{:.1f}-{:.1f}%", s.resultPart().from, s.resultPart().to);
    auto saved = s.snapshot(layer);
    saved.info.name = name;
    if (!addResult(saved)) { say("The file could not be written.", true); return; }
    s.name = name;
    writeLast(layer, saved); // which now knows that it has a name
    m_name->setString(name);
    m_files = listResults(layer);
    m_page = 0;
    say("Saved.", false);
}

void Results::load(ResultFile const& file) {
    auto& s = Session::get();
    if (!s.any() || !s.name.empty()) { replaceWith(file); return; }
    createQuickPopup("Load", "The result shown now has <cr>not been saved</c>. Replace it?", "Cancel", "Replace", [self = Ref(this), file](auto, bool yes) { if (yes) self->replaceWith(file); });
}

void Results::replaceWith(ResultFile const& file) {
    auto layer = PlayLayer::get();
    auto saved = readResult(file.path);
    if (!layer || !saved) { say("The file is damaged or from a newer version.", true); return; }
    writeLast(layer, *saved); // it stays like one that was just found
    Session::get().restore(layer, std::move(*saved));
    m_changed();
    onClose(nullptr);
}

void Results::clear() {
    createQuickPopup("Clear", Session::get().name.empty() ? "The result shown now has <cr>not been saved</c>. Clear it?" : "Clear the result shown now? The saved one stays.", "Cancel", "Clear",
        [self = Ref(this)](auto, bool yes) {
            auto layer = PlayLayer::get();
            if (!yes || !layer) return;
            Session::get().clear(layer);
            self->m_name->setString("");
            self->m_changed();
            self->say("Cleared.", false);
        });
}
