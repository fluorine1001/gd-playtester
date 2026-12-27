#include "ZoneEditor.hpp"
#include "Panel.hpp"
#include "Session.hpp"
#include "UiDump.hpp"
#include "ZoneStore.hpp"
#include <Geode/ui/BasedButtonSprite.hpp>
#include <Geode/utils/Keyboard.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <tuple>

using namespace geode::prelude;
using gdp::Kind;
using gdp::Point;
using gdp::Tool;
using gdp::Zone;

namespace {
// A bar above, the line of the whole level below, the tools at the left, what is chosen at the right. The rest is level.
constexpr float kTopBar = 30, kLine = 30, kTools = 36, kPanel = 158, kColumn = 300;
constexpr float kList = 104, kListRow = 17, kProperties = 338;
constexpr int kListRows = 8;
constexpr float kLineEdge = 18; // where the line of the level begins

float lineWidth() { return CCDirector::get()->getWinSize().width - 2 * kLineEdge; }

CCPoint cc(Point p) { return {p.x, p.y}; }

// Whether the game has a picture of this name; which ones there are depends on its version.
bool hasFrame(char const* name) {
    if (CCSpriteFrameCache::sharedSpriteFrameCache()->m_pSpriteFrames->objectForKey(name)) return true;
    log::warn("The game has no picture {}", name);
    return false;
}

// A button of the given size with something on it.
CCNode* face(char const* background, float width, float height, CCNode* top) {
    auto node = CCNode::create();
    node->setContentSize({width, height});
    auto back = NineSlice::create(background);
    back->setScaleMultiplier(std::min(1.f, height / 40));
    back->setContentSize({width, height});
    back->setPosition({width / 2, height / 2});
    node->addChild(back);
    top->setPosition({width / 2, height / 2 + 1});
    node->addChild(top, 1);
    return node;
}

const ccColor4F kGreen{.3f, 1, .3f, 1}, kGold{1, .8f, 0, 1}; // start and end

// The colours the game uses to show hitboxes.
ccColor4F boxColor(Kind kind) {
    switch (kind) {
        case Kind::Hazard: case Kind::AnimatedHazard: return {1, .2f, .2f, .9f};
        case Kind::Solid: case Kind::Breakable: case Kind::Slope: return {.25f, .55f, 1, .9f};
        default: return {.2f, 1, .35f, .9f};
    }
}
} // namespace

void ZoneEditor::open(Closed closed, bool section) {
    auto editor = new ZoneEditor();
    if (!editor->init(std::move(closed), section)) { delete editor; return; }
    editor->autorelease();
    editor->setID("zone-editor"_spr);
    editor->m_noElasticity = true;
    editor->show();
}

bool ZoneEditor::init(Closed closed, bool section) {
    auto layer = PlayLayer::get();
    const auto size = CCDirector::get()->getWinSize();
    if (!layer || !Popup::init(size.width, size.height)) return false;
    m_closed = std::move(closed);
    m_bgSprite->setVisible(false);
    m_closeBtn->setVisible(false);
    m_closeBtn->setEnabled(false);

    // The background and the ground of the level itself, in their colours at this moment.
    auto channel = [&](int id) { return layer->m_effectManager->getColorAction(id)->m_color; };
    auto back = layer->m_background && layer->m_background->getTexture() ? CCSprite::createWithTexture(layer->m_background->getTexture()) : CCSprite::create("game_bg_01_001.png");
    if (back) {
        back->setPosition(size / 2);
        back->setScale(std::max(size.width / back->getContentSize().width, size.height / back->getContentSize().height));
        back->setColor(channel(1000));
        m_mainLayer->addChild(back, 0);
    }
    m_ground = CCNode::create();
    m_mainLayer->addChild(m_ground, 1);
    const auto tile = fmt::format("groundSquare_{:02}_001.png", std::max(1, layer->m_levelSettings->m_groundIndex));
    for (int i = 0; i < 16; ++i) if (auto square = CCSprite::create(tile.c_str())) {
        square->setAnchorPoint({0, 1});
        square->setColor(channel(1001));
        m_ground->addChild(square);
    }
    m_grid = CCDrawNode::create(); m_grid->m_bUseArea = false;
    m_mainLayer->addChild(m_grid, 1);
    m_world = CCNode::create();
    m_mainLayer->addChild(m_world, 2);
    m_objects = CCNode::create();
    m_world->addChild(m_objects, 0);
    m_overlay = CCDrawNode::create(); m_overlay->m_bUseArea = false;
    m_world->addChild(m_overlay, 10);
    m_marks = CCDrawNode::create(); m_marks->m_bUseArea = false;
    m_world->addChild(m_marks, 11);
    for (auto& name : m_names) {
        name = CCLabelBMFont::create("", "bigFont.fnt");
        name->setAnchorPoint({.5f, 0});
        m_world->addChild(name, 12);
    }

    m_edit.zones = m_before = loadZones(layer->m_level);
    m_edit.grid = s_snap ? s_grid : 0; m_edit.snapToObjects = s_snap; m_edit.brush = s_brush;
    m_edit.choose(section ? Tool::Section : s_tool);
    m_edit.part = m_partBefore = Session::get().part(layer);
    m_edit.levelStart = Session::get().levelStart(layer); m_edit.begin = Session::get().levelStartPercent(layer);
    m_edit.route = Session::get().route(layer);
    for (size_t i = 1; i < m_edit.route.size(); ++i) {
        auto const &a = m_edit.route[i - 1], &b = m_edit.route[i];
        m_straight &= !b.left && !b.sideways && b.x >= a.x;
    }
    collect(layer);
    m_edit.bottom = m_bottom; m_edit.top = m_top;
    m_view = layer->m_player1->m_position;
    setMouseEnabled(true);
    setKeyboardEnabled(true);
    m_buttons = MouseInputEvent().listen([this](MouseInputData& data) { return mouseButton(data); });
    refresh();
    moveView(m_view);
    if (section) goToMark();
    schedule(schedule_selector(ZoneEditor::everyFrame));
    dumpUi(this, "playtester-editor");
    return true;
}

void ZoneEditor::onClose(CCObject* sender) {
    if (m_edit.busy()) m_edit.cancel();
    m_edit.finishPen();
    if (m_edit.tool() != Tool::Section) s_tool = m_edit.tool();
    s_brush = m_edit.brush;
    const bool part = m_edit.part != m_partBefore;
    if (auto layer = PlayLayer::get()) {
        saveZones(layer->m_level, m_edit.zones);
        if (part) Session::get().setPart(layer, m_edit.part);
    }
    m_buttons = {};
    unschedule(schedule_selector(ZoneEditor::everyFrame));
    setMouseEnabled(false);
    setKeyboardEnabled(false);
    queueInMainThread([closed = std::move(m_closed), areas = m_edit.zones != m_before, part] { if (closed) closed(areas, part); });
    Popup::onClose(sender);
}

// ---- the level ----------------------------------------------------------------------------------

void ZoneEditor::collect(PlayLayer* layer) {
    auto& session = Session::get();
    m_right = std::max(600.f, layer->m_levelLength); m_top = 600;
    for (auto obj : CCArrayExt<GameObject*>(layer->m_objects)) {
        if (!obj || obj == layer->m_anticheatSpike) continue;
        Item item{};
        item.matters = !obj->m_isNoTouch && session.readObject(obj, item.box);
        item.object = obj;
        // Triggers are invisible while playing; here they get the picture they have in the game's editor.
        if (typeinfo_cast<EffectGameObject*>(obj) && !item.matters) item.frame = ObjectToolbox::sharedState()->intKeyToFrame(obj->m_objectID);
        if (item.frame && !*item.frame) item.frame = nullptr;
        if (!item.matters && !item.frame && (!obj->getTexture() || obj->m_isInvisible)) continue;
        item.x = (float)obj->m_positionX; item.y = (float)obj->m_positionY;
        item.turnX = obj->getRotationX(); item.turnY = obj->getRotationY();
        item.scaleX = obj->m_scaleX; item.scaleY = obj->m_scaleY;
        item.flipX = obj->isFlipX(); item.flipY = obj->isFlipY();
        item.layer = (int)obj->m_zLayer ? (int)obj->m_zLayer : (int)obj->m_defaultZLayer;
        item.order = obj->m_zOrder ? obj->m_zOrder : obj->m_defaultZOrder;
        item.there = true;
        if (item.matters && obj->m_groupCount > 0) {
            // Things that move are shown where the player meets them, if the part has been scanned.
            const gdp::Pose now{item.box.x, item.box.y, item.box.angle, 1}, met = session.whereMet(obj, now);
            item.there = met.on != 0;
            item.x += met.x - now.x; item.y += met.y - now.y;
            const float turn = (met.angle - now.angle) * 57.29578f;
            item.turnX -= turn; item.turnY -= turn;
            item.box.x = met.x; item.box.y = met.y; item.box.angle = met.angle;
        }
        if (item.matters) {
            m_left = std::min(m_left, item.x - 300); m_right = std::max(m_right, item.x + 300);
            m_bottom = std::min(m_bottom, item.y - 300); m_top = std::max(m_top, item.y + 300);
            if (item.there) m_edit.objects.push_back(item.box);
        }
        m_items[(int)std::floor(item.x / kColumn)].push_back(item);
    }
    for (auto& [_, items] : m_items)
        std::stable_sort(items.begin(), items.end(), [](Item const& a, Item const& b) { return std::tie(a.layer, a.order) < std::tie(b.layer, b.order); });
}

