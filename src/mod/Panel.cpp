#include "Panel.hpp"
#include "Results.hpp"
#include "Session.hpp"
#include "ZoneEditor.hpp"
#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

using namespace geode::prelude;

namespace {
constexpr float kWidth = 460, kHeight = 284;
constexpr int kRows = 5; // types on a page, under the row for all of them
const CCRect kList{12, 42, 150, 172}, kGraph{170, 108, 278, 106}, kDetails{170, 42, 278, 60};

// Colours of the default player palette.
const ccColor3B kColors[] = {{125, 255, 0}, {0, 200, 255}, {255, 185, 0}, {255, 75, 75}, {185, 110, 255}, {255, 125, 215}, {0, 255, 175}, {255, 255, 100}};
const ccColor3B kFactorColors[] = {{0, 200, 255}, {125, 255, 0}, {255, 75, 75}, {255, 185, 0}, {185, 110, 255}, {255, 125, 0}, {200, 200, 200}, {255, 125, 215}};

ccColor4F tint(ccColor3B c, float a = 1) { return {c.r / 255.f, c.g / 255.f, c.b / 255.f, a}; }

// What sets a type apart: the things it uses, and a number for the ways that use the same.
std::string describe(size_t index) {
    auto uses = [](gdp::Group const& g) {
        std::vector<std::pair<std::string, int>> parts;
        for (auto const& e : g.type) {
            const char* name = e.kind == gdp::EventKind::Orb ? "Orb" : e.kind == gdp::EventKind::Pad ? "Pad" : e.kind == gdp::EventKind::Teleport ? "Portal"
                : e.kind == gdp::EventKind::Trigger ? "Trigger" : nullptr;
            if (!name) continue;
            auto at = std::find_if(parts.begin(), parts.end(), [&](auto const& p) { return p.first == name; });
            if (at == parts.end()) parts.push_back({name, 1}); else ++at->second;
        }
        std::string out;
        for (auto const& [name, n] : parts) out += fmt::format(", {} x{}", name, n);
        return out;
    };
    auto const& groups = Session::get().groups;
    const std::string own = uses(groups[index].play);
    int way = 1;
    for (size_t i = 0; i < index; ++i) way += uses(groups[i].play) == own;
    return fmt::format("Way {}{}", way, own);
}
} // namespace

ccColor3B Panel::colorOf(int group) { return kColors[group % std::size(kColors)]; }

void Panel::open() {
    if (CCScene::get()->getChildByID("panel"_spr)) return;
    Session::get().recall(PlayLayer::get());
    auto panel = new Panel();
    if (!panel->init()) { delete panel; return; }
    panel->autorelease();
    panel->setID("panel"_spr);
    panel->show();
}

bool Panel::init() {
    if (!Popup::init(kWidth, kHeight, "GJ_square01.png")) return false;
    setTitle("Playtester", "goldFont.fnt", .75f, 17.f);
    m_page = Session::get().selected / kRows;
    refresh();
    schedule(schedule_selector(Panel::tick), 0.f);
    return true;
}

void Panel::onClose(CCObject* sender) {
    unschedule(schedule_selector(Panel::tick));
    if (auto layer = PlayLayer::get()) Session::get().keep(layer);
    Popup::onClose(sender);
}

void Panel::tick(float) {
    auto& s = Session::get();
    if (s.phase == Session::Phase::Searching) {
        s.serve(PlayLayer::get());
        if (m_status) m_status->setString(fmt::format("Analyzing... {}%{}", (int)(s.progress() * 100), s.stuck() ? " (goes on when the level is resumed)" : "").c_str());
    }
    const auto news = s.update();
    if (news == Session::News::Finished) refresh();
    else if (news == Session::News::Proving) {
        // The game has to run for this.
        auto layer = PlayLayer::get();
        onClose(nullptr);
        if (layer) s.prove(layer);
    }
}