namespace {
struct Paint { ccColor3B color; float opacity; bool blend; };

Paint paintOf(GameObject* obj, GJSpriteColor* color) {
    Paint paint{{255, 255, 255}, 1, false};
    if (!color) return paint;
    const int channel = color->m_colorID ? color->m_colorID : color->m_defaultColorID;
    if (channel == 1010) paint.color = {0, 0, 0}; // always black
    else if (channel > 0 && channel != 1011) {
        auto action = PlayLayer::get()->m_effectManager->getColorAction(channel);
        paint = {action->m_color, action->m_currentOpacity, action->m_blending};
    }
    if (color->m_usesHSV) paint.color = GameToolbox::transformColor(paint.color, color->m_hsv);
    return paint;
}

// A sprite with the parts it consists of.
CCSprite* copyOf(CCSprite* from, Paint const& paint, Paint const& detail, CCSprite* second, float fade) {
    auto sprite = CCSprite::createWithSpriteFrame(from->displayFrame());
    if (!sprite) return nullptr;
    sprite->setAnchorPoint(from->getAnchorPoint());
    sprite->setColor(paint.color);
    sprite->setOpacity((GLubyte)(std::clamp(paint.opacity * fade, 0.f, 1.f) * 255));
    for (auto child : CCArrayExt<CCNode*>(from->getChildren())) {
        auto part = typeinfo_cast<CCSprite*>(child);
        if (!part || part->getTexture() != from->getTexture()) continue; // a batch has one texture
        Paint own = part == second ? detail : paint;
        // Shadows inside blocks stay black and as faint as they are, whatever the colour of the block.
        if (auto c = part->getColor(); !(c.r | c.g | c.b) && (from->getColor().r | from->getColor().g | from->getColor().b)) own = {{0, 0, 0}, paint.opacity * part->getOpacity() / 255.f, false};
        auto copy = copyOf(part, own, detail, second, fade);
        if (!copy) continue;
        copy->setPosition(part->getPosition());
        copy->setRotationX(part->getRotationX()); copy->setRotationY(part->getRotationY());
        copy->setScaleX(part->getScaleX()); copy->setScaleY(part->getScaleY());
        copy->setFlipX(part->isFlipX()); copy->setFlipY(part->isFlipY());
        sprite->addChild(copy, part->getZOrder());
    }
    return sprite;
}
} // namespace

std::vector<CCNode*> ZoneEditor::buildColumn(std::vector<Item> const& items) {
    std::vector<CCNode*> column;
    // One batch for things of the same depth, texture and way of blending. The batches of all columns lie
    // side by side in one node, so that wide things keep their depth where they reach into the next column.
    std::map<std::tuple<int, bool, CCTexture2D*>, CCSpriteBatchNode*> batches;
    auto put = [&](CCSprite* sprite, Item const& item, bool blend) {
        const int depth = item.layer * 100000 + std::clamp(item.order, -49999, 49999);
        auto& batch = batches[{depth, blend, sprite->getTexture()}];
        if (!batch) {
            batch = CCSpriteBatchNode::createWithTexture(sprite->getTexture(), 64);
            if (blend) batch->setBlendFunc({GL_SRC_ALPHA, GL_ONE});
            m_objects->addChild(batch, depth);
            column.push_back(batch);
        }
        batch->addChild(sprite);
    };
    auto boxes = CCDrawNode::create();
    boxes->m_bUseArea = false;
    m_objects->addChild(boxes, 10000000);
    column.push_back(boxes);
    for (auto const& item : items) {
        if (!item.matters && !s_decoration) continue;
        auto pose = [&](CCSprite* sprite) {
            sprite->setPosition({item.x, item.y});
            sprite->setRotationX(item.turnX); sprite->setRotationY(item.turnY);
            sprite->setScaleX(item.scaleX); sprite->setScaleY(item.scaleY);
            sprite->setFlipX(item.flipX); sprite->setFlipY(item.flipY);
        };
        auto obj = item.object;
        if (item.frame) {
            if (auto sprite = CCSprite::createWithSpriteFrameName(item.frame)) { pose(sprite); put(sprite, item, false); }
        } else if (obj->getTexture()) {
            // What has been faded or switched off is not drawn, or a curtain could cover the level; what the player can
            // touch stays faintly visible.
            float fade = obj->getGroupDisabled() ? 0 : obj->groupOpacityMod();
            if (item.matters) fade = item.there ? std::max(fade, .35f) : .3f;
            else if (fade < .01f) continue;
            // A copy of the object with the colours its channels have right now, whether or not it is on screen in the game.
            const Paint base = paintOf(obj, obj->m_baseColor), detail = paintOf(obj, obj->m_detailColor);
            auto second = obj->m_colorSprite;
            const bool apart = second && second->getParent() != obj && second->getTexture(), below = apart && second->getZOrder() < obj->getZOrder();
            auto drawSecond = [&] { if (auto sprite = copyOf(second, detail, detail, nullptr, fade)) { pose(sprite); put(sprite, item, detail.blend); } };
            if (below) drawSecond();
            if (auto sprite = copyOf(obj, base, detail, second, fade)) { pose(sprite); put(sprite, item, base.blend); }
            if (apart && !below) drawSecond();
        }
        if (!item.matters || !item.there) continue;
        auto const& o = item.box;
        if (o.h > 5000 || o.w > 5000) continue;
        const ccColor4F line = boxColor(o.kind), none{0, 0, 0, 0};
        if (o.radius > 0) { boxes->drawCircle({o.x, o.y}, o.radius, none, .6f, line, 24); continue; }
        const float c = o.oriented ? std::cos(o.angle) : 1, s = o.oriented ? std::sin(o.angle) : 0;
        auto corner = [&](float x, float y) { x *= o.w / 2; y *= o.h / 2; return CCPoint{o.x + x * c - y * s, o.y + x * s + y * c}; };
        std::vector<CCPoint> p{corner(-1, -1), corner(1, -1), corner(1, 1), corner(-1, 1)};
        // A slope is the half of its box on the solid side.
        if (o.kind == Kind::Slope) p.erase(p.begin() + (o.slopeCeiling ? (o.slopeUp ? 1 : 0) : (o.slopeUp ? 3 : 2)));
        for (size_t i = 0; i < p.size(); ++i) boxes->drawSegment(p[i], p[(i + 1) % p.size()], .4f, line);
    }
    return column;
}

void ZoneEditor::loadColumns() {
    const float reach = getContentSize().width / 2 / m_zoom + kColumn / 2;
    const int first = (int)std::floor((m_view.x - reach) / kColumn), last = (int)std::floor((m_view.x + reach) / kColumn);
    for (auto it = m_columns.begin(); it != m_columns.end();) {
        if (it->first >= first - 1 && it->first <= last + 1) { ++it; continue; }
        for (auto node : it->second) node->removeFromParent();
        it = m_columns.erase(it);
    }
    int built = 0; // a few per frame, so that moving through the level does not stutter
    for (auto it = m_items.lower_bound(first); it != m_items.end() && it->first <= last && built < 3; ++it) {
        if (m_columns.contains(it->first)) continue;
        m_columns[it->first] = buildColumn(it->second);
        ++built;
    }
}

// The plays that were found and are still possible, to see which way is left to close, and where the player is now.
void ZoneEditor::drawPlays() {
    auto& session = Session::get();
    if (!m_plays) {
        m_plays = CCDrawNode::create();
        m_plays->m_bUseArea = false;
        m_world->addChild(m_plays, 5);
    }
    auto node = m_plays;
    node->clear();
    auto open = [&](int i) {
        auto const& p = session.groups[i].play.path;
        for (int k = 0; k <= session.groups[i].play.steps && k < (int)p.size(); k += 4) {
            gdp::Place place;
            place.mode = p[k].mode; place.mini = p[k].mini;
            const float percent = session.percentAt(k);
            if (gdp::closed(m_edit.zones, {p[k].x, p[k].y}, place.half(), 1, percent) || (p[k].dual && gdp::closed(m_edit.zones, {p[k].x2, p[k].y2}, place.half(), 2, percent))) return false;
        }
        return true;
    };
    auto line = [&](int i, ccColor4F color, float width) {
        auto const& p = session.groups[i].play.path;
        for (int k = 4; k <= session.groups[i].play.steps && k < (int)p.size(); k += 4) {
            if (std::hypot(p[k].x - p[k - 4].x, p[k].y - p[k - 4].y) > 60) continue; // teleported
            node->drawSegment({p[k - 4].x, p[k - 4].y}, {p[k].x, p[k].y}, width, color);
            if (p[k].dual && p[k - 4].dual) node->drawSegment({p[k - 4].x2, p[k - 4].y2}, {p[k].x2, p[k].y2}, width, color);
        }
    };
    auto tint = [](int i, float a) { auto c = Panel::colorOf(i); return ccColor4F{c.r / 255.f, c.g / 255.f, c.b / 255.f, a}; };
    for (int i = 0; i < (int)session.groups.size() && i < 12; ++i) if (i != session.selected && open(i)) line(i, tint(i, .5f), .5f);
    if (session.selected < (int)session.groups.size() && open(session.selected)) line(session.selected, tint(session.selected, 1), 1.2f);
    if (auto layer = PlayLayer::get()) {
        const CCPoint at = layer->m_player1->m_position;
        node->drawRect({at.x - 15, at.y - 15}, {at.x + 15, at.y + 15}, {1, 1, 1, .15f}, .8f, {1, 1, 1, .9f});
    }
}

// ---- the view -----------------------------------------------------------------------------------

CCPoint ZoneEditor::middle() const {
    const auto size = CCDirector::get()->getWinSize();
    return {(size.width - (m_edit.tool() == Tool::Section ? kPanel : 0)) / 2, (kLine + size.height - kTopBar) / 2};
}

Point ZoneEditor::toLevel(CCPoint p) const {
    const CCPoint c = middle();
    return {(p.x - c.x) / m_zoom + m_view.x, (p.y - c.y) / m_zoom + m_view.y};
}

void ZoneEditor::moveView(CCPoint to) {
    m_view = CCPoint{std::clamp(to.x, m_left, m_right), std::clamp(to.y, m_bottom, m_top)};
    applyView();
}

void ZoneEditor::zoomTo(float zoom, CCPoint around) {
    const Point fixed = toLevel(around);
    m_zoom = std::clamp(zoom, .15f, 6.f);
    const CCPoint c = middle();
    moveView({fixed.x - (around.x - c.x) / m_zoom, fixed.y - (around.y - c.y) / m_zoom});
    drawZones(); // lines and handles keep their width on screen
}