CCLabelBMFont* Panel::text(std::string const& str, char const* font, float scale, CCPoint at, CCPoint anchor, float maxWidth) {
    auto label = CCLabelBMFont::create(str.c_str(), font);
    label->setAnchorPoint(anchor);
    label->setPosition(at);
    label->setScale(scale);
    if (maxWidth > 0) label->limitLabelWidth(maxWidth, scale, .1f);
    m_content->addChild(label, 2);
    return label;
}

CCMenuItemSpriteExtra* Panel::button(char const* caption, char const* bg, float scale, CCPoint at, std::function<void()> action, bool enabled) {
    auto sprite = ButtonSprite::create(caption, "bigFont.fnt", bg, .8f);
    sprite->setScale(scale);
    auto item = CCMenuItemExt::createSpriteExtra(sprite, [this, action = std::move(action)](auto) { later(action); });
    item->setPosition(at);
    if (!enabled) { item->setEnabled(false); sprite->setColor({120, 120, 120}); sprite->setCascadeColorEnabled(true); }
    m_menu->addChild(item);
    return item;
}

void Panel::later(std::function<void()> action) {
    queueInMainThread([self = Ref(this), action = std::move(action)] { action(); });
}

void Panel::box(CCRect area) {
    auto bg = NineSlice::create("square02b_001.png");
    bg->setColor({0, 0, 0});
    bg->setOpacity(85);
    bg->setScaleMultiplier(.4f);
    bg->setContentSize(area.size);
    bg->setAnchorPoint({0, 0});
    bg->setPosition(area.origin);
    m_content->addChild(bg);
}

void Panel::say(std::string const& t) { m_error = t; refresh(); }

void Panel::refresh() {
    if (m_content) m_content->removeFromParent();
    m_content = CCNode::create();
    m_content->setContentSize({kWidth, kHeight});
    m_mainLayer->addChild(m_content, 1);
    m_menu = CCMenu::create();
    m_menu->setPosition({0, 0});
    m_content->addChild(m_menu, 3);
    m_status = nullptr; m_end = nullptr;

    buildSetup();
    // The editor takes the whole screen; afterwards this window opens again.
    button("Edit in level", "GJ_button_05.png", .42f, {kWidth - 52, 266}, [this] {
        openEditor(false);
    }, Session::get().phase == Session::Phase::Idle);
    button("Save/Load", "GJ_button_05.png", .42f, {328, 266}, [this] {
        Results::open([self = Ref(this)] { self->refresh(); });
    }, Session::get().phase == Session::Phase::Idle);
    box(kList); box(kGraph); box(kDetails);
    auto& s = Session::get();
    if (m_error.empty()) m_error = std::exchange(s.trouble, {});
    if (s.groups.empty()) {
        const bool busy = s.phase == Session::Phase::Searching;
        std::string line = s.phase == Session::Phase::Proving ? s.provingText() + ". Resume to go on." : busy ? fmt::format("Analyzing... {}%", (int)(s.progress() * 100)) : !s.message.empty() ? s.message : "Pick a start and an end, then press Analyze.";
        m_status = text(line, "bigFont.fnt", .35f, {kGraph.getMidX(), kGraph.getMidY()}, {.5f, .5f}, kGraph.size.width - 16);
    } else {
        buildList();
        if (s.showOverall && !s.overall.known) buildNothing();
        else { buildGraph(); buildTabs(); s_gameplay ? buildMarks() : buildDetails(); }
    }

    // Bottom row
    auto layer = PlayLayer::get();
    const bool any = !s.groups.empty();
    if (s.phase == Session::Phase::Searching || s.phase == Session::Phase::Proving) {
        button("Stop", "GJ_button_06.png", .55f, {40, 23}, [this] { Session::get().stop(); refresh(); });
    } else if (any) {
        button("Play", "GJ_button_01.png", .55f, {40, 23}, [this, layer] {
            auto& now = Session::get();
            int group = now.selected;
            if (now.showOverall && now.overall.known) // the way most players take
                group = (int)(std::max_element(now.overall.shares.begin(), now.overall.shares.end()) - now.overall.shares.begin());
            onClose(nullptr);
            now.play(layer, group);
        });
        button("Check all", "GJ_button_02.png", .55f, {112, 23}, [this, layer] { onClose(nullptr); Session::get().checkAll(layer); });
        button(s.showPaths ? "Paths: on" : "Paths: off", s.showPaths ? "GJ_button_02.png" : "GJ_button_04.png", .55f, {203, 23},
            [this, layer] { Session::get().togglePaths(layer); refresh(); });
    }
    else if (s.attempt) {
        button("Watch furthest try", "GJ_button_01.png", .5f, {84, 23}, [this, layer] { onClose(nullptr); Session::get().play(layer, 0); });
        button("Open report", "GJ_button_02.png", .5f, {212, 23}, [] { utils::file::openFolder(Session::reports().string()); });
    }
    std::string foot = m_error;
    if (foot.empty() && any) {
        foot = s.message;
        if (s.elsewhere(layer)) foot = fmt::format("{:.1f}-{:.1f}%: ", s.resultPart().from, s.resultPart().to) + foot; // another part is set up now
        if (!s.remark.empty()) foot += ". " + s.remark;
        else if (!s.notes.empty()) { foot += ". Not covered: "; for (size_t i = 0; i < s.notes.size(); ++i) foot += (i ? ", " : "") + s.notes[i]; }
        else if (s.coarse) foot += ". Very tight gaps may be missing";
    }
    if (foot.empty() && s.attempt) foot = !s.remark.empty() ? s.remark : "The report holds this part for a closer look.";
    if (!foot.empty()) {
        auto l = text(foot, "chatFont.fnt", .6f, {kWidth - 14, 23}, {1, .5f}, any ? 185 : s.attempt ? 170 : 380);
        if (!m_error.empty()) l->setColor({255, 120, 120});
    }
    m_error.clear();
}