void ZoneEditor::applyView() {
    const CCPoint c = middle();
    m_world->setScale(m_zoom);
    m_world->setPosition({c.x - m_view.x * m_zoom, c.y - m_view.y * m_zoom});

    const auto size = CCDirector::get()->getWinSize();
    const Point low = toLevel({0, 0}), high = toLevel({size.width, size.height});
    if (auto squares = m_ground->getChildren(); squares && squares->count()) {
        const float width = static_cast<CCNode*>(squares->objectAtIndex(0))->getContentSize().width;
        // Zoomed out, the squares get wider than they are, or there would not be enough of them.
        const float wide = std::max(1.f, std::ceil((high.x - low.x) / width / (squares->count() - 1)));
        float x = std::floor(low.x / (width * wide)) * width * wide;
        for (auto square : CCArrayExt<CCNode*>(squares)) {
            square->setScaleX(m_zoom * wide); square->setScaleY(m_zoom);
            square->setPosition({c.x + (x - m_view.x) * m_zoom, c.y + (gdp::kGroundY - m_view.y) * m_zoom});
            x += width * wide;
        }
    }
    m_grid->clear();
    float step = 30;
    while (step * m_zoom < 7) step *= 5;
    auto screenX = [&](float x) { return c.x + (x - m_view.x) * m_zoom; };
    auto screenY = [&](float y) { return c.y + (y - m_view.y) * m_zoom; };
    for (float x = std::floor(low.x / step) * step; x <= high.x; x += step) m_grid->drawSegment({screenX(x), 0}, {screenX(x), size.height}, .25f, {0, 0, 0, .35f});
    for (float y = std::floor(low.y / step) * step; y <= high.y; y += step) m_grid->drawSegment({0, screenY(y)}, {size.width, screenY(y)}, .25f, {0, 0, 0, .35f});
    m_grid->drawSegment({0, screenY(gdp::kGroundY)}, {size.width, screenY(gdp::kGroundY)}, .6f, {1, 1, 1, .8f});
    drawLine();
}

#if GEODE_COMP_GD_VERSION >= 22090
bool ZoneEditor::scrollWheel(float y, float x) {
#else
void ZoneEditor::scrollWheel(float y, float x) {
#endif
    // Zooms where the pointer is. Shift: along the level, Alt: up and down or the size of the brush.
    const auto held = keys();
    const bool brush = m_edit.tool() == Tool::Brush || m_edit.tool() == Tool::Eraser;
    if (held.shift) moveView({m_view.x + (y + x) * 2 / m_zoom, m_view.y});
    else if (held.alt && brush) { resizeBrush(std::pow(1.1f, -std::clamp(y / 12, -3.f, 3.f))); refresh(); }
    else if (held.alt) moveView({m_view.x, m_view.y - y * 2 / m_zoom});
    else {
        if (x) moveView({m_view.x + x * 2 / m_zoom, m_view.y});
        if (y) zoomTo(m_zoom * std::pow(1.1f, -std::clamp(y / 12, -3.f, 3.f)), getMousePos());
    }
#if GEODE_COMP_GD_VERSION >= 22090
    return true;
#endif
}

// ---- input ------------------------------------------------------------------------------------------

gdp::ZoneEdit::Keys ZoneEditor::keys() {
    auto k = CCKeyboardDispatcher::get();
    return {k->getShiftKeyPressed(), k->getAltKeyPressed(), k->getControlKeyPressed()};
}

bool ZoneEditor::overBars(CCPoint at) const {
    return m_help || std::any_of(m_bars.begin(), m_bars.end(), [&](CCRect const& bar) {
        return at.x >= bar.origin.x && at.x <= bar.origin.x + bar.size.width && at.y >= bar.origin.y && at.y <= bar.origin.y + bar.size.height;
    });
}

// The right and the middle button do the same with every tool: dragging moves the view, a click of the right one selects.
// Returns whether nothing else may get it.
bool ZoneEditor::mouseButton(MouseInputData const& data) {
    using Button = MouseInputData::Button;
    if (data.button != Button::Right && data.button != Button::Middle) return false;
    const CCPoint at = getMousePos();
    if (data.action == MouseInputData::Action::Press) {
        if (m_panning || overBars(at)) return true;
        m_panning = true;
        m_panFrom = m_panLast = at;
        m_panned = false;
        return true;
    }
    if (!m_panning) return true;
    m_panning = false;
    if (m_panned || data.button == Button::Middle || m_edit.busy()) return true;
    const Point place = toLevel(at);
    if (m_edit.tool() == Tool::Section) m_edit.placeMark(place, true);
    else if (!m_edit.pen().empty()) m_edit.finishPen();
    else m_edit.pick(place, 1 / m_zoom, keys().shift);
    refresh();
    return true;
}

void ZoneEditor::everyFrame(float time) {
    if (m_panning) {
        const CCPoint at = getMousePos();
        if (!m_panned && std::hypot(at.x - m_panFrom.x, at.y - m_panFrom.y) > 3) m_panned = true;
        if (m_panned) { moveView({m_view.x - (at.x - m_panLast.x) / m_zoom, m_view.y - (at.y - m_panLast.y) / m_zoom}); m_panLast = at; }
    }
    // Dragging something to the edge of the screen goes on beyond it.
    if (m_drag == Drag::Tool && m_moved) {
        const auto size = CCDirector::get()->getWinSize();
        auto beyond = [](float at, float high) { return at < 8 ? at - 8 : at > high - 8 ? at - high + 8 : 0.f; };
        const float x = std::clamp(beyond(m_last.x, size.width), -8.f, 8.f), y = std::clamp(beyond(m_last.y, size.height), -8.f, 8.f);
        if (x || y) moveView({m_view.x + x * 50 * time / m_zoom, m_view.y + y * 50 * time / m_zoom});
        if (x || y || m_panned) { m_edit.drag(toLevel(m_last), keys()); drawZones(); }
    }
    loadColumns();
}

// The end of the line that is near, or none.
int ZoneEditor::markOnLine(CCPoint at) const {
    const float start = std::abs(at.x - lineX(m_edit.part.from)), end = std::abs(at.x - lineX(m_edit.part.to));
    if (std::min(start, end) > 7) return -1;
    return start == end ? at.x > lineX(m_edit.part.to) : end < start;
}

bool ZoneEditor::ccTouchBegan(CCTouch* touch, CCEvent*) {
    if (m_drag != Drag::None) return false; // another finger
    const CCPoint at = touch->getLocation();
    m_pressed = m_last = at;
    m_moved = false;
    if (m_help) { m_help = false; queueInMainThread([self = Ref(this)] { if (self->getParent()) self->refresh(); }); return true; }
    if (at.y < kLine) {
        const int mark = markOnLine(at);
        m_drag = mark < 0 ? Drag::Line : Drag::LineMark;
        if (mark >= 0) { m_edit.placingEnd = mark; m_edit.endStep(); m_linePercent = mark ? m_edit.part.to : m_edit.part.from; }
        else { m_linePercent = std::clamp((at.x - kLineEdge) / lineWidth() * 100, 0.f, 100.f); goToPercent(m_linePercent); }
        return true;
    }
    if (overBars(at)) return true;
    if (m_space || m_edit.tool() == Tool::Hand) { m_drag = Drag::Pan; return true; }
    m_drag = Drag::Tool;
    // A double click on an area goes on to its points, one beside it comes back.
    const auto now = std::chrono::steady_clock::now();
    const bool twice = now - m_clicked < std::chrono::milliseconds(300) && std::hypot(at.x - m_clickedAt.x, at.y - m_clickedAt.y) < 4;
    m_clicked = now; m_clickedAt = at;
    if (twice && m_edit.tool() == Tool::Select && m_edit.selection.size() == 1 && !keys().shift && !keys().ctrl) { m_edit.choose(Tool::Direct); m_points = true; }
    m_edit.press(toLevel(at), 1 / m_zoom, keys());
    drawZones();
    return true;
}

void ZoneEditor::ccTouchMoved(CCTouch* touch, CCEvent*) {
    const CCPoint at = touch->getLocation(), by = at - m_last;
    m_last = at;
    if (!m_moved && std::hypot(at.x - m_pressed.x, at.y - m_pressed.y) > 3) {
        m_moved = true;
        // Dragging beside everything moves the view; with Shift or Ctrl it draws a frame around what is to be selected.
        if (m_drag == Drag::Tool && m_edit.framing() && !(m_edit.tool() != Tool::Section && (keys().shift || keys().ctrl))) { m_edit.cancel(); m_drag = Drag::Pan; refresh(); }
    }
    switch (m_drag) {
        case Drag::None: break;
        case Drag::Pan: moveView({m_view.x - by.x / m_zoom, m_view.y - by.y / m_zoom}); break;
        case Drag::Tool: m_edit.drag(toLevel(at), keys()); drawZones(); break;
        case Drag::Line: case Drag::LineMark:
            if (!m_moved && m_drag == Drag::LineMark) break;
            // With Shift ten times as fine.
            m_linePercent = std::clamp(m_linePercent + by.x / lineWidth() * (keys().shift ? 10 : 100), 0.f, 100.f);
            if (m_drag == Drag::Line) { goToPercent(m_linePercent); break; }
            m_edit.placeAt(m_linePercent);
            goToMark();
            drawZones();
            break;
    }
}

void ZoneEditor::ccTouchEnded(CCTouch*, CCEvent*) {
    const Drag drag = m_drag;
    m_drag = Drag::None;
    if (drag == Drag::LineMark) { m_edit.endStep(); goToMark(); }
    if (drag == Drag::Tool) {
        m_edit.release();
        if (m_points && !m_moved && m_edit.tool() == Tool::Direct && m_edit.selection.empty()) { m_edit.choose(Tool::Select); m_points = false; }
    }
    if (drag != Drag::None) refresh();
}

void ZoneEditor::ccTouchCancelled(CCTouch*, CCEvent*) {
    if (m_drag == Drag::Tool) m_edit.cancel();
    m_drag = Drag::None;
    drawZones();
}

// Areas or start and end.
void ZoneEditor::openMode(bool section) {
    if (section == (m_edit.tool() == Tool::Section)) return;
    if (section) s_tool = m_edit.tool();
    const float before = middle().x;
    m_edit.choose(section ? Tool::Section : s_tool);
    moveView({m_view.x + (middle().x - before) / m_zoom, m_view.y}); // the level stays where it is on screen
}

void ZoneEditor::keyDown(enumKeyCodes key, double time) {
#if GEODE_COMP_GD_VERSION < 22090
    // This version passes on the codes of Windows for these.
    if (key == KEY_OEM4) key = KEY_LeftBracket;
    if (key == KEY_OEM6) key = KEY_RightBracket;
    if ((int)key == 187) key = KEY_OEMEqual;
#endif
    const bool section = m_edit.tool() == Tool::Section;
    if (key == KEY_Escape) { // step by step: the help, what is being drawn, the selection, the tool, the window
        if (m_help) m_help = false;
        else if (m_edit.busy() || !m_edit.pen().empty()) m_edit.cancel();
        else if (!m_edit.selection.empty()) m_edit.deselect();
        else if (!section && m_edit.tool() != Tool::Select) m_edit.choose(Tool::Select);
        else { Popup::keyDown(key, time); return; }
        refresh();
        return;
    }
    if (key == KEY_Space) { m_space = true; return; }
    if (typing() || m_edit.busy()) return;
    const auto held = keys();
    const float step = held.shift ? 30.f : held.alt ? .1f : 1.f;
    const CCPoint pointer = getMousePos();
    const Point here = overBars(pointer) ? Point{m_view.x, m_view.y} : toLevel(pointer);
    auto choose = [&](Tool tool) { m_edit.choose(tool); m_points = false; };
    auto arrow = [&](float x, float y) { // moves what is chosen, or else the view
        if (section || !m_edit.selection.empty()) m_edit.nudge(x * step, y * step);
        else moveView({m_view.x + x * 60 / m_zoom, m_view.y + y * 60 / m_zoom});
    };
    auto change = [&](auto what) { if (!m_edit.selection.empty()) m_edit.edit(what, true); };
    if (held.ctrl) switch (key) {
        case KEY_Z: held.shift ? m_edit.redo() : m_edit.undo(); break;
        case KEY_Y: m_edit.redo(); break;
        case KEY_A: if (section) return; held.shift ? m_edit.deselect() : m_edit.selectAll(); break;
        case KEY_C: m_edit.copy(); break;
        case KEY_X: m_edit.cut(); break;
        case KEY_V: openMode(false); m_edit.paste(here); break;
        case KEY_F: openMode(false); m_edit.paste({}, true); break;
        case KEY_D: m_edit.duplicate(); break;
        case KEY_Zero: zoomTo(1, middle()); break;
        default: return;
    } else switch (key) {
        case KEY_F1: m_help = !m_help; break;
        case KEY_Tab: openMode(!section); break;
        case KEY_One: openMode(false); break;
        case KEY_Two: case KEY_S: openMode(true); break;
        case KEY_V: choose(Tool::Select); break;
        case KEY_A: choose(Tool::Direct); break;
        case KEY_P: choose(Tool::Pen); break;
        case KEY_M: choose(Tool::Box); break;
        case KEY_L: choose(Tool::Ellipse); break;
        case KEY_B: choose(Tool::Brush); break;
        case KEY_E: choose(Tool::Eraser); break;
        case KEY_G: choose(Tool::Gap); break;
        case KEY_H: choose(Tool::Hand); break;
        case KEY_I: case KEY_O: // where the pointer is; with Shift: goes there
            if (held.shift) { m_edit.placingEnd = key == KEY_O; goToMark(); } else m_edit.placeMark(here, key == KEY_O);
            break;
        case KEY_Q: case KEY_W: m_edit.step(key == KEY_Q ? -1 : 1); if (!m_edit.selection.empty()) goTo(m_edit.selection[0]); break;
        case KEY_X: if (section) m_edit.switchStart(); else change([on = !m_edit.selection.empty() && !m_edit.zones[m_edit.selection.back()].on](Zone& z) { z.on = on; }); break;
        case KEY_K: change([locked = !m_edit.selection.empty() && !m_edit.zones[m_edit.selection.back()].locked](Zone& z) { z.locked = locked; }); break;
        case KEY_F: fit(); break;
        case KEY_N: s_snap = !s_snap; m_edit.snapToObjects = s_snap; m_edit.grid = s_snap ? s_grid : 0; break;
        case KEY_Home: goToPercent(0); break;
        case KEY_End: goToPercent(100); break;
        case KEY_Delete: case KEY_Backspace: section ? m_edit.clearMark() : m_edit.remove(); break;
        case KEY_Enter: m_edit.finishPen(); break;
        case KEY_OEMEqual: case KEY_Add: zoomTo(m_zoom * 1.3f, middle()); break;
        case KEY_OEMMinus: case KEY_Subtract: zoomTo(m_zoom / 1.3f, middle()); break;
        case KEY_LeftBracket: case KEY_RightBracket: {
            const bool more = key == KEY_RightBracket;
            if (m_edit.tool() == Tool::Brush || m_edit.tool() == Tool::Eraser) resizeBrush(more ? 1.2f : 1 / 1.2f);
            else if (section) m_edit.nextPass(more ? 1 : -1);
            else m_edit.grow((more ? 1.f : -1.f) * (held.shift ? 7.5f : 1.f));
            break;
        }
        case KEY_Left: case KEY_ArrowLeft: arrow(-1, 0); break;
        case KEY_Right: case KEY_ArrowRight: arrow(1, 0); break;
        case KEY_Up: case KEY_ArrowUp: arrow(0, 1); break;
        case KEY_Down: case KEY_ArrowDown: arrow(0, -1); break;
        default: return;
    }
    refresh();
}

void ZoneEditor::keyUp(enumKeyCodes key, double) { if (key == KEY_Space) m_space = false; }

void ZoneEditor::resizeBrush(float factor) { m_edit.brush = std::clamp(m_edit.brush * factor, 2.f, 150.f); }

// Shows this part of the level as large as it fits, but no larger than `most`.
void ZoneEditor::frameOn(gdp::Bounds const& b, float most) {
    const auto size = CCDirector::get()->getWinSize();
    const float fits = std::min((size.width - 2 * kPanel) / std::max(1.f, b.width()), (size.height - kTopBar - kLine - 100) / std::max(1.f, b.height()));
    zoomTo(std::min(fits, most), middle());
    moveView(CCPoint{(b.left + b.right) / 2, (b.bottom + b.top) / 2});
}

void ZoneEditor::goTo(int zone) { frameOn(gdp::boundsOf(m_edit.zones[zone].shape), m_zoom); }

// The selected areas, or the part from start to end.
void ZoneEditor::fit() {
    if (!m_edit.selection.empty()) {
        gdp::Bounds all;
        for (int i : m_edit.selection) {
            const auto b = gdp::boundsOf(m_edit.zones[i].shape);
            all.left = std::min(all.left, b.left); all.right = std::max(all.right, b.right);
            all.bottom = std::min(all.bottom, b.bottom); all.top = std::max(all.top, b.top);
        }
        frameOn(all, 3);
        return;
    }
    const Point a = m_edit.mark(false), b = m_edit.mark(true);
    frameOn({std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)}, 2);
}