void Panel::openEditor(bool section) {
    onClose(nullptr);
    ZoneEditor::open([](bool areas, bool part) {
        // Other areas in the same part do not need another scan.
        if (!areas || part || !Session::get().searchAgain()) Panel::open();
    }, section);
}

void Panel::buildSetup() {
    auto& s = Session::get();
    auto layer = PlayLayer::get();
    const float y = 236;
    const bool idle = s.phase == Session::Phase::Idle;
    text("Start", "bigFont.fnt", .38f, {10, y}, {0, .5f}, 30);
    auto start = TextInput::create(58, "0", "bigFont.fnt");
    start->setCommonFilter(CommonFilter::Float);
    start->setMaxCharCount(7);
    start->setString(fmt::format("{:.2f}", s.startPercent(layer)));
    start->setScale(.7f);
    start->setPosition({64, y});
    // Where the level goes is worked out once, with the first character.
    start->setCallback([layer, route = gdp::Route()](std::string const& value) mutable {
        auto v = numFromString<float>(value);
        if (!v) return;
        if (route.empty()) route = Session::get().route(layer);
        Session::get().setStartPercent(layer, route, std::clamp(v.unwrap(), 0.f, 100.f));
    });
    start->setEnabled(idle);
    m_content->addChild(start, 3);
    text("%", "bigFont.fnt", .38f, {90, y});
    button("Set here", "GJ_button_04.png", .42f, {126, y}, [this, layer] {
        std::string error;
        Session::get().setStart(layer, error);
        say(error);
    }, idle);
    button(s.startAt() ? "Start pos: on" : "Start pos", s.startAt() ? "GJ_button_02.png" : "GJ_button_04.png", .42f, {68, 262}, [this] {
        openEditor(true);
    }, idle);
    text("End", "bigFont.fnt", .38f, {172, y});
    m_end = TextInput::create(58, "100", "bigFont.fnt");
    m_end->setCommonFilter(CommonFilter::Float);
    m_end->setMaxCharCount(7);
    m_end->setString(fmt::format("{:.2f}", s.endPercent()));
    m_end->setScale(.7f);
    m_end->setPosition({224, y});
    m_end->setCallback([](std::string const& value) {
        if (auto v = numFromString<float>(value)) Session::get().setEnd(std::clamp(v.unwrap(), 0.f, 100.f));
    });
    m_content->addChild(m_end, 3);
    text("%", "bigFont.fnt", .38f, {248, y});
    button("Set here", "GJ_button_04.png", .42f, {294, y}, [this, layer] { Session::get().setEnd(Session::get().percentNow(layer)); refresh(); }, idle);
    text("Max CPS", "bigFont.fnt", .3f, {334, y}, {0, .5f}, 40);
    auto cps = TextInput::create(42, "15", "bigFont.fnt");
    cps->setCommonFilter(CommonFilter::Uint);
    cps->setMaxCharCount(2);
    cps->setString(std::to_string(Mod::get()->getSettingValue<int64_t>("max-cps")));
    cps->setScale(.7f);
    cps->setPosition({391, y});
    cps->setCallback([](std::string const& value) {
        // Out-of-range numbers appear while typing; the last valid one stays in use.
        if (auto v = numFromString<int64_t>(value); v && v.unwrap() >= 4 && v.unwrap() <= 30) Mod::get()->setSettingValue<int64_t>("max-cps", v.unwrap());
    });
    m_content->addChild(cps, 3);
    button("Analyze", "GJ_button_01.png", .5f, {429, y}, [this, layer] {
        std::string error;
        // Closing first: the game has to run while the part is scanned.
        if (!Session::get().ready(layer, error)) { say(error); return; }
        onClose(nullptr);
        Session::get().analyze(layer, error);
    }, idle);
}

void Panel::select(int group) {
    auto& s = Session::get();
    s.showOverall = group < 0;
    if (group >= 0) s.selected = group;
    if (auto layer = PlayLayer::get()) s.drawPaths(layer);
    refresh();
}

void Panel::buildNothing() {
    text("Check at least one type to rate them together.", "bigFont.fnt", .35f, {kGraph.getMidX(), kGraph.getMidY()}, {.5f, .5f}, kGraph.size.width - 16);
}

void Panel::buildList() {
    auto& s = Session::get();
    const int total = (int)s.groups.size(), pages = (total + kRows - 1) / kRows;
    m_page = std::clamp(m_page, 0, pages - 1);
    const float rowHeight = 25, boxWidth = 20;
    const int counted = (int)std::count_if(s.groups.begin(), s.groups.end(), [](RatedGroup const& g) { return g.counted; });

    // Row 0 is the overall rating. The box in front of a type decides whether it takes part in it.
    struct Row { std::string title, sub, value; ccColor3B subColor; bool chosen, checked; int group; };
    auto show = [&](int place, Row const& row) {
        const float y = kList.getMaxY() - 4 - rowHeight * (place + .5f);
        auto node = CCNode::create();
        node->setContentSize({kList.size.width - 8 - boxWidth, rowHeight - 2});
        auto bg = NineSlice::create("square02b_001.png");
        bg->setScaleMultiplier(.3f);
        bg->setContentSize(node->getContentSize());
        bg->setPosition(node->getContentSize() / 2);
        bg->setColor(row.chosen ? ccColor3B{190, 110, 50} : ccColor3B{130, 70, 35});
        node->addChild(bg);
        const float right = node->getContentSize().width;
        const GLubyte opacity = row.checked ? 255 : 130;
        auto add = [&](std::string const& t, char const* font, float scale, CCPoint at, CCPoint anchor, float width, ccColor3B color) {
            auto l = CCLabelBMFont::create(t.c_str(), font);
            l->setAnchorPoint(anchor); l->setPosition(at); l->setColor(color); l->setOpacity(opacity);
            l->limitLabelWidth(width, scale, .1f);
            node->addChild(l, 1);
        };
        if (row.group >= 0) {
            const auto c = colorOf(row.group);
            auto mark = CCLayerColor::create({c.r, c.g, c.b, opacity}, 4, rowHeight - 8);
            mark->setPosition({4, 3});
            node->addChild(mark, 1);
        }
        const float left = row.group < 0 ? 6 : 12;
        add(row.title, row.group < 0 ? "goldFont.fnt" : "chatFont.fnt", row.group < 0 ? .4f : .55f, {left, 16}, {0, .5f}, right - left - 34, {255, 255, 255});
        add(row.sub, "chatFont.fnt", .45f, {left, 7}, {0, .5f}, right - left - 34, row.subColor);
        add(row.value, "goldFont.fnt", .5f, {right - 5, 12}, {1, .5f}, 30, {255, 255, 255});
        auto item = CCMenuItemExt::createSpriteExtra(node, [this, group = row.group](auto) { later([this, group] { select(group); }); });
        item->m_scaleMultiplier = 1.03f;
        item->setPosition({kList.getMaxX() - 4 - right / 2, y});
        m_menu->addChild(item);

        auto check = CCSprite::createWithSpriteFrameName(row.checked ? "GJ_checkOn_001.png" : "GJ_checkOff_001.png");
        check->setScale(.45f);
        auto toggle = CCMenuItemExt::createSpriteExtra(check, [this, group = row.group, on = !row.checked](auto) {
            later([this, group, on] {
                auto& s = Session::get();
                s.count(group, on);
                if (auto layer = PlayLayer::get()) s.drawPaths(layer);
                refresh();
            });
        });
        toggle->setPosition({kList.getMinX() + 4 + boxWidth / 2 - 1, y});
        m_menu->addChild(toggle);
    };
    const ccColor3B plain{215, 190, 160};
    show(0, {"Overall", fmt::format("{} of {} types", counted, total), s.overall.known ? fmt::format("{:.1f}", s.overall.rating) : "-", plain, s.showOverall, counted == total, -1});
    for (int r = 0; r < kRows; ++r) {
        const int i = m_page * kRows + r;
        if (i >= total) break;
        auto const& g = s.groups[i];
        Row row{describe(i), fmt::format("{} click{}", g.play.clicks, g.play.clicks == 1 ? "" : "s"), fmt::format("{:.1f}", g.difficulty.rating), plain, !s.showOverall && i == s.selected, g.counted, i};
        if (g.check == RatedGroup::Check::Died) { row.sub += fmt::format("  dies at {:.1f}%", g.checkPercent); row.subColor = {255, 120, 120}; }
        else {
            if (g.counted) row.sub += fmt::format(", taken {:.0f}%", 100 * s.overall.shares[i]);
            if (g.check == RatedGroup::Check::Passed) row.subColor = {125, 255, 100}; // got through in the game itself
        }
        show(r + 1, row);
    }
    if (pages > 1) {
        text(fmt::format("{}/{}", m_page + 1, pages), "bigFont.fnt", .28f, {kList.getMidX(), kList.getMinY() + 9}, {.5f, .5f});
        for (int dir : {-1, 1}) {
            auto arrow = CCSprite::createWithSpriteFrameName("GJ_arrow_03_001.png");
            arrow->setScale(.35f);
            arrow->setFlipX(dir > 0);
            auto item = CCMenuItemExt::createSpriteExtra(arrow, [this, dir, pages](auto) { later([this, dir, pages] { m_page = (m_page + dir + pages) % pages; refresh(); }); });
            item->setPosition({kList.getMidX() + dir * 34.f, kList.getMinY() + 9});
            m_menu->addChild(item);
        }
    }
}