void ZoneEditor::goToPercent(float percent) {
    if (m_edit.route.empty()) return;
    const auto place = gdp::exactly(m_edit.route, percent);
    moveView({place.x, place.y});
}

// ---- drawing the areas --------------------------------------------------------------------------------

void ZoneEditor::drawZones() {
    m_overlay->clear();
    const float pixel = 1 / m_zoom;
    const Point low = toLevel({0, 0}), high = toLevel(CCPoint(CCDirector::get()->getWinSize()));
    auto fill = [&](gdp::Rings const& shape, ccColor4F color) {
        const auto b = gdp::boundsOf(shape);
        if (gdp::isRectangle(shape)) { m_overlay->drawRect({b.left, b.bottom}, {b.right, b.top}, color, 0, color); return; }
        // In thin strips: this way shapes of any form, also ones with holes, look as they count.
        const float from = std::max(b.bottom, low.y), to = std::min(b.top, high.y), strip = std::max(pixel, (to - from) / 250);
        for (float y = from; y < to; y += strip) {
            const float up = std::min(y + strip, to);
            const auto spans = gdp::spans(shape, (y + up) / 2);
            for (size_t i = 0; i + 1 < spans.size(); i += 2) m_overlay->drawRect({spans[i], y}, {spans[i + 1], up}, color, 0, color);
        }
    };
    auto edges = [&](gdp::Ring const& p, bool closed, ccColor4F color, float width) {
        for (size_t i = closed ? 0 : 1; i < p.size(); ++i) m_overlay->drawSegment(cc(p[i ? i - 1 : p.size() - 1]), cc(p[i]), width * pixel, color);
    };
    auto square = [&](Point p, float half, ccColor4F color) { m_overlay->drawRect({p.x - half * pixel, p.y - half * pixel}, {p.x + half * pixel, p.y + half * pixel}, color, 0, color); };
    const ccColor4F white{1, 1, 1, 1}, blue{.2f, .6f, 1, 1};

    auto const& zones = m_edit.zones;
    for (int i = 0; i < (int)zones.size(); ++i) {
        auto const& zone = zones[i];
        const auto b = gdp::boundsOf(zone.shape);
        if (b.right < low.x || b.left > high.x || b.top < low.y || b.bottom > high.y) continue;
        // Red; orange if it only counts for a while or for one icon; grey when switched off.
        ccColor4F color = !zone.on ? ccColor4F{.7f, .7f, .7f, .22f} : zone.always() && zone.players == 3 ? ccColor4F{1, .1f, .1f, .38f} : ccColor4F{1, .55f, 0, .38f};
        fill(zone.shape, color);
        color.a = zone.locked ? .5f : 1;
        const bool chosen = std::binary_search(m_edit.selection.begin(), m_edit.selection.end(), i);
        for (auto const& ring : zone.shape) edges(ring, true, chosen ? white : color, chosen ? .9f : .6f);
    }
    // Points, or the frame with its handles.
    if (m_edit.tool() == Tool::Direct || m_edit.tool() == Tool::Pen) {
        for (int i : m_edit.selection) if (!zones[i].locked) for (auto const& ring : zones[i].shape) for (auto const& p : ring) { square(p, 2.6f, blue); square(p, 1.6f, white); }
        for (auto const& a : m_edit.anchors) square(zones[a.zone].shape[a.ring][a.point], 2.6f, {1, .85f, 0, 1});
    } else if (m_edit.tool() != Tool::Brush && m_edit.tool() != Tool::Eraser && m_edit.tool() != Tool::Hand && !m_edit.selection.empty()) {
        const auto f = m_edit.frame();
        if (f.width() >= 0) {
            edges({{f.left, f.bottom}, {f.right, f.bottom}, {f.right, f.top}, {f.left, f.top}}, true, blue, .4f);
            const Point turn = m_edit.handle(0, 0, pixel);
            edges({{turn.x, f.top}, turn}, false, blue, .4f);
            m_overlay->drawDot(cc(turn), 4 * pixel, blue);
            m_overlay->drawDot(cc(turn), 2.8f * pixel, white);
            for (int x = -1; x <= 1; ++x) for (int y = -1; y <= 1; ++y) if (x || y) { const Point h = m_edit.handle(x, y, pixel); square(h, 3.2f, blue); square(h, 2.2f, white); }
        }
    }
    // What is being drawn right now.
    const auto fresh = m_edit.preview();
    if (!fresh.empty()) {
        const bool erases = m_edit.tool() == Tool::Eraser;
        fill(fresh, erases ? ccColor4F{1, 1, 1, .45f} : ccColor4F{1, .3f, .3f, .5f});
        for (auto const& ring : fresh) edges(ring, true, white, .5f);
    }
    if (gdp::Bounds m; m_edit.marquee(m)) {
        m_overlay->drawRect({m.left, m.bottom}, {m.right, m.top}, {.3f, .6f, 1, .15f}, 0, {0, 0, 0, 0});
        edges({{m.left, m.bottom}, {m.right, m.bottom}, {m.right, m.top}, {m.left, m.top}}, true, white, .3f);
    }
    auto const& pen = m_edit.pen();
    if (pen.size() >= 3) fill({pen}, {1, .3f, .3f, .25f});
    edges(pen, false, white, .8f);
    for (size_t i = 0; i < pen.size(); ++i) square(pen[i], i ? 2.4f : 4.f, i ? white : ccColor4F{0, 1, .3f, 1}); // the green one closes the shape
    drawPart();
    drawLine();
}

// The start is the icon's hitbox, the end a line across the way. What lies outside is darker.
void ZoneEditor::drawPart() {
    m_marks->clear();
    const float pixel = 1 / m_zoom;
    const bool active = m_edit.tool() == Tool::Section;
    const Point low = toLevel({0, 0}), high = toLevel(CCPoint(CCDirector::get()->getWinSize()));
    auto const& route = m_edit.route;
    auto const& part = m_edit.part;
    const Point start = m_edit.mark(false), end = m_edit.mark(true);
    const int from = m_edit.markIndex(false), to = m_edit.markIndex(true);
    const bool starts = part.start || part.from > 0, ends = part.end || part.to < 100;
    const ccColor4F green = kGreen, gold = kGold;
    if (m_straight) {
        const ccColor4F dark{0, 0, 0, .45f};
        if (starts && start.x > low.x) m_marks->drawRect({low.x, low.y}, {std::min(start.x, high.x), high.y}, dark, 0, dark);
        if (ends && end.x < high.x) m_marks->drawRect({std::max(end.x, low.x), low.y}, {high.x, high.y}, dark, 0, dark);
    }
    if (active) {
        // The user's own play, as far as it did not lead to a death or into an area. What is only worked out from the
        // portals knows nothing about obstacles and is not drawn. Pale where it is not a play of this part.
        const int first = std::max(from, 0), end = gdp::playableUntil(route, m_edit.zones, first);
        const bool same = from >= 0 && from < (int)route.size() && std::hypot(route[from].x - start.x, route[from].y - start.y) < 15;
        auto line = [&](int i, int until, float width, float alpha) {
            int last = i;
            for (++i; i < until; ++i) {
                auto const &a = route[last], &b = route[i];
                const float step = std::hypot(b.x - a.x, b.y - a.y);
                if (step < 4 * pixel && i + 1 < until) continue;
                last = i;
                if (step > 100 + 4 * pixel || std::max(a.x, b.x) < low.x || std::min(a.x, b.x) > high.x || std::max(a.y, b.y) < low.y || std::min(a.y, b.y) > high.y) continue;
                m_marks->drawSegment({a.x, a.y}, {b.x, b.y}, width * pixel, {1, 1, 1, alpha});
            }
        };
        const int before = gdp::playableUntil(route, m_edit.zones, 0);
        if (before >= first) line(0, first + 1, .7f, .35f);
        const int inside = std::max(first, std::min(end, to + 1));
        line(first, inside, same ? 1.1f : .7f, same ? .9f : .35f);
        if (end > inside) line(std::max(first, inside - 1), end, .7f, .35f);
    }
    auto name = [&](int which, bool shown, float percent, Point at, ccColor4F color) {
        auto label = m_names[which];
        label->setVisible(shown);
        if (!shown) return;
        label->setString(fmt::format("{} {:.2f}%", which ? "End" : "Start", percent).c_str());
        label->setColor({(GLubyte)(color.r * 255), (GLubyte)(color.g * 255), (GLubyte)(color.b * 255)});
        label->setScale(.35f * pixel);
        // Never under the bars.
        const float ceiling = toLevel({0, CCDirector::get()->getWinSize().height - kTopBar - 14}).y;
        label->setPosition({at.x, std::min(at.y, ceiling)});
    };
    const bool showStart = starts || active, showEnd = ends || active;
    const auto way = [&](int i) { return i >= 0 ? route[i] : gdp::Place{}; };
    if (showStart) {
        const float half = part.start && part.start->mini ? 9.f : 15.f;
        const float bold = active && !m_edit.placingEnd ? 1.4f : .8f;
        m_marks->drawRect({start.x - half, start.y - half}, {start.x + half, start.y + half}, {.3f, 1, .3f, .3f}, bold * pixel, green);
        // An arrow in the direction of play.
        const bool left = part.start ? part.start->reverse : way(from).left, sideways = part.start ? part.start->sideways : way(from).sideways;
        const float s = left ? -half * .55f : half * .55f;
        CCPoint arrow[] = {sideways ? CCPoint{start.x, start.y + s} : CCPoint{start.x + s, start.y},
                           sideways ? CCPoint{start.x - s, start.y - s} : CCPoint{start.x - s, start.y + s},
                           sideways ? CCPoint{start.x + s, start.y - s} : CCPoint{start.x - s, start.y - s}};
        m_marks->drawPolygon(arrow, 3, green, 0, green);
    }
    name(0, showStart, part.from, {start.x, start.y + 18}, green);
    if (showEnd) {
        const bool lying = way(to).sideways;
        const float reach = gdp::kMarkReach, bold = active && m_edit.placingEnd ? 1.8f : 1.1f;
        m_marks->drawSegment(lying ? CCPoint{end.x - reach, end.y} : CCPoint{end.x, end.y - reach}, lying ? CCPoint{end.x + reach, end.y} : CCPoint{end.x, end.y + reach}, bold * pixel, gold);
        // Can be taken hold of anywhere along the screen.
        m_marks->drawSegment(lying ? CCPoint{low.x, end.y} : CCPoint{end.x, low.y}, lying ? CCPoint{high.x, end.y} : CCPoint{end.x, high.y}, .5f * pixel, {1, .8f, 0, .6f});
        // Which way the player goes past it.
        const float s = (way(to).left ? -7 : 7) * pixel;
        CCPoint arrow[] = {lying ? CCPoint{end.x, end.y + 2 * s} : CCPoint{end.x + 2 * s, end.y},
                           lying ? CCPoint{end.x - s, end.y} : CCPoint{end.x, end.y + s},
                           lying ? CCPoint{end.x + s, end.y} : CCPoint{end.x, end.y - s}};
        m_marks->drawPolygon(arrow, 3, gold, 0, gold);
        name(1, true, part.to, lying ? Point{end.x + reach + 30 * pixel, end.y} : Point{end.x, end.y + reach + 2 * pixel}, gold);
    } else name(1, false, 0, {}, gold);
}

void ZoneEditor::goToMark() {
    const Point at = m_edit.mark(m_edit.placingEnd);
    moveView(cc(at));
}

// ---- the bars -------------------------------------------------------------------------------------------

CCLabelBMFont* ZoneEditor::text(std::string const& str, char const* font, float scale, CCPoint at, CCPoint anchor, float maxWidth) {
    auto label = CCLabelBMFont::create(str.c_str(), font);
    label->setAnchorPoint(anchor);
    label->setPosition(at);
    label->setScale(scale);
    if (maxWidth > 0) label->limitLabelWidth(maxWidth, scale, .1f);
    m_ui->addChild(label, 2);
    return label;
}

// Actions rebuild the bars, so they run after the click has been handled.
std::function<void(CCObject*)> ZoneEditor::afterClick(std::function<void()> action) {
    return [this, action = std::move(action)](CCObject*) {
        queueInMainThread([self = Ref(this), action] { if (self->getParent() && !self->m_edit.busy()) action(); });
    };
}

CCMenuItemSpriteExtra* ZoneEditor::button(char const* caption, char const* bg, float scale, CCPoint at, std::function<void()> action) {
    auto sprite = ButtonSprite::create(caption, "bigFont.fnt", bg, .8f);
    sprite->setScale(scale);
    auto item = CCMenuItemExt::createSpriteExtra(sprite, afterClick(std::move(action)));
    item->setPosition(at);
    m_menu->addChild(item);
    return item;
}

// A button of a fixed size.
CCMenuItemSpriteExtra* ZoneEditor::block(std::string const& caption, char const* bg, CCSize size, CCPoint at, std::function<void()> action) {
    auto label = CCLabelBMFont::create(caption.c_str(), "bigFont.fnt");
    label->limitLabelWidth(size.width - 8, std::min(.5f, size.height / 50), .05f);
    auto item = CCMenuItemExt::createSpriteExtra(face(bg, size.width, size.height, label), afterClick(std::move(action)));
    item->setPosition(at);
    m_menu->addChild(item);
    return item;
}

// A button with a picture of the game, or with words if this version has none.
void ZoneEditor::picture(char const* frame, char const* caption, CCSize size, CCPoint at, bool chosen, std::function<void()> action) {
    char const* bg = chosen ? "GJ_button_02.png" : "GJ_button_04.png";
    if (!hasFrame(frame)) { block(caption, bg, size, at, std::move(action)); return; }
    auto sprite = CCSprite::createWithSpriteFrameName(frame);
    const auto own = sprite->getContentSize();
    sprite->setScale(std::min({1.f, (size.width - 6) / std::max(1.f, own.width), (size.height - 6) / std::max(1.f, own.height)}));
    auto item = CCMenuItemExt::createSpriteExtra(face(bg, size.width, size.height, sprite), afterClick(std::move(action)));
    item->setPosition(at);
    m_menu->addChild(item);
}