void Panel::buildGraph() {
    auto& s = Session::get();
    const CCRect plot{kGraph.origin.x + 26, kGraph.origin.y + 16, kGraph.size.width - 34, kGraph.size.height - 32};
    auto draw = CCDrawNode::create();
    draw->m_bUseArea = false;
    m_content->addChild(draw, 1);
    const bool all = s.showOverall;
    auto const& chosen = s.groups[s.selected];
    auto const& marks = all ? s.overall.gameplay.marks : chosen.gameplay.marks;
    auto const& difficulty = all ? s.overall.curve : chosen.difficulty.curve;
    const float peak = all ? s.overall.peak : chosen.difficulty.peak;
    const int peakTick = all ? s.overall.peakTick : chosen.difficulty.peakTick;

    // The scale follows the selected type; harder ones are cut off at the top.
    float top = s_gameplay ? 10.f : std::max(10.f, peak * 1.15f);
    const float unit = std::pow(10.f, std::floor(std::log10(top / 3)));
    float step = unit;
    if (s_gameplay) step = 5;
    else for (float m : {1.f, 2.f, 5.f, 10.f}) if (top / (unit * m) <= 4) { step = unit * m; break; }
    const int last = std::max(1, (int)difficulty.size() - 1);
    const float from = s.percentAt(0), to = std::max(from + .01f, s.percentAt(last));
    auto place = [&](float percent, float value) {
        return CCPoint{plot.getMinX() + (percent - from) / (to - from) * plot.size.width, plot.getMinY() + std::clamp(value / top, 0.f, 1.f) * plot.size.height};
    };
    for (float v = 0; v <= top; v += step) {
        const float y = place(from, v).y;
        draw->drawSegment({plot.getMinX(), y}, {plot.getMaxX(), y}, .25f, {1, 1, 1, v == 0 ? .5f : .15f});
        text(fmt::format("{:g}", v), "chatFont.fnt", .4f, {plot.getMinX() - 3, y}, {1, .5f});
    }
    for (int k = 0; k <= 4; ++k) {
        const float p = from + (to - from) * k / 4, x = place(p, 0).x;
        draw->drawSegment({x, plot.getMinY()}, {x, plot.getMinY() - 2}, .25f, {1, 1, 1, .5f});
        text(fmt::format("{:.1f}%", p), "chatFont.fnt", .4f, {x, plot.getMinY() - 8}, {.5f, .5f});
    }

    auto curve = [&](std::vector<float> const& c, ccColor4F color, float width, bool fill) {
        const int ticks = s_gameplay ? gdp::Gameplay::kStride : 1; // steps per value
        const int stride = std::max(1, (int)c.size() / 220);
        for (int i = stride; i < (int)c.size(); i += stride) {
            CCPoint a = place(s.percentAt((i - stride) * ticks), c[i - stride]), b = place(s.percentAt(i * ticks), c[i]);
            if (fill) {
                CCPoint quad[] = {{a.x, plot.getMinY()}, a, b, {b.x, plot.getMinY()}};
                ccColor4F soft = color; soft.a = .25f;
                draw->drawPolygon(quad, 4, soft, 0, soft);
            }
            draw->drawSegment(a, b, width, color);
        }
    };
    const int first = m_page * kRows;
    for (int i = first; i < std::min((int)s.groups.size(), first + kRows); ++i)
        if (all ? s.groups[i].counted : i != s.selected)
            curve(s_gameplay ? s.groups[i].gameplay.marks[s_element].curve : s.groups[i].difficulty.curve, tint(colorOf(i), .45f), .35f, false);
    curve(s_gameplay ? marks[s_element].curve : difficulty, all ? ccColor4F{1, 1, 1, 1} : tint(colorOf(s.selected)), .8f, true);

    // Inputs under the curve; the redder the mark, the smaller the timing window.
    if (!all) for (auto const& in : chosen.play.inputs) {
        if (in.free || in.tick > last) continue;
        const float ease = std::clamp((in.window() - 1) / 20.f, 0.f, 1.f), x = place(s.percentAt(in.tick), 0).x;
        draw->drawSegment({x, plot.getMinY()}, {x, plot.getMinY() + (in.press ? 7.f : 4.f)}, .5f, {1, .25f + .75f * ease, .2f + .8f * ease, 1});
    }
    std::string note = fmt::format("Peak {:.1f} at {:.1f}%", peak, s.percentAt(peakTick));
    if (s_gameplay) {
        auto const& mark = marks[s_element];
        char const* name = gdp::elementName((gdp::Element)s_element);
        note = mark.known ? fmt::format("{}: lowest at {:.1f}%", name, s.percentAt(mark.worstTick))
             : (gdp::Element)s_element == gdp::Element::Sync ? "Sync: no song or too few clicks" : fmt::format("{}: too few clicks", name);
    }
    text(note, "chatFont.fnt", .5f, {kGraph.getMaxX() - 8, kGraph.getMaxY() - 8}, {1, .5f});
}