void ZoneEditor::icon(char const* frame, float scale, CCPoint at, std::function<void()> action, bool enabled) {
    auto sprite = CCSprite::createWithSpriteFrameName(frame);
    if (!sprite) return;
    sprite->setScale(scale);
    if (!enabled) sprite->setOpacity(90);
    auto item = CCMenuItemExt::createSpriteExtra(sprite, afterClick(std::move(action)));
    item->setEnabled(enabled);
    item->setPosition(at);
    m_menu->addChild(item);
}

bool ZoneEditor::typing() const {
    return std::any_of(m_inputs.begin(), m_inputs.end(), [](TextInput* input) {
#if GEODE_COMP_GD_VERSION >= 22090
        return input->isFocused();
#else
        return input->getInputNode()->m_selected;
#endif
    });
}

// A field for a number. `change` runs with every valid number that is typed; all of one go are one step for undo.
void ZoneEditor::number(float value, int decimals, float width, CCPoint at, std::function<void(float)> change) {
    auto input = TextInput::create(width / .55f, "", "bigFont.fnt");
    input->setCommonFilter(CommonFilter::Float);
    input->setMaxCharCount(10);
    auto shown = fmt::format("{:.{}f}", value, decimals);
    if (shown.find('.') != shown.npos) { shown.erase(shown.find_last_not_of('0') + 1); if (shown.back() == '.') shown.pop_back(); }
    input->setString(shown);
    input->setScale(.55f);
    input->setPosition(at);
    input->setCallback([this, change = std::move(change)](std::string const& typed) {
        if (auto number = numFromString<float>(typed)) { change(number.unwrap()); drawZones(); }
    });
    m_ui->addChild(input, 3);
    m_inputs.push_back(input);
}

void ZoneEditor::refresh() {
    if (m_ui) m_ui->removeFromParent();
    m_inputs.clear();
    m_bars.clear();
    m_edit.endStep();
    const auto size = CCDirector::get()->getWinSize();
    const bool section = m_edit.tool() == Tool::Section;
    m_ui = CCNode::create();
    m_ui->setContentSize(size);
    m_mainLayer->addChild(m_ui, 20);
    m_menu = CCMenu::create();
    m_menu->setPosition({0, 0});
    m_ui->addChild(m_menu, 3);

    // Above: back and forth, the two things that can be set, how the level is shown.
    bar(0, size.height - kTopBar, size.width, kTopBar);
    bar(0, 0, size.width, kLine);
    const float top = size.height - kTopBar / 2;
    char const *on = "GJ_button_02.png", *off = "GJ_button_04.png";
    icon("GJ_undoBtn_001.png", .6f, {18, top}, [this] { m_edit.undo(); refresh(); }, m_edit.canUndo() || !m_edit.pen().empty());
    icon("GJ_redoBtn_001.png", .6f, {45, top}, [this] { m_edit.redo(); refresh(); }, m_edit.canRedo());
    block("Areas", section ? off : on, {74, 22}, {size.width / 2 - 108, top}, [this] { openMode(false); refresh(); });
    block("Start and end", section ? on : off, {74, 22}, {size.width / 2 - 31, top}, [this] { openMode(true); refresh(); });
    block("Snap", s_snap ? on : off, {38, 18}, {size.width - 192, top}, [this] { s_snap = !s_snap; m_edit.snapToObjects = s_snap; m_edit.grid = s_snap ? s_grid : 0; refresh(); });
    block(s_grid == 30 ? "Grid 1" : "Grid 1/2", off, {38, 18}, {size.width - 151, top}, [this] { s_grid = s_grid == 30 ? 15 : 30; if (s_snap) m_edit.grid = s_grid; refresh(); });
    block("Deco", s_decoration ? on : off, {38, 18}, {size.width - 110, top}, [this] {
        s_decoration = !s_decoration;
        for (auto& [_, column] : m_columns) for (auto node : column) node->removeFromParent();
        m_columns.clear();
        refresh();
    });
    icon("GJ_infoIcon_001.png", .8f, {size.width - 76, top}, [this] { m_help = true; refresh(); });
    button("Done", "GJ_button_01.png", .5f, {size.width - 32, top}, [this] { onClose(nullptr); });

    if (section) buildPart();
    else {
        buildTools();
        buildList();
        if (!m_edit.selection.empty()) buildProperties();
    }
    buildHint();
    if (m_help) buildHelp();
    findClosed();
    applyView();
    drawPlays();
    drawZones();
}

// A dark plate. What is under it cannot be clicked.
void ZoneEditor::bar(float x, float y, float width, float height) {
    auto back = CCLayerColor::create({0, 0, 0, 190}, width, height);
    back->setPosition({x, y});
    m_ui->addChild(back, 0);
    m_bars.push_back({x, y, width, height});
}

// ---- the line of the level: where the view is, what is closed, start and end --------------------------

float ZoneEditor::lineX(float percent) const { return kLineEdge + percent / 100 * lineWidth(); }

// Where along the way the areas lie.
void ZoneEditor::findClosed() {
    m_closedParts.clear();
    auto const& route = m_edit.route;
    for (auto const& zone : m_edit.zones) {
        const auto b = gdp::boundsOf(zone.shape);
        if (!zone.on) continue;
        float from = -1, to = -1;
        for (size_t i = 0; i <= route.size(); i += 2) {
            const bool inside = i < route.size() && route[i].x > b.left - 15 && route[i].x < b.right + 15 && route[i].y > b.bottom - 250 && route[i].y < b.top + 250 && route[i].percent >= zone.from && route[i].percent <= zone.to;
            if (inside) { if (from < 0) from = route[i].percent; to = route[i].percent; }
            else if (from >= 0) { m_closedParts.push_back({from, to}); from = -1; }
        }
    }
}

void ZoneEditor::drawLine() {
    if (!m_line) {
        m_line = CCDrawNode::create();
        m_line->m_bUseArea = false;
        m_mainLayer->addChild(m_line, 21);
    }
    m_line->clear();
    auto const& route = m_edit.route;
    if (route.empty() || m_help) return;
    const float y = kLine / 2, left = lineX(0), right = lineX(100), from = lineX(m_edit.part.from), to = lineX(m_edit.part.to);
    const ccColor4F none{0, 0, 0, 0};
    auto rect = [&](float x0, float y0, float x1, float y1, ccColor4F color) { m_line->drawRect({x0, y0}, {x1, y1}, color, 0, none); };
    rect(left, y - 3, right, y + 3, {1, 1, 1, .25f});
    if (to > from) rect(from, y - 3, to, y + 3, {1, 1, 1, .6f});
    for (int i = 0; i <= 10; ++i) rect(lineX(i * 10.f) - .25f, y - 5, lineX(i * 10.f) + .25f, y - 3, {1, 1, 1, .6f});
    for (auto const& [a, b] : m_closedParts) rect(lineX(a), y - 3, std::max(lineX(b), lineX(a) + 1.5f), y + 3, {1, .2f, .2f, 1});
    // The view: the place of the way that is nearest to its middle.
    size_t best = 0; float gap = 1e18f;
    for (size_t i = 0; i < route.size(); i += 4) {
        const float dx = route[i].x - m_view.x, dy = route[i].y - m_view.y;
        if (const float d = dx * dx + dy * dy; d < gap) { gap = d; best = i; }
    }
    const float half = std::max(4.f, CCDirector::get()->getWinSize().width / 2 / m_zoom / (m_right - m_left) * lineWidth()), at = lineX(route[best].percent);
    const CCPoint low{std::max(at - half, left - 4), y - 7}, high{std::min(at + half, right + 4), y + 7};
    m_line->drawRect(low, high, {1, 1, 1, .12f}, .6f, {1, 1, 1, .9f});
    auto mark = [&](float x, float side, ccColor4F color) {
        rect(x - .8f, y - 9, x + .8f, y + 11, color);
        CCPoint flag[] = {{x, y + 4}, {x + 9 * side, y + 7.5f}, {x, y + 11}};
        m_line->drawPolygon(flag, 3, color, 0, none);
    };
    mark(from, 1, kGreen);
    mark(to, -1, kGold);
}

// Grey, and dark when chosen.
CCNode* ZoneEditor::toolPicture(Tool tool) {
    auto node = CCNode::create();
    node->setContentSize({22, 22});
    auto back = NineSlice::create("GJ_button_04.png");
    back->setScaleMultiplier(.55f);
    back->setContentSize({22, 22});
    back->setPosition({11, 11});
    if (tool == m_edit.tool()) back->setColor({110, 110, 110});
    node->addChild(back);
    auto d = CCDrawNode::create();
    d->m_bUseArea = false;
    node->addChild(d, 1);
    const ccColor4F ink{0, 0, 0, 1}, paper{1, 1, 1, 1}, red{1, .25f, .25f, 1}, none{0, 0, 0, 0};
    auto polygon = [&](std::vector<CCPoint> p, ccColor4F color) { d->drawPolygon(p.data(), (unsigned)p.size(), color, .5f, ink); };
    auto pointer = [&](ccColor4F color) { polygon({{7, 5}, {15, 10}, {7, 17}}, color); d->drawSegment({11, 9}, {14, 5}, 1, ink); };
    char const* key = "";
    switch (tool) {
        case Tool::Select: pointer(ink); key = "V"; break;
        case Tool::Direct: pointer(paper); key = "A"; break;
        case Tool::Pen: polygon({{6, 5}, {13, 8}, {16, 14}, {12, 17}, {7, 12}}, paper); d->drawSegment({6, 5}, {11, 12}, .4f, ink); key = "P"; break;
        case Tool::Box: polygon({{5, 6}, {17, 6}, {17, 16}, {5, 16}}, red); key = "M"; break;
        case Tool::Ellipse: d->drawCircle({11, 11}, 5.5f, red, .5f, ink, 24); key = "L"; break;
        case Tool::Brush: d->drawSegment({10, 10}, {16, 17}, 1.2f, paper); d->drawSegment({6, 6}, {9, 9}, 2.2f, red); key = "B"; break;
        case Tool::Eraser: polygon({{5, 8}, {10, 5}, {17, 13}, {12, 16}}, {1, .7f, .8f, 1}); d->drawSegment({8.5f, 12}, {13.5f, 9}, .4f, ink); key = "E"; break;
        case Tool::Gap: polygon({{5, 15}, {17, 15}, {17, 18}, {5, 18}}, paper); polygon({{5, 4}, {17, 4}, {17, 7}, {5, 7}}, paper); d->drawRect({8, 7.5f}, {14, 14.5f}, red, 0, none); key = "G"; break;
        case Tool::Hand: polygon({{7, 5}, {15, 5}, {16, 12}, {6, 12}}, paper); for (int i = 0; i < 4; ++i) d->drawSegment({7.5f + 2.4f * i, 11}, {7.5f + 2.4f * i, i == 0 || i == 3 ? 15.f : 16.5f}, .9f, paper); key = "H"; break;
        case Tool::Section:
            d->drawRect({4.5f, 6}, {10.5f, 12}, {.3f, 1, .3f, 1}, .5f, ink);
            d->drawSegment({15.5f, 5}, {15.5f, 17}, .9f, {1, .8f, 0, 1}); key = "S"; break;
        default: break;
    }
    auto letter = CCLabelBMFont::create(key, "chatFont.fnt");
    letter->setScale(.35f);
    letter->setPosition({19, 4});
    node->addChild(letter, 2);
    return node;
}