void Panel::buildTabs() {
    float x = kGraph.origin.x + 8;
    for (bool gameplay : {false, true}) {
        auto label = CCLabelBMFont::create(gameplay ? "Gameplay" : "Difficulty", "goldFont.fnt");
        label->setScale(.35f);
        if (gameplay != s_gameplay) label->setOpacity(110);
        auto item = CCMenuItemExt::createSpriteExtra(label, [this, gameplay](auto) { later([this, gameplay] { s_gameplay = gameplay; refresh(); }); });
        const float width = label->getScaledContentSize().width;
        item->setPosition({x + width / 2, kGraph.getMaxY() - 8});
        m_menu->addChild(item);
        x += width + 10;
    }
}

// The marks for the gameplay, each out of 10. Tapping one shows it in the graph.
void Panel::buildMarks() {
    auto& s = Session::get();
    auto const& marks = s.showOverall ? s.overall.gameplay.marks : s.groups[s.selected].gameplay.marks;
    constexpr int kColumns = 4;
    const float width = (kDetails.size.width - 8) / kColumns, height = (kDetails.size.height - 6) / 2;
    for (int e = 0; e < (int)gdp::Element::Count; ++e) {
        auto const& mark = marks[e];
        const float share = mark.known ? (float)(mark.value / 10) : 0;
        const ccColor3B color{(GLubyte)(255 * std::min(1.f, 2 - 2 * share)), (GLubyte)(255 * std::min(1.f, .3f + 1.2f * share)), 70};
        auto cell = CCNode::create();
        cell->setContentSize({width - 4, height - 3});
        if (e == s_element) {
            auto bg = NineSlice::create("square02b_001.png");
            bg->setScaleMultiplier(.25f);
            bg->setContentSize(cell->getContentSize());
            bg->setPosition(cell->getContentSize() / 2);
            bg->setColor({130, 70, 35});
            cell->addChild(bg);
        }
        auto add = [&](std::string const& t, char const* font, float scale, CCPoint at, CCPoint anchor, float limit) {
            auto l = CCLabelBMFont::create(t.c_str(), font);
            l->setAnchorPoint(anchor); l->setPosition(at);
            l->limitLabelWidth(limit, scale, .1f);
            cell->addChild(l, 1);
        };
        const float right = width - 8;
        add(gdp::elementName((gdp::Element)e), "chatFont.fnt", .48f, {4, height - 12}, {0, .5f}, right - 26);
        add(mark.known ? fmt::format("{:.1f}", mark.value) : "-", "goldFont.fnt", .38f, {right, height - 12}, {1, .5f}, 22);
        auto back = CCLayerColor::create({0, 0, 0, 110}, right - 4, 4);
        back->setPosition({4, 4});
        cell->addChild(back, 1);
        if (share > 0) {
            auto bar = CCLayerColor::create({color.r, color.g, color.b, 255}, (right - 4) * share, 4);
            bar->setPosition({4, 4});
            cell->addChild(bar, 2);
        }
        auto item = CCMenuItemExt::createSpriteExtra(cell, [this, e](auto) { later([this, e] { s_element = e; refresh(); }); });
        item->m_scaleMultiplier = 1.04f;
        item->setPosition({kDetails.origin.x + 4 + width * (e % kColumns + .5f), kDetails.getMaxY() - 3 - height * (e / kColumns + .5f)});
        m_menu->addChild(item);
    }
}