void ZoneEditor::buildTools() {
    static constexpr Tool tools[] = {Tool::Select, Tool::Direct, Tool::Box, Tool::Ellipse, Tool::Pen, Tool::Brush, Tool::Eraser, Tool::Gap};
    constexpr float step = 29;
    const float top = CCDirector::get()->getWinSize().height - kTopBar - 6;
    bar(0, top - step * std::size(tools) - 3, kTools, step * std::size(tools) + 6);
    for (int i = 0; i < (int)std::size(tools); ++i) {
        const Tool tool = tools[i];
        auto picture = toolPicture(tool);
        picture->setScale(1.15f);
        auto item = CCMenuItemExt::createSpriteExtra(picture, afterClick([this, tool] { m_edit.choose(tool); m_points = false; refresh(); }));
        item->setPosition({kTools / 2, top - step * (i + .5f)});
        m_menu->addChild(item);
    }
}

// All areas of the level. A click selects one and goes there.
void ZoneEditor::buildList() {
    const auto size = CCDirector::get()->getWinSize();
    const float left = size.width - kList, top = size.height - kTopBar;
    auto const& zones = m_edit.zones;
    const int count = s_list ? std::min((int)zones.size(), kListRows) + ((int)zones.size() > kListRows) : 0; // no longer than needed
    const float height = 20 + count * kListRow;
    bar(left, top - height, kList, height);
    button(fmt::format("Areas: {}", zones.size()).c_str(), s_list ? "GJ_button_02.png" : "GJ_button_04.png", .32f, {left + kList / 2, top - 9}, [this] { s_list = !s_list; refresh(); });
    if (!s_list) return;
    const int pages = std::max(1, ((int)zones.size() + kListRows - 1) / kListRows);
    m_page = std::clamp(m_page, 0, pages - 1);
    std::vector<int> order; // along the level
    for (int i = 0; i < (int)zones.size(); ++i) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return gdp::boundsOf(zones[a].shape).left < gdp::boundsOf(zones[b].shape).left; });
    for (int r = 0; r < kListRows; ++r) {
        const int at = m_page * kListRows + r;
        if (at >= (int)order.size()) break;
        const int i = order[at];
        const float y = top - 20 - kListRow * (r + .5f);
        const bool chosen = std::binary_search(m_edit.selection.begin(), m_edit.selection.end(), i);
        auto row = CCLayerColor::create(chosen ? ccColor4B{190, 110, 50, 255} : ccColor4B{255, 255, 255, 30}, 60, kListRow - 2);
        auto name = CCLabelBMFont::create(fmt::format("{}  x {:.0f}", at + 1, gdp::boundsOf(zones[i].shape).left / 30).c_str(), "chatFont.fnt");
        name->setAnchorPoint({0, .5f});
        name->setPosition({4, (kListRow - 2) / 2});
        name->limitLabelWidth(53, .5f, .1f);
        row->addChild(name);
        auto item = CCMenuItemExt::createSpriteExtra(row, afterClick([this, i] {
            const auto held = keys();
            m_edit.toggle(i, held.shift || held.ctrl);
            goTo(i);
            refresh();
        }));
        item->m_scaleMultiplier = 1.03f;
        item->setPosition({left + 33, y});
        m_menu->addChild(item);
        auto change = [this, i](auto what) { return [this, i, what] {
            const auto chosen = m_edit.selection;
            m_edit.selection = {i};
            m_edit.anchors.clear();
            m_edit.edit(what, true);
            m_edit.selection = chosen;
            refresh();
        }; };
        icon(zones[i].on ? "GJ_checkOn_001.png" : "GJ_checkOff_001.png", .4f, {left + 73, y}, change([](Zone& z) { z.on = !z.on; }));
        icon(zones[i].locked ? "GJ_lock_001.png" : "GJ_lock_open_001.png", .35f, {left + 92, y}, change([](Zone& z) { z.locked = !z.locked; }));
    }
    if (pages > 1) for (int dir : {-1, 1})
        button(dir < 0 ? "<" : ">", "GJ_button_04.png", .3f, {left + kList / 2 + dir * 30, top - 20 - kListRow * (kListRows + .5f)}, [this, dir, pages] { m_page = (m_page + dir + pages) % pages; refresh(); });
    if (pages > 1) text(fmt::format("{}/{}", m_page + 1, pages), "chatFont.fnt", .5f, {left + kList / 2, top - 20 - kListRow * (kListRows + .5f)}, {.5f, .5f});
}

// One line on what the mouse does now.
void ZoneEditor::buildHint() {
    static constexpr char const* hints[] = {
        "Click selects, beside it deselects. Double click: its points. Shift or Ctrl + drag: a frame.",
        "Drag points or sides. Click beside it when done.",
        "Click corner after corner. Right click closes the shape.",
        "Drag a box. Click an area to select it, beside it to deselect.",
        "Drag an ellipse. Click an area to select it, beside it to deselect.",
        "Paint. Alt + wheel: size. Hold Ctrl to select.",
        "Rub areas away, or only the selected ones. Alt + wheel: size.",
        "Click between floor and ceiling to close the way there, or drag along it.",
        "Drag to look around.",
        "Left click: start. Right click: end. Ctrl + drag: from start to end in one go."};
    const auto size = CCDirector::get()->getWinSize();
    const Tool tool = m_edit.tool();
    const bool section = tool == Tool::Section, chosen = !section && !m_edit.selection.empty();
    std::string line = hints[(int)tool];
    auto const& part = m_edit.part;
    const bool wrong = section && (part.end ? gdp::passesUntil(m_edit.route, part) < 1 : part.to <= part.from);
    if (wrong) line = "The end lies before the start.";
    if (tool == Tool::Brush || tool == Tool::Eraser) line = fmt::format("Size {:.1f}. ", m_edit.brush / 15) + line;
    const float left = section ? 0 : kTools, right = section ? kPanel : 0;
    auto label = text(line, "chatFont.fnt", .5f, {(left + size.width - right) / 2, kLine + (chosen ? 58.f : 18.f)}, {.5f, .5f}, size.width - left - right - 12);
    label->setOpacity(210);
    if (wrong) label->setColor({255, 120, 120});
    auto more = text("Right drag: move the view. Wheel: zoom. F1: all keys.", "chatFont.fnt", .42f, {(left + size.width - right) / 2, kLine + 7}, {.5f, .5f});
    more->setOpacity(150);
    more->setVisible(!chosen);
}

// What can be done with the selected areas.
void ZoneEditor::buildProperties() {
    const float width = CCDirector::get()->getWinSize().width, left = kTools + (width - kTools - kProperties) / 2, high = kLine + 36, low = kLine + 14;
    char const *on = "GJ_button_02.png", *off = "GJ_button_04.png";
    bar(left, kLine + 3, kProperties, 46);
    auto const& zone = m_edit.zones[m_edit.selection.back()];
    const int count = (int)m_edit.selection.size();
    auto act = [this](auto command) { return [this, command] { command(m_edit); refresh(); }; };
    using Editing = gdp::ZoneEdit;
    float x = left + 6;
    auto place = [&](char const* frame, char const* caption, auto command) { picture(frame, caption, {24, 20}, {x + 12, high}, false, act(command)); x += 27; };
    place("GJ_duplicateObjectBtn2_001.png", "Copy", [](Editing& e) { e.duplicate(); });
    place("edit_flipXBtn_001.png", "Flip X", [](Editing& e) { e.mirror(true); });
    place("edit_flipYBtn_001.png", "Flip Y", [](Editing& e) { e.mirror(false); });
    auto word = [&](char const* caption, float wide, char const* bg, std::function<void()> action) { block(caption, bg, {wide, 20}, {x + wide / 2, high}, std::move(action)); x += wide + 3; };
    word("Grow", 38, off, [this] { m_edit.grow(keys().shift ? 7.5f : 1.f); refresh(); });
    word("Shrink", 38, off, [this] { m_edit.grow(keys().shift ? -7.5f : -1.f); refresh(); });
    if (count > 1) {
        word("Unite", 38, off, act([](Editing& e) { e.unite(); }));
        word("Cut out", 42, off, act([](Editing& e) { e.cutOut(); }));
    }
    word("Delete", 40, "GJ_button_06.png", act([](Editing& e) { e.remove(); }));
    // Second row: whether and when it counts, for levels that come back to the same place.
    x = left + 6;
    auto lower = [&](char const* caption, float wide, char const* bg, std::function<void()> action) { block(caption, bg, {wide, 18}, {x + wide / 2, low}, std::move(action)); x += wide + 3; };
    lower(zone.on ? "On" : "Off", 28, zone.on ? on : "GJ_button_06.png", act([value = !zone.on](Editing& e) { e.edit([=](Zone& z) { z.on = value; }); }));
    lower(zone.locked ? "Locked" : "Lock", 38, zone.locked ? on : off, act([value = !zone.locked](Editing& e) { e.edit([=](Zone& z) { z.locked = value; }, true); }));
    lower(zone.players == 3 ? "Both icons" : zone.players == 1 ? "Icon 1" : "Icon 2", 52, off, // for dual parts
        act([value = (uint8_t)(zone.players == 3 ? 1 : zone.players == 1 ? 2 : 3)](Editing& e) { e.edit([=](Zone& z) { z.players = value; }); }));
    auto range = [this](float Zone::* field) { return [this, field](float value) { m_edit.edit([=](Zone& z) { z.*field = std::clamp(value, 0.f, 100.f); }, false, true); }; };
    x += 4;
    text("Counts from", "bigFont.fnt", .26f, {x, low}, {0, .5f}, 52);
    number(zone.from, 2, 44, {x + 78, low}, range(&Zone::from));
    text("% to", "bigFont.fnt", .26f, {x + 103, low}, {0, .5f});
    number(zone.to, 2, 44, {x + 148, low}, range(&Zone::to));
    text("%", "bigFont.fnt", .26f, {x + 172, low}, {0, .5f});
}

// Start and end, and everything the start position of the game's editor can set.
void ZoneEditor::buildPart() {
    const auto size = CCDirector::get()->getWinSize();
    const float left = size.width - kPanel, right = size.width - 6;
    char const *on = "GJ_button_02.png", *off = "GJ_button_04.png";
    bar(left, kLine, kPanel, size.height - kTopBar - kLine);
    auto const& part = m_edit.part;
    auto const& route = m_edit.route;
    float y = size.height - kTopBar - 13;

    // The places, as percentages; the one in blue is moved by the arrow keys.
    for (const bool end : {false, true}) {
        block(end ? "End" : "Start", m_edit.placingEnd == end ? on : off, {42, 18}, {left + 27, y}, [this, end] { m_edit.placingEnd = end; goToMark(); refresh(); });
        number(end ? part.to : part.from, 3, 58, {left + 81, y}, [this, end](float value) {
            m_edit.placingEnd = end;
            m_edit.placeAt(std::clamp(value, 0.f, 100.f));
            goToMark();
        });
        text("%", "bigFont.fnt", .28f, {left + 112, y}, {0, .5f});
        if (end ? part.end.has_value() || part.to < 100 : part.start || part.spare)
            block("Clear", "GJ_button_06.png", {30, 16}, {right - 15, y}, [this, end] {
                m_edit.placingEnd = end;
                m_edit.clearMark();
                refresh();
            });
        y -= 21;
    }
    // The same place several times: which one is meant.
    const bool end = m_edit.placingEnd;
    if (const auto all = gdp::passes(route, m_edit.mark(end)); all.size() > 1 && (end ? part.end.has_value() : part.start.has_value())) {
        const int at = (int)(std::find(all.begin(), all.end(), m_edit.markIndex(end)) - all.begin());
        block("<", off, {18, 16}, {left + 15, y}, [this] { m_edit.nextPass(-1); refresh(); });
        text(fmt::format("Pass {} of {}", at + 1, all.size()), "bigFont.fnt", .28f, {left + 62, y}, {.5f, .5f}, 70);
        block(">", off, {18, 16}, {left + 109, y}, [this] { m_edit.nextPass(1); refresh(); });
        y -= 19;
    }
    auto rule = CCDrawNode::create();
    rule->m_bUseArea = false;
    rule->drawSegment({left + 6, y + 8}, {right, y + 8}, .3f, {1, 1, 1, .4f});
    m_ui->addChild(rule, 1);
    y -= 5;

    // The state. What is set here stays, wherever the start is moved.
    const auto s = m_edit.startNow();
    auto set = [this](auto change) { return [this, change] { m_edit.changeStart(change); refresh(); }; };
    struct Look { gdp::Mode mode; char const *name, *frame; };
    static constexpr Look modes[] = {{gdp::Mode::Cube, "Cube", "icon"}, {gdp::Mode::Ship, "Ship", "ship"}, {gdp::Mode::Ball, "Ball", "ball"}, {gdp::Mode::Ufo, "UFO", "bird"},
        {gdp::Mode::Wave, "Wave", "dart"}, {gdp::Mode::Robot, "Robot", "robot"}, {gdp::Mode::Spider, "Spider", "spider"}, {gdp::Mode::Swing, "Swing", "swing"}};
    for (int i = 0; i < 8; ++i) {
        const auto frame = fmt::format("gj_{}Btn_{}_001.png", modes[i].frame, s.mode == modes[i].mode ? "on" : "off");
        const CCPoint at{left + 14 + 18.6f * i, y};
        auto change = set([mode = modes[i].mode](StartAt& start) { start.mode = mode; });
        if (hasFrame(frame.c_str())) icon(frame.c_str(), .53f, at, change);
        else block(modes[i].name, s.mode == modes[i].mode ? on : off, {17, 17}, at, change);
    }
    y -= 21;
    static constexpr char const* speeds[] = {"0.5x", "1x", "2x", "3x", "4x"};
    for (int i = 0; i < 5; ++i)
        picture(fmt::format("boost_0{}_001.png", i + 1).c_str(), speeds[i], {27, 20}, {left + 20 + 29.5f * i, y}, s.speed == i, set([i](StartAt& start) { start.speed = i; }));
    y -= 19;

    int column = 0;
    auto check = [&](char const* name, bool StartAt::* field) {
        const float x = left + (column ? 84 : 6);
        icon(s.*field ? "GJ_checkOn_001.png" : "GJ_checkOff_001.png", .42f, {x + 7, y}, set([field, value = !(s.*field)](StartAt& start) { start.*field = value; }));
        text(name, "bigFont.fnt", .28f, {x + 17, y}, {0, .5f}, 54);
        if (column) y -= 16;
        column = !column;
    };
    check("Mini", &StartAt::mini); check("Dual", &StartAt::dual);
    check("Flip", &StartAt::flipped); check("Mirror", &StartAt::mirror);
    check("Reverse", &StartAt::reverse); check("Rotate", &StartAt::sideways);
    check("Reset Cam", &StartAt::resetCamera);
#if GEODE_COMP_GD_VERSION >= 22090
    check("Free Mode", &StartAt::freeMode);
#endif
    if (column) { y -= 16; column = 0; }
    y -= 2;

    auto field = [&](char const* name, float value, int decimals, std::function<void(float)> change) {
        const float x = left + (column ? 82 : 6);
        text(name, "bigFont.fnt", .26f, {x, y}, {0, .5f}, 28);
        number(value, decimals, 42, {x + 51, y}, std::move(change));
        if (column) y -= 18;
        column = !column;
    };
    auto typed = [this](auto change) { return [this, change](float value) { m_edit.changeStart([=](StartAt& start) { change(start, value); }, true); }; };
    field("X", s.x, 3, [this](float value) { m_edit.typePlace(value, {}); });
    field("Y", s.y, 3, [this](float value) { m_edit.typePlace({}, value); });
    field("Order", (float)s.order, 0, typed([](StartAt& start, float value) { start.order = (int)value; }));
    field("Chan.", (float)s.channel, 0, typed([](StartAt& start, float value) { start.channel = (int)value; }));
#if GEODE_COMP_GD_VERSION >= 22090
    field("Y speed", s.yVelocity, 3, typed([](StartAt& start, float value) { start.yVelocity = value; }));
    if (column) { y -= 18; column = 0; }
#endif
    // Taking the state from the level is an offer, not the rule.
    y -= 2;
    if (s.own || !part.start) block("Fill in from level", off, {82, 18}, {left + 47, y}, [this] { m_edit.followRoute(); refresh(); });
    else text("As in the level", "bigFont.fnt", .26f, {left + 47, y}, {.5f, .5f}, 80);
    if (part.start || part.spare) block(part.start ? "Disable" : "Disabled", part.start ? off : "GJ_button_06.png", {58, 18}, {right - 29, y}, [this] { m_edit.switchStart(); refresh(); });
}

// Everything the mouse and the keys do.
void ZoneEditor::buildHelp() {
    const auto size = CCDirector::get()->getWinSize();
    auto back = CCLayerColor::create({0, 0, 0, 225}, size.width, size.height);
    m_ui->addChild(back, 8);
    using Line = std::pair<char const*, char const*>;
    static const std::vector<Line> columns[] = {
        {{"Mouse", ""}, {"Right or middle drag", "move the view, with any tool"}, {"Drag beside everything", "move the view (Selection, Start and end)"}, {"Wheel", "zoom at the pointer"}, {"Shift / Alt + wheel", "sideways / up and down"},
         {"Click", "select; beside it: deselect"}, {"Right click", "select with any tool; again: the one behind"}, {"Shift + click", "add or take away"}, {"Shift or Ctrl + drag", "select in a frame"}, {"Hold Ctrl", "select while drawing"}, {"Double click", "points of an area"}, {"Alt + drag", "copy an area"},
         {"Line below", "drag the flags or the view; Shift: finer"}, {"Start and end", ""}, {"Left / right click", "start / end"}, {"Ctrl + drag", "from start to end in one go"}, {"I / O", "start / end at the pointer, in both modes"}, {"Shift + I / O", "go there"}, {"Shift + drag", "snap to blocks"}, {"X", "disable the start"}},
        {{"Keys", ""}, {"Tab", "areas <-> start and end"}, {"V  A", "selection, points"}, {"M  L  P", "box, ellipse, pen"}, {"B  E  G", "brush, eraser, fill gap"}, {"Space, H", "move the view"}, {"Q  W", "previous, next area"}, {"F", "show the selection or the part"}, {"Home  End", "beginning, end of the level"},
         {"[  ]", "brush size, shrink and grow, or other pass"}, {"Arrows", "move by 1; Shift: 30, Alt: 0.1"}, {"X  K", "area on/off, lock"}, {"N", "snapping on/off"}, {"Ctrl + C  X  V  D", "copy, cut, paste at the pointer, duplicate"}, {"Ctrl + F", "paste in the same place"}, {"Ctrl + A,  + Shift", "select all, none"}, {"Ctrl + Z,  + Shift", "undo, redo"}, {"Delete", "area, point, or start / end"}, {"Esc", "deselect, then Selection, then close"}}};
    for (int c = 0; c < 2; ++c) {
        float y = size.height - 16;
        const float x = 14 + c * (size.width / 2);
        for (auto const& [key, does] : columns[c]) {
            const bool title = !*does;
            auto label = text(key, title ? "goldFont.fnt" : "chatFont.fnt", title ? .5f : .5f, {x, y}, {0, .5f}, 94);
            label->setZOrder(9);
            if (!title) {
                label->setColor({255, 220, 90});
                text(does, "chatFont.fnt", .5f, {x + 98, y}, {0, .5f}, size.width / 2 - 118)->setZOrder(9);
            }
            y -= 14.8f;
        }
    }
}