void Panel::buildDetails() {
    auto& s = Session::get();
    auto const& g = s.groups[s.selected];
    auto const& d = g.difficulty;
    const bool all = s.showOverall;
    const double rating = all ? s.overall.rating : d.rating;
    const float left = kDetails.origin.x + 8, top = kDetails.getMaxY();
    text(fmt::format("{:.1f}", rating), "goldFont.fnt", .7f, {left, top - 14}, {0, .5f}, 60);

    int tightest = 0;
    for (auto const& in : g.play.inputs) if (!in.free && in.tick < (int)d.curve.size() && (!tightest || in.window() < tightest)) tightest = in.window();
    std::string facts = tightest ? fmt::format("Tightest input {} frame{} ({:.1f} ms)   24 h precision {:.1f}", tightest, tightest == 1 ? "" : "s", tightest * 1000.f / gdp::kTps, d.precision24h)
                                 : "Nothing has to be timed";
    if (all) facts = fmt::format("The types that count are worth {:.1f} different way{}", s.overall.ways, s.overall.ways < 1.05 ? "" : "s");
    text(facts, "chatFont.fnt", .5f, {left + 66, top - (all ? 9 : 7)}, {0, .5f}, kDetails.size.width - 82);
    std::string second, taken;
    if (!all && g.counted && s.overall.known) { // who gets here at all
        const auto why = s.overall.why[s.selected];
        taken = fmt::format("Taken by {:.0f}% of players{}{}", 100 * s.overall.shares[s.selected], why == gdp::Reason::None ? "" : ", mostly because ", gdp::reasonText(why));
    }
    if (!all && g.check != RatedGroup::Check::None && g.drift > 0) second = fmt::format("Largest difference to the game: {:.2f} units", g.drift);
    else if (rating > 0) {
        second = "Passes in one try:";
        for (int i = 0; i < 2; ++i) second += fmt::format("{} {} {:.0f}%", i ? "," : "", i ? "gamer" : "average person", 100 * (all ? s.overallPass[i] : gdp::passChance(d, gdp::kPeople[i].c)));
    }
    // Three lines where there is something to say about the players, two otherwise.
    const float line = taken.empty() ? 20 : 15.5f;
    if (!second.empty()) text(second, "chatFont.fnt", .45f, {left + 66, top - line}, {0, .5f}, kDetails.size.width - 82);
    if (!taken.empty()) text(taken, "chatFont.fnt", .45f, {left + 66, top - 23.5f}, {0, .5f}, kDetails.size.width - 82);

    // One bar split into the things that make it hard.
    auto draw = CCDrawNode::create();
    draw->m_bUseArea = false;
    m_content->addChild(draw, 1);
    const float width = kDetails.size.width - 16;
    float x = left;
    int shown = 0;
    for (int f = 0; f < (int)gdp::Factor::Count; ++f) {
        const float share = rating > 0 ? (float)((all ? s.overall.factors[f] : d.share[f]) / rating) : 0;
        if (share < .005f) continue;
        draw->drawRect(CCPoint{x, top - 34}, CCPoint{x + share * width, top - 27}, tint(kFactorColors[f]), 0, tint(kFactorColors[f]));
        x += share * width;
        const CCPoint at{left + (shown % 4) * (width / 4), top - 42 - (shown / 4) * 10.f};
        draw->drawRect(CCPoint{at.x, at.y - 2.5f}, CCPoint{at.x + 5, at.y + 2.5f}, tint(kFactorColors[f]), 0, tint(kFactorColors[f]));
        text(fmt::format("{} {:.0f}%", gdp::factorName((gdp::Factor)f), share * 100), "chatFont.fnt", .45f, {at.x + 8, at.y}, {0, .5f}, width / 4 - 10);
        ++shown;
    }
}
